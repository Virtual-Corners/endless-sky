/* ServerMode.cpp
Copyright (c) 2027 by Virtual Corners

Endless Sky is free software: you can redistribute it and/or modify it under the
terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later version.

Endless Sky is distributed in the hope that it will be useful, but WITHOUT ANY
WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A
PARTICULAR PURPOSE. See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License along with
this program. If not, see <https://www.gnu.org/licenses/>.
*/

#include "ServerMode.h"

#include "../Command.h"
#include "../DataFile.h"
#include "../DataNode.h"
#include "../DistanceMap.h"
#include "../Files.h"
#include "../GameData.h"
#include "../Logger.h"
#include "../MainPanel.h"
#include "../image/MaskManager.h"
#include "../PilotProfile.h"
#include "../Planet.h"
#include "../PlanetPanel.h"
#include "../PlayerInfo.h"
#include "../PluginManager.h"
#include "../Preferences.h"
#include "../Screen.h"
#include "ServerBuildId.h"
#include "ServerInput.h"
#include "ServerLink.h"
#include "ServerPlanet.h"
#include "ServerSave.h"
#include "ServerScript.h"
#include "ServerState.h"
#include "../Ship.h"
#include "../image/SpriteLoadManager.h"
#include "SpriteManifest.h"
#include "../image/SpriteSet.h"
#include "../StellarObject.h"
#include "../System.h"
#include "../TaskQueue.h"
#include "TickClock.h"
#include "../UI.h"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>

using namespace std;

namespace {
	// Endless Sky's normal frame rate, so ship physics match single-player.
	constexpr int TICKS_PER_SECOND = 60;
	// The view size the simulation assumes. Server mode never draws, but some
	// simulation code reads the screen size (for example, what counts as nearby).
	constexpr int VIEW_WIDTH = 1920;
	constexpr int VIEW_HEIGHT = 1080;

	volatile sig_atomic_t stopRequested = 0;
	bool isRunning = false;

	void RequestStop(int)
	{
		stopRequested = 1;
	}


	struct Options {
		// Stop after this many ticks; zero means run until told to stop.
		uint64_t maxTicks = 0;
		// A scripted input file for tests, if any.
		string script;
		// The sprite manifest to load; defaults to the one in the resources.
		filesystem::path manifest;
		// Write or check a sprite manifest instead of running.
		filesystem::path writeManifest;
		filesystem::path checkManifest;
		// Load images the way the windowed game does, instead of the manifest.
		// Used to check that the manifest gives the same results.
		bool loadImages = false;
		// The loopback port to listen on for the controller; zero means none.
		uint16_t port = 0;
		uint64_t connectTimeout = 30;
		bool debugProtocol = false;
		// Log how long each tick took (wall and CPU time) when the run ends.
		bool tickStats = false;
		// With no saved pilot, start one from the "default" start with this
		// name instead of exiting.
		string newFirst;
		string newLast;
	};


	// Plot a route to a system, as a plain click on Endless Sky's map does
	// (MapPanel::Select without Shift or Ctrl): no system, or the one the ship
	// is in or jumping to, clears the plan. A system with no known route is
	// ignored. The destination planet applies when it's in the final system,
	// and only if GALAXY lists it there; naming one in the system the ship is
	// in (or jumping to) clears the route and keeps that planet as the
	// destination.
	void Plot(PlayerInfo &player, const System *target, const string &planetName)
	{
		Ship *flagship = player.Flagship();
		if(!flagship)
			return;
		const auto offered = [&player, &planetName](const System &system) -> const Planet * {
			if(!planetName.empty())
				for(const Planet *planet : ServerState::OfferedPlanets(player, system))
					if(planet->DisplayName() == planetName)
						return planet;
			return nullptr;
		};
		vector<const System *> &plan = player.TravelPlan();
		const bool isJumping = flagship->IsEnteringHyperspace();
		const System *source = isJumping ? flagship->GetTargetSystem() : player.GetSystem();
		if(!target || target == source)
		{
			plan.clear();
			if(!isJumping)
				flagship->SetTargetSystem(nullptr);
			else
				plan.push_back(source);
			player.SetTravelDestination(target ? offered(*target) : nullptr);
			return;
		}
		if(plan.empty() || plan.front() != target)
		{
			DistanceMap distance(player);
			if(!distance.HasRoute(*target))
				return;
			if(!isJumping)
				flagship->SetTargetSystem(nullptr);
			plan = distance.Plan(*target);
			if(isJumping)
				plan.push_back(source);
		}
		player.SetTravelDestination(offered(*target));
	}


