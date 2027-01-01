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
#include "../Files.h"
#include "../GameData.h"
#include "../Logger.h"
#include "../MainPanel.h"
#include "../PilotProfile.h"
#include "../PlayerInfo.h"
#include "../PluginManager.h"
#include "../Preferences.h"
#include "../Screen.h"
#include "../TaskQueue.h"
#include "TickClock.h"
#include "../UI.h"

#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>

using namespace std;

namespace {
	// Endless Sky's normal frame rate, so ship physics match single-player.
	constexpr int TICKS_PER_SECOND = 60;
	// The view size the simulation assumes. Server mode never draws, but some
	// simulation code reads the screen size (for example, what counts as nearby).
	constexpr int VIEW_WIDTH = 1920;
	constexpr int VIEW_HEIGHT = 1080;

	volatile sig_atomic_t stopRequested = 0;

	void RequestStop(int)
	{
		stopRequested = 1;
	}


	struct Options {
		// Stop after this many ticks; zero means run until told to stop.
		uint64_t maxTicks = 0;
	};


	Options ParseOptions(const char *const *argv)
	{
		Options options;
		for(const char *const *it = argv + 1; *it; ++it)
		{
			if(!strcmp(*it, "--server-ticks") && it[1])
				options.maxTicks = stoull(*++it);
		}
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
	const Options options = ParseOptions(argv);
	Logger::Session logSession{false};

	signal(SIGTERM, RequestStop);
	signal(SIGINT, RequestStop);

	try {
		Command::Init();
		Preferences::Init();
		Preferences::Load();
		PluginManager::LoadSettings();

		// Load game data only: no sprites for drawing, no music, and nothing is
		// ever uploaded to a GPU.
		TaskQueue queue;
		GameData::BeginLoad(queue, player, true, false, true).wait();
		GameData::FinishLoading();

		DataFile globalConditions(Files::Config() / "global conditions.txt");
		for(const DataNode &node : globalConditions)
			if(node.Token(0) == "conditions")
				GameData::GlobalConditions().Load(node);

		GameData::LoadCommands();
		Screen::SetRaw(VIEW_WIDTH, VIEW_HEIGHT, true);

		PilotProfile::LoadProfiles();
		if(!player.LoadRecent())
		{
			Log("no saved pilot found in the config directory.", Logger::Level::ERROR);
			return 1;
		}
		Log("loaded pilot; starting the simulation at " + to_string(TICKS_PER_SECOND) + " ticks per second.");

		UI gamePanels;
		gamePanels.CanSave(true);
		gamePanels.Push(new MainPanel(player));

		const TickClock::Clock::time_point simStart = TickClock::Clock::now();
		TickClock clock(TICKS_PER_SECOND, simStart);
		TickClock::Clock::time_point lastReport = TickClock::Clock::now();
		while(!stopRequested && !gamePanels.IsDone())
		{
			queue.ProcessSyncTasks();
			gamePanels.StepAll();

			const TickClock::Clock::time_point now = TickClock::Clock::now();
			const TickClock::Clock::duration wait = clock.EndTick(now);

			// Report overruns at most once a second so a slow box doesn't flood the log.
			if(now - lastReport >= chrono::seconds(1))
			{
				lastReport = now;
				const TickClock::OverrunReport report = clock.TakeOverrunReport();
				if(report.count)
					Log(to_string(report.count) + " tick(s) overran in the last second; worst was "
						+ to_string(Milliseconds(report.worst)) + " ms late.", Logger::Level::WARNING);
			}

			if(options.maxTicks && clock.Ticks() >= options.maxTicks)
				break;
			if(wait > TickClock::Clock::duration::zero())
				this_thread::sleep_for(wait);
		}

		// Endless Sky saves only while landed.
		if(player.GetPlanet() && gamePanels.CanSave())
			player.Save();
		const double seconds = chrono::duration<double>(TickClock::Clock::now() - simStart).count();
		Log("stopped after " + to_string(clock.Ticks()) + " ticks in " + to_string(seconds) + " s with "
			+ to_string(clock.TotalOverruns()) + " overrun(s).");
	}
	catch(const exception &error)
	{
		Log(string("fatal error: ") + error.what(), Logger::Level::ERROR);
		return 1;
	}
	return 0;
}