	// Parse a whole positive integer, rejecting signs, junk, and overflow.
	uint64_t ParseCount(const char *flag, const char *text)
	{
		if(!text || !*text || *text < '0' || *text > '9')
			throw runtime_error(string(flag) + " needs a positive whole number.");
		size_t used = 0;
		uint64_t value = 0;
		try {
			value = stoull(text, &used);
		}
		catch(const exception &)
		{
			throw runtime_error(string(flag) + " needs a positive whole number.");
		}
		if(text[used] || !value)
			throw runtime_error(string(flag) + " needs a positive whole number.");
		return value;
	}


	string FileArgument(const char *flag, const char *text)
	{
		if(!text || !*text)
			throw runtime_error(string(flag) + " needs a file.");
		return text;
	}


	// Load game data and decode every image without uploading it, as the
	// windowed game's integration tests do, so sprite data matches single-player.
	void LoadWithImages(TaskQueue &queue, PlayerInfo &player)
	{
		shared_future<void> data = GameData::BeginLoad(queue, player, false, false, true);
		while(!GameData::IsLoaded())
		{
			queue.ProcessSyncTasks();
			this_thread::sleep_for(chrono::milliseconds(1));
		}
		data.wait();
		queue.FinishAllTasks();
	}


	Options ParseOptions(const char *const *argv)
	{
		Options options;
		for(const char *const *it = argv + 1; *it; ++it)
		{
			if(!strcmp(*it, "--server-ticks"))
				options.maxTicks = ParseCount("--server-ticks", *++it);
			else if(!strcmp(*it, "--server-script"))
				options.script = FileArgument("--server-script", *++it);
			else if(!strcmp(*it, "--server-manifest"))
				options.manifest = FileArgument("--server-manifest", *++it);
			else if(!strcmp(*it, "--server-write-manifest"))
				options.writeManifest = FileArgument("--server-write-manifest", *++it);
			else if(!strcmp(*it, "--server-check-manifest"))
				options.checkManifest = FileArgument("--server-check-manifest", *++it);
			else if(!strcmp(*it, "--server-load-images"))
				options.loadImages = true;
			else if(!strcmp(*it, "--server-port"))
			{
				const uint64_t port = ParseCount("--server-port", *++it);
				if(port > 65535)
					throw runtime_error("--server-port must be at most 65535");
				options.port = static_cast<uint16_t>(port);
			}
			else if(!strcmp(*it, "--server-connect-timeout"))
			{
				options.connectTimeout = ParseCount("--server-connect-timeout", *++it);
				if(options.connectTimeout > 3600)
					throw runtime_error("--server-connect-timeout must be at most 3600 seconds");
			}
			else if(!strcmp(*it, "--server-tick-stats"))
				options.tickStats = true;
			else if(!strcmp(*it, "--server-new-pilot"))
			{
				if(!it[1] || !it[2])
					throw runtime_error("--server-new-pilot needs a first and a last name");
				options.newFirst = *++it;
				options.newLast = *++it;
				if(!ServerSave::IsValidNamePart(options.newFirst) || !ServerSave::IsValidNamePart(options.newLast))
					throw runtime_error("--server-new-pilot names are 1 to 32 letters and digits");
			}
#ifdef ES_SERVER_PROTOCOL_DEBUG
			else if(!strcmp(*it, "--server-debug-protocol"))
				options.debugProtocol = true;
#endif
		}
		if(options.manifest.empty())
			options.manifest = Files::Resources() / "sprite-manifest.txt";
		return options;
	}


	void Log(const string &message, Logger::Level level = Logger::Level::INFO)
	{
		Logger::Log("server: " + message, level);
	}


	double Milliseconds(TickClock::Clock::duration duration)
	{
		return chrono::duration<double, milli>(duration).count();
	}


	// The mean, 99th percentile, and largest of a set of times, in ms.
	string Summary(vector<double> times)
	{
		if(times.empty())
			return "none";
		sort(times.begin(), times.end());
		double total = 0.;
		for(double time : times)
			total += time;
		// Nearest rank: the smallest time at or above 99% of the samples.
		const size_t p99 = (times.size() * 99 + 99) / 100 - 1;
		return "mean " + to_string(total / times.size()) + ", p99 " + to_string(times[p99])
			+ ", max " + to_string(times.back());
	}


	// A line from /proc/self/status (Linux), such as "VmRSS", or "unknown".
	string ProcessStatus(const string &key)
	{
		ifstream status("/proc/self/status");
		string line;
		while(getline(status, line))
			if(!line.compare(0, key.size() + 1, key + ":"))
			{
				const size_t start = line.find_first_not_of(" \t", key.size() + 1);
				return start == string::npos ? "unknown" : line.substr(start);
			}
		return "unknown";
	}


	void LogOverruns(TickClock &clock)
	{
		const TickClock::OverrunReport report = clock.TakeOverrunReport();
		if(report.count)
			Log(to_string(report.count) + " tick(s) overran; the worst was "
				+ to_string(Milliseconds(report.worst)) + " ms late.", Logger::Level::WARNING);
	}
}



bool ServerMode::IsRunning()
{
	return isRunning;
}



bool ServerMode::IsRequested(const char *const *argv)
{
	for(const char *const *it = argv + 1; *it; ++it)
		if(!strcmp(*it, "--server"))
			return true;
	return false;
}



int ServerMode::Run(const char *const *argv, PlayerInfo &player)
{
	Logger::Session logSession{false};
	isRunning = true;

	signal(SIGTERM, RequestStop);
	signal(SIGINT, RequestStop);
#ifdef SIGPIPE
	// A controller that disconnects mid-send must not kill the process.
	signal(SIGPIPE, SIG_IGN);
#endif

	try {
		const Options options = ParseOptions(argv);
		Command::Init();
		Preferences::Init();
		Preferences::Load();
		// The crew's aim point belongs to one station at a time, and only its
		// hold keys use it (CrewSession). With these on, a pointer would steer
		// the ship or aim the turrets without them.
		Preferences::Set(Preferences::MOUSE_CONTROL_FLAGSHIP, false);
		Preferences::Set(Preferences::MOUSE_CONTROL_TURRETS, false);
		PluginManager::LoadSettings();

		// Listen before the long load, so a port conflict fails at once. A
		// controller that connects early waits in the backlog.
		ServerLink link;
		string token;
		if(options.port)
		{
			const char *value = getenv("ES_SERVER_TOKEN");
			token = value ? value : "";
#ifndef _WIN32
			// Keep the token out of anything this process starts or dumps later.
			unsetenv("ES_SERVER_TOKEN");
#endif
			if(token.size() < Protocol::MIN_TOKEN || token.size() > Protocol::MAX_TOKEN)
			{
				Log("--server-port needs ES_SERVER_TOKEN set to a token of " + to_string(Protocol::MIN_TOKEN) + " to "
					+ to_string(Protocol::MAX_TOKEN) + " characters.", Logger::Level::ERROR);
				return 1;
			}
			string error;
			if(!link.Listen(options.port, error))
			{
				Log(error, Logger::Level::ERROR);
				return 1;
			}
			link.SetDebug(options.debugProtocol);
			Log("listening on 127.0.0.1:" + to_string(options.port) + ".");
		}

		TaskQueue queue;
		if(!options.writeManifest.empty() || !options.checkManifest.empty())
		{
			// The manifest is read from the image files directly, so writing it
			// needs only the list of sources. Checking it also compares against
			// the game's own image load.
			if(options.checkManifest.empty())
			{
				GameData::BeginLoad(queue, player, true, false, true).wait();
				queue.FinishAllTasks();
			}
			else
			{
				LoadWithImages(queue, player);
				GameData::FinishLoading();
			}
			string message;
			if(!options.writeManifest.empty())
			{
				if(!SpriteManifest::Write(options.writeManifest, message))
				{
					Log("can't write the sprite manifest: " + message, Logger::Level::ERROR);
					return 1;
				}
				Log("wrote the sprite manifest for build " + string(ServerBuildId()) + " to "
					+ options.writeManifest.string() + ".");
				return 0;
			}
			if(!options.checkManifest.empty())
			{
				const bool matches = SpriteManifest::Compare(options.checkManifest, message);
				Log("sprite manifest check: " + message, matches ? Logger::Level::INFO : Logger::Level::ERROR);
				return matches ? 0 : 1;
			}
		}
		if(options.loadImages)
		{
			LoadWithImages(queue, player);
			GameData::FinishLoading();
			Log("loaded images instead of the sprite manifest.");
		}
		else
		{
			// Load game data only: no sprites for drawing, no music, and nothing is
			// ever uploaded to a GPU. Sprite sizes and masks come from the manifest.
			GameData::BeginLoad(queue, player, true, false, true).wait();
			// Errors from the loading threads arrive as synchronous tasks; handle
			// them before building the game state.
			queue.FinishAllTasks();
			GameData::FinishLoading();
			string error;
			if(!SpriteManifest::Load(options.manifest, error))
			{
				Log(error, Logger::Level::ERROR);
				return 1;
			}
		}
		// Create the scaled collision masks the game data asked for.
		GameData::GetMaskManager().ScaleMasks();

		DataFile globalConditions(Files::Config() / "global conditions.txt");
		for(const DataNode &node : globalConditions)
			if(node.Token(0) == "conditions")
				GameData::GlobalConditions().Load(node);

		GameData::LoadCommands();
		Screen::SetRaw(VIEW_WIDTH, VIEW_HEIGHT, true);

		const string recovered = ServerSave::RecoverRecent();
		if(!recovered.empty())
			Log(recovered, Logger::Level::WARNING);
		PilotProfile::LoadProfiles();
		if(!player.LoadRecent())
		{
			if(options.newFirst.empty())
			{
				Log("no saved pilot found in the config directory.", Logger::Level::ERROR);
				return 1;
			}
			if(ServerSave::HasSaves())
			{
				Log("this config had a pilot, but it couldn't be loaded; not starting a new pilot over it.",
					Logger::Level::ERROR);
				return 1;
			}
			const string error = ServerSave::NewPilot(player, "default", options.newFirst, options.newLast);
			if(!error.empty())
			{
				Log("can't start a new pilot: " + error, Logger::Level::ERROR);
				return 1;
			}
			Log("started a new pilot from the default start.");
		}
		Log("loaded pilot; starting the simulation at " + to_string(TICKS_PER_SECOND) + " ticks per second.");

		ServerScript script;
		if(!options.script.empty())
		{
			string error;
			if(!script.Load(options.script, error))
			{
				Log("can't load the script " + options.script + ": " + error, Logger::Level::ERROR);
				return 1;
			}
		}

		UI gamePanels;
		gamePanels.CanSave(true);
		auto mainPanel = make_shared<MainPanel>(player);
		gamePanels.Push(mainPanel);

		if(options.port)
		{
			string error;
			const ServerLink::Status status = link.Connect(chrono::seconds(options.connectTimeout), token, 0,
				[]() { return stopRequested != 0; }, error);
			if(status == ServerLink::Status::CLOSED)
			{
				Log(error + ".");
				return 0;
			}
			if(status != ServerLink::Status::OK)
			{
				Log("controller handshake failed: " + error, Logger::Level::ERROR);
				link.Fail(error);
				return 2;
			}
			Log("controller connected.");
		}

		const TickClock::Clock::time_point simStart = TickClock::Clock::now();
		TickClock clock(TICKS_PER_SECOND, simStart);
		TickClock::Clock::time_point lastReport = TickClock::Clock::now();
		bool controllerClosed = false;
		bool takeOffHeld = false;
		bool takeOffPending = false;
		// A launch a mission forced (its name, if known), reported once the
		// ship is in flight.
		bool forcedLaunch = false;
		string forcedBy;
		// The planet screens' events and trades, and the last PLANET sent.
		ServerPlanet planetState;
		string planetSent;
		ServerInput::Reset();
		// Per-tick work, from the start of a tick to its sleep. CPU time is the
		// whole process's (every thread), as std::clock reports it on Linux.
		// The first ticks after loading are skipped, since they include one-time
		// work; the whole run's CPU is logged separately.
		constexpr uint64_t STATS_SKIP_TICKS = 300;
		vector<double> tickWall;
		vector<double> tickCpu;
		const clock_t runCpuStart = std::clock();
		while(!stopRequested && !gamePanels.IsDone())
		{
			const TickClock::Clock::time_point tickStart = TickClock::Clock::now();
			const clock_t tickCpuStart = std::clock();
			if(options.port)
			{
				string error;
				const ServerLink::Status status = link.Poll(clock.Ticks(), error);
				if(status == ServerLink::Status::PROTOCOL_ERROR)
				{
					Log("protocol error: " + error, Logger::Level::ERROR);
					link.Fail(error);
					return 2;
				}
				if(status == ServerLink::Status::CLOSED)
				{
					controllerClosed = true;
					break;
				}
			}
			if(options.port)
			{
				// Take off on a TAKE_OFF press while landed, through the planet
				// panel's own depart key, so its checks run as in single-player. The
				// press waits while held until the planet panel is on top (it opens a
				// step after landing), and never goes to another panel, such as a
				// mission dialog, where 'd' means something else.
				const bool takeOff = ServerInput::HeldBits(ServerInput::Clock::now())
					& (uint64_t(1) << ServerInput::TAKE_OFF);
				// Only a press made while landed counts: one held through a landing
				// doesn't take off again.
				if(!takeOff || !player.GetPlanet())
					takeOffPending = false;
				else if(!takeOffHeld)
					takeOffPending = true;
				takeOffHeld = takeOff;
				// The build has no RTTI, so the planet panel is found by place: while
				// landed, the main panel pushes it directly on top of itself, and every
				// other screen (outfitter, dialogs, conversations) goes above it.
				const auto &stack = gamePanels.Stack();
				const bool planetPanelOnTop = stack.size() == 2 && stack[0] == mainPanel
					&& gamePanels.IsTop(stack[1].get());
				if(takeOffPending && player.GetPlanet() && planetPanelOnTop)
				{
					ServerInput::PressKey(gamePanels, 'd');
					takeOffPending = false;
				}
			}
			if(options.port)
			{
				// An index outside the last GALAXY is ignored, not read as "clear".
				for(const Protocol::Plot &plot : link.TakePlots())
				{
					const System *target = plot.system == Protocol::NO_SYSTEM ? nullptr
						: link.GalaxySystem(plot.system);
					if(target || plot.system == Protocol::NO_SYSTEM)
						Plot(player, target, plot.planet);
				}
				// Departures go through the planet panel, found by place as above.
				// The planet screen is open once the planet panel is in place, so
				// the player has landed (Land has run) even if a dialog covers it.
				const auto &stack = gamePanels.Stack();
				const auto planetOpen = [&]() -> bool
				{
					return player.GetPlanet() && PlanetPanel::Current() && stack.size() >= 2
						&& stack[0] == mainPanel && stack[1].get() == PlanetPanel::Current();
				};
				// On top counts a panel pushed this tick (UI::Top), which IsTop
				// doesn't see until the panels step.
				const auto planetOnTop = [&]() -> bool
				{
					return planetOpen() && stack.size() == 2 && gamePanels.Top().get() == PlanetPanel::Current();
				};
				// Departures and trades apply one at a time in the order they came,
				// each against the state the one before it left.
				for(const ServerLink::PlanetRequest &request : link.TakePlanetRequests())
				{
					if(const auto *trade = get_if<Protocol::Trade>(&request))
					{
						link.SendTraded(planetState.Trade(player, *trade, planetOnTop()));
						continue;
					}
					const Protocol::Depart &depart = get<Protocol::Depart>(request);
					using Status = Protocol::DepartureStatus;
					if(!player.GetPlanet())
						link.SendDeparture(depart.request, Status::BLOCKED, "The ship isn't landed.");
					// A dialog can sit where the planet panel goes, on the tick the
					// ship lands, before the planet panel exists.
					else if(!planetOpen())
						link.SendDeparture(depart.request, Status::BLOCKED, "The planet screen isn't open yet.");
					else
					{
						auto *planetPanel = static_cast<PlanetPanel *>(stack[1].get());
						const PlanetPanel::ServerDeparture result = planetPanel->ServerDepart(
							depart.mode == Protocol::DepartMode::TAKE_OFF, depart.accepted);
						link.SendDeparture(depart.request, static_cast<Status>(result.status), result.text);
					}
				}
				planetState.Step(player, gamePanels, planetOpen(), planetOnTop());
				// Landed, this says whether the coming take-off is forced; a flag
				// that clears without a take-off cancels the notice.
				if(player.GetPlanet())
				{
					forcedLaunch = player.ShouldLaunch();
					forcedBy = forcedLaunch ? player.LaunchingMission() : string();
				}
			}
			queue.ProcessSyncTasks();
			// Sprites the game loads on demand (only when images are loaded).
			SpriteLoadManager::LoadingQueue().ProcessSyncTasks();
			if(!options.script.empty())
				script.Step(clock.Ticks(), gamePanels, *mainPanel, player);
			gamePanels.StepAll();
			// Finish this tick's physics before timing it, so a slow step shows
			// up as an overrun and the next tick starts from settled state.
			mainPanel->GetEngine().Wait();
			if(options.port)
			{
				// After the panels step, so landing's own changes (missions paid,
				// cargo unloaded) are in the first PLANET.
				const string planet = planetState.Payload(player);
				if(!planet.empty() && planet != planetSent)
					link.SendPlanet(planet);
				planetSent = planet;
			}
			if(options.port && forcedLaunch && !player.GetPlanet())
			{
				link.SendDeparture(0, Protocol::DepartureStatus::LAUNCHED, forcedBy);
				forcedLaunch = false;
			}
			if(options.port)
			{
				string error;
				const ServerLink::Status status = link.SendState(clock.Ticks(), player, mainPanel->GetEngine(), error);
				if(status == ServerLink::Status::PROTOCOL_ERROR)
				{
					Log("protocol error: " + error, Logger::Level::ERROR);
					link.Fail(error);
					return 2;
				}
				if(status == ServerLink::Status::CLOSED)
				{
					controllerClosed = true;
					break;
				}
			}

			const TickClock::Clock::time_point now = TickClock::Clock::now();
			if(options.tickStats && clock.Ticks() >= STATS_SKIP_TICKS)
			{
				tickWall.push_back(Milliseconds(now - tickStart));
				tickCpu.push_back(1000. * static_cast<double>(std::clock() - tickCpuStart) / CLOCKS_PER_SEC);
			}
			const TickClock::Clock::time_point wake = now + clock.EndTick(now);

			// Report overruns at most once a second so a slow box doesn't flood the log.
			if(now - lastReport >= chrono::seconds(1))
			{
				lastReport = now;
				LogOverruns(clock);
			}

			if(options.maxTicks && clock.Ticks() >= options.maxTicks)
				break;
			if(!options.script.empty() && !options.maxTicks && script.IsDone(clock.Ticks()))
				break;
			this_thread::sleep_until(wake);
		}
		LogOverruns(clock);
		if(options.tickStats)
		{
			const double runCpu = static_cast<double>(std::clock() - runCpuStart) / CLOCKS_PER_SEC;
			const double runWall = chrono::duration<double>(TickClock::Clock::now() - simStart).count();
			Log("tick stats: " + to_string(tickWall.size()) + " ticks after the first "
				+ to_string(STATS_SKIP_TICKS) + "; wall ms " + Summary(tickWall)
				+ "; CPU ms " + Summary(tickCpu) + ".");
			Log("run CPU: " + to_string(runCpu) + " s in " + to_string(runWall) + " s, "
				+ to_string(runWall > 0. ? runCpu / runWall : 0.) + " of a core.");
			Log("memory: resident " + ProcessStatus("VmRSS") + ", peak " + ProcessStatus("VmHWM") + ".");
		}
		if(controllerClosed)
			Log("the controller disconnected.");

		// Endless Sky saves only while landed.
		if(player.GetPlanet() && gamePanels.CanSave())
			player.Save();
		const double seconds = chrono::duration<double>(TickClock::Clock::now() - simStart).count();
		Log("stopped after " + to_string(clock.Ticks()) + " ticks in " + to_string(seconds) + " s with "
			+ to_string(clock.TotalOverruns()) + " overrun(s).");
		if(!options.script.empty())
		{
			const bool finished = script.IsDone(clock.Ticks());
			Log("script: " + to_string(script.Passes()) + " passed, " + to_string(script.Failures()) + " failed"
				+ (finished ? "." : "; stopped before the script finished."),
				script.Failures() || !finished ? Logger::Level::ERROR : Logger::Level::INFO);
			if(script.Failures() || !finished)
				return 1;
		}
	}
	catch(const exception &error)
	{
		Log(string("fatal error: ") + error.what(), Logger::Level::ERROR);
		return 1;
	}
	return 0;
}
