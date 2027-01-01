/* ServerScript.cpp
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

#include "ServerScript.h"

#include "../CargoHold.h"
#include "../ConditionsStore.h"
#include "../DataFile.h"
#include "../DataNode.h"
#include "../Engine.h"
#include "../Government.h"
#include "../Logger.h"
#include "../MainPanel.h"
#include "../Mission.h"
#include "../NPC.h"
#include "../Planet.h"
#include "../PlayerInfo.h"
#include "ServerInput.h"
#include "../Ship.h"
#include "../StellarObject.h"
#include "../text/Substitutor.h"
#include "../System.h"
#include "../UI.h"

#include <algorithm>
#include <charconv>
#include <locale>
#include <map>
#include <sstream>

using namespace std;

namespace {
	// Parse a whole token as a number, independent of the C locale. Floating-point
	// from_chars isn't in Apple's libc++ or in GCC 10, which CI builds with.
	bool ParseDouble(const string &text, double &value)
	{
		istringstream in(text);
		in.imbue(locale::classic());
		in >> value;
		return !in.fail() && in.peek() == char_traits<char>::eof();
	}


	// Keys a script can press by name; any other single character presses itself.
	const map<string, int> NAMED_KEYS = {
		{"return", SDLK_RETURN},
		{"escape", SDLK_ESCAPE},
		{"space", SDLK_SPACE},
		{"tab", SDLK_TAB},
		{"up", SDLK_UP},
		{"down", SDLK_DOWN},
	};


	// Scripts stay far below this, so tick sums can never overflow.
	constexpr uint64_t MAX_TICKS = 1000000000;
	constexpr int MAX_SHIP_INDEX = 1000;


	// Parse "none" or a ship index.
	bool ParseShip(const string &text, int &ship)
	{
		if(text == "none")
		{
			ship = -1;
			return true;
		}
		const auto [end, status] = from_chars(text.data(), text.data() + text.size(), ship);
		return status == errc() && end == text.data() + text.size() && ship >= 0 && ship <= MAX_SHIP_INDEX;
	}


	// The player's flagship as a changeable ship, or null.
	shared_ptr<Ship> Flagship(const PlayerInfo &player)
	{
		for(const shared_ptr<Ship> &ship : player.Ships())
			if(ship.get() == player.Flagship())
				return ship;
		return nullptr;
	}


	// The player's ship at an index, or null.
	shared_ptr<Ship> PlayerShip(const PlayerInfo &player, int index)
	{
		if(index < 0 || index >= static_cast<int>(player.Ships().size()))
			return nullptr;
		return player.Ships()[index];
	}

	// Parse a whole number of ticks, rejecting signs, fractions, and junk.
	bool ParseTicks(const string &text, uint64_t &ticks)
	{
		const auto [end, status] = from_chars(text.data(), text.data() + text.size(), ticks);
		return status == errc() && end == text.data() + text.size() && ticks <= MAX_TICKS;
	}
}



bool ServerScript::Load(const filesystem::path &path, string &error)
{
	DataFile file(path);
	for(const DataNode &root : file)
	{
		if(root.Token(0) != "script")
			continue;
		for(const DataNode &node : root)
		{
			Action action;
			action.line = static_cast<int>(actions.size()) + 1;
			if(node.Size() < 3 || node.Token(0) != "at" || !ParseTicks(node.Token(1), action.tick))
			{
				error = "step " + to_string(action.line) + ": expected \"at <tick> <key|command|expect|report|save> ...\"";
				return false;
			}
			const string &verb = node.Token(2);
			if(verb == "key" && node.Size() == 4)
			{
				action.type = Action::Type::KEY;
				const string &name = node.Token(3);
				auto it = NAMED_KEYS.find(name);
				if(it != NAMED_KEYS.end())
					action.key = it->second;
				else if(name.size() == 1)
					action.key = static_cast<unsigned char>(name[0]);
				else
				{
					error = "step " + to_string(action.line) + ": unknown key \"" + name + "\"";
					return false;
				}
			}
			else if(verb == "command" && (node.Size() == 4 || node.Size() == 5))
			{
				action.type = Action::Type::COMMAND;
				action.command = Command(node.Token(3));
				if(!action.command)
				{
					error = "step " + to_string(action.line) + ": unknown command \"" + node.Token(3) + "\"";
					return false;
				}
				if(node.Size() == 5)
				{
					if(!ParseTicks(node.Token(4), action.duration) || !action.duration)
					{
						error = "step " + to_string(action.line) + ": the duration must be at least 1 tick";
						return false;
					}
				}
			}
			else if(verb == "report" && node.Size() == 3)
				action.type = Action::Type::REPORT;
			else if(verb == "save" && node.Size() == 3)
				action.type = Action::Type::SAVE;
			else if(verb == "spawn" && node.Size() == 6)
			{
				// spawn <government> <fleet> <count>: for load tests, place copies of a
				// fleet in the player's system through Endless Sky's own NPC code.
				action.type = Action::Type::SPAWN;
				action.government = node.Token(3);
				action.planet = node.Token(4);
				const string &count = node.Token(5);
				const auto parsed = from_chars(count.data(), count.data() + count.size(), action.count);
				if(parsed.ec != errc() || parsed.ptr != count.data() + count.size()
						|| action.count < 1 || action.count > 20
						|| action.government.find('"') != string::npos || action.planet.find('"') != string::npos)
				{
					error = "step " + to_string(action.line) + ": expected spawn <government> <fleet> <1 to 20>";
					return false;
				}
			}
			else if(verb == "destroy-flagship" && node.Size() == 3)
				action.type = Action::Type::DESTROY_FLAGSHIP;
			else if(verb == "land-on" && node.Size() == 4)
			{
				action.type = Action::Type::LAND_ON;
				action.planet = node.Token(3);
			}
			else if((verb == "target" || verb == "scan-target") && node.Size() == 4)
			{
				action.type = (verb == "target" ? Action::Type::TARGET : Action::Type::SCAN_TARGET);
				if(!ParseShip(node.Token(3), action.ship))
				{
					error = "step " + to_string(action.line) + ": expected a ship index or \"none\"";
					return false;
				}
			}
			else if(verb == "expect" && node.Size() >= 4)
			{
				action.type = Action::Type::EXPECT;
				for(int i = 3; i < node.Size(); ++i)
					action.expectation.push_back(node.Token(i));
			}
			else
			{
				error = "step " + to_string(action.line) + ": unknown or malformed step \"" + verb + "\"";
				return false;
			}
			actions.push_back(std::move(action));
		}
	}
	if(actions.empty())
	{
		error = "the script has no steps";
		return false;
	}
	stable_sort(actions.begin(), actions.end(),
		[](const Action &a, const Action &b) { return a.tick < b.tick; });
	for(const Action &action : actions)
		lastTick = max(lastTick, action.tick + (action.type == Action::Type::COMMAND ? action.duration : 0));
	return true;
}



void ServerScript::Step(uint64_t tick, UI &panels, MainPanel &mainPanel, const PlayerInfo &player)
{
	for( ; next < actions.size() && actions[next].tick <= tick; ++next)
	{
		const Action &action = actions[next];
		if(action.type == Action::Type::KEY)
		{
			ServerInput::PressKey(panels, action.key);
		}
		else if(action.type == Action::Type::COMMAND)
			holds.push_back({action.command, tick + action.duration});
		else if(action.type == Action::Type::REPORT)
			Report(action, mainPanel, player);
		else if(action.type == Action::Type::TARGET || action.type == Action::Type::SCAN_TARGET)
		{
			// The engine's worker may be reading the ships; change targets between steps.
			mainPanel.GetEngine().Wait();
			const shared_ptr<Ship> flagship = Flagship(player);
			const shared_ptr<Ship> target = PlayerShip(player, action.ship);
			// Endless Sky never lets a ship target itself.
			if(!flagship || (target && target == flagship) || (action.ship >= 0 && !target))
			{
				const string step = (action.type == Action::Type::TARGET ? "target" : "scan-target");
				Logger::Log("script: tick " + to_string(action.tick) + " " + step
					+ ": FAIL (no flagship, no such ship, or the flagship itself)",
					Logger::Level::ERROR);
				++failures;
			}
			else if(action.type == Action::Type::TARGET)
				flagship->SetTargetShip(target);
			else
				flagship->SetScanTargetShip(target);
		}
		else if(action.type == Action::Type::SAVE)
		{
			// Endless Sky saves only while landed; a save in flight is a failed step.
			// PlayerInfo::Save can still decline (a dead or unfinished pilot), so this
			// logs a request; a reload is what shows the save.
			if(player.GetPlanet() && panels.CanSave())
			{
				player.Save();
				Logger::Log("script: tick " + to_string(action.tick) + " save requested", Logger::Level::INFO);
			}
			else
			{
				Logger::Log("script: tick " + to_string(action.tick) + " save: FAIL ("
					+ (player.GetPlanet() ? "the open panels don't allow saving" : "not landed") + ")",
					Logger::Level::ERROR);
				++failures;
			}
		}
		else if(action.type == Action::Type::SPAWN)
		{
			mainPanel.GetEngine().Wait();
			// The same block a mission's npc would have; the names were checked for
			// quotes when the script loaded.
			istringstream text("npc\n\tgovernment \"" + action.government + "\"\n\tpersonality heroic staying\n"
				"\tfleet \"" + action.planet + "\" " + to_string(action.count) + "\n");
			const DataFile file(text);
			size_t placed = 0;
			if(player.GetSystem())
				for(const DataNode &node : file)
				{
					const NPC npc(node, &player.Conditions(), &player.VisitedSystems(), &player.VisitedPlanets());
					Substitutor substitutor(&player);
					const NPC instance = npc.Instantiate(player, substitutor, player.GetSystem(), player.GetSystem(), 0, 0);
					mainPanel.GetEngine().Place(instance, Flagship(player));
					for(const shared_ptr<Ship> &ship : instance.Ships())
						spawned.push_back(ship);
					placed += instance.Ships().size();
				}
			Logger::Log("script: tick " + to_string(action.tick) + " spawned " + to_string(placed) + " ship(s) of "
				+ action.planet, placed ? Logger::Level::INFO : Logger::Level::ERROR);
			if(!placed)
				++failures;
		}
		else if(action.type == Action::Type::DESTROY_FLAGSHIP)
		{
			// For tests of what the controller sees when the pilot's ship is lost.
			mainPanel.GetEngine().Wait();
			const shared_ptr<Ship> flagship = Flagship(player);
			if(flagship && !player.GetPlanet())
			{
				flagship->Destroy();
				Logger::Log("script: tick " + to_string(action.tick) + " destroyed the flagship", Logger::Level::INFO);
			}
			else
			{
				Logger::Log("script: tick " + to_string(action.tick) + " destroy-flagship: FAIL (not in flight)",
					Logger::Level::ERROR);
				++failures;
			}
		}
		else if(action.type == Action::Type::LAND_ON)
		{
			// Make a planet in this system the flagship's landing target, so Endless Sky's
			// land command goes there rather than to a planet it picks.
			mainPanel.GetEngine().Wait();
			const StellarObject *target = nullptr;
			if(player.GetSystem())
				for(const StellarObject &object : player.GetSystem()->Objects())
					if(object.GetPlanet() && object.GetPlanet()->TrueName() == action.planet)
						target = &object;
			const shared_ptr<Ship> flagship = Flagship(player);
			if(target && flagship)
				flagship->SetTargetStellar(target);
			else
			{
				Logger::Log("script: tick " + to_string(action.tick) + " land-on " + action.planet
					+ ": FAIL (no such planet here, or no flagship)", Logger::Level::ERROR);
				++failures;
			}
		}
		else if(Check(action, panels, mainPanel, player))
			++passes;
		else
			++failures;
	}

	holds.erase(remove_if(holds.begin(), holds.end(),
		[tick](const Hold &hold) { return hold.untilTick <= tick; }), holds.end());
	if(!holds.empty())
	{
		// The engine must finish its current step before it takes new commands.
		Engine &engine = mainPanel.GetEngine();
		engine.Wait();
		for(const Hold &hold : holds)
			engine.GiveCommand(hold.command);
	}
}



bool ServerScript::IsDone(uint64_t tick) const
{
	return next >= actions.size() && tick >= lastTick;
}



int ServerScript::Failures() const
{
	return failures;
}



int ServerScript::Passes() const
{
	return passes;
}



bool ServerScript::Check(const Action &action, UI &panels, MainPanel &mainPanel, const PlayerInfo &player) const
{
	const vector<string> &want = action.expectation;
	const Ship *flagship = player.Flagship();
	const bool inFlight = !player.GetPlanet() && panels.IsTop(&mainPanel);
	const double speed = flagship ? flagship->Velocity().Length() : 0.;

	bool result = false;
	string actual;
	if(want[0] == "landed")
		result = player.GetPlanet();
	else if(want[0] == "flying")
		result = inFlight;
	else if(want[0] == "moving")
		result = inFlight && flagship && speed > .01;
	else if(want[0] == "faster-than" && want.size() == 2)
	{
		double minimum = 0.;
		result = inFlight && flagship && ParseDouble(want[1], minimum) && speed > minimum;
	}
	else if(want[0] == "stopped")
		result = inFlight && flagship && speed <= .01;
	else if(want[0] == "planet" && want.size() == 2)
	{
		actual = player.GetPlanet() ? player.GetPlanet()->TrueName() : "none";
		result = actual == want[1];
	}
	else if(want[0] == "system" && want.size() == 2)
	{
		actual = player.GetSystem() ? player.GetSystem()->TrueName() : "none";
		result = actual == want[1];
	}
	else if(want[0] == "cargo" && want.size() == 3)
	{
		// Tons of a commodity the player owns: the pooled hold while landed plus
		// each ship's own hold, where cargo moves on take-off.
		int64_t tons = player.Cargo().Get(want[1]);
		for(const shared_ptr<Ship> &ship : player.Ships())
			tons += ship->Cargo().Get(want[1]);
		actual = to_string(tons);
		result = actual == want[2];
	}
	else if(want[0] == "mission" && want.size() == 2)
	{
		// An active mission, by its true name. Failed missions stay in the list
		// until Endless Sky removes them, so they don't count.
		result = any_of(player.Missions().begin(), player.Missions().end(),
			[&want](const Mission &mission) { return mission.TrueName() == want[1] && !mission.IsFailed(); });
		for(const Mission &mission : player.Missions())
			if(!mission.IsFailed())
				actual += (actual.empty() ? "" : ", ") + mission.TrueName();
		actual = "active: " + (actual.empty() ? "none" : actual);
	}
	else if(want[0] == "condition" && want.size() == 3)
	{
		actual = to_string(player.Conditions().Get(want[1]));
		result = actual == want[2];
	}
	else if((want[0] == "target" || want[0] == "scan-target") && want.size() == 2)
	{
		int index = -1;
		const shared_ptr<Ship> chosen = flagship
			? (want[0] == "target" ? flagship->GetTargetShip() : flagship->GetScanTargetShip()) : nullptr;
		for(size_t i = 0; i < player.Ships().size(); ++i)
			if(chosen && player.Ships()[i] == chosen)
				index = static_cast<int>(i);
		actual = chosen ? (index >= 0 ? to_string(index) : "another ship") : "none";
		result = actual == want[1];
	}
	else if((want[0] == "cargo-scan-above" || want[0] == "cargo-scan-below") && want.size() == 2)
	{
		// The flagship's cargo scan progress, 0 to 1.
		double limit = 0.;
		actual = flagship ? to_string(flagship->CargoScanFraction()) : "no flagship";
		result = flagship && ParseDouble(want[1], limit)
			&& (want[0] == "cargo-scan-above" ? flagship->CargoScanFraction() > limit
				: flagship->CargoScanFraction() < limit);
	}
	else if(want[0] == "spawned-alive-at-least" && want.size() == 2)
	{
		// How many spawned ships are still fighting: not destroyed or disabled, and
		// in the player's system (a fighter in its carrier's bay is in none). The
		// log adds the count for each government and how many have been lost.
		int alive = 0;
		map<string, int> byGovernment;
		for(const weak_ptr<Ship> &weak : spawned)
		{
			const shared_ptr<Ship> ship = weak.lock();
			if(!ship || ship->IsDestroyed() || ship->IsDisabled() || ship->GetSystem() != player.GetSystem())
				continue;
			++alive;
			++byGovernment[ship->GetGovernment() ? ship->GetGovernment()->TrueName() : "none"];
		}
		actual = to_string(alive);
		for(const auto &[government, count] : byGovernment)
			actual += ", " + government + " " + to_string(count);
		actual += "; lost or docked " + to_string(static_cast<int>(spawned.size()) - alive);
		int minimum = 0;
		const auto parsed = from_chars(want[1].data(), want[1].data() + want[1].size(), minimum);
		result = parsed.ec == errc() && alive >= minimum;
	}
	else if(want[0] == "panels" && want.size() == 2)
	{
		// How many panels are open, MainPanel included: 2 is landed with no shop open.
		actual = to_string(panels.Stack().size());
		result = actual == want[1];
	}
	else
		actual = "unknown expectation";

	string description;
	for(const string &word : want)
		description += (description.empty() ? "" : " ") + word;
	Logger::Log("script: tick " + to_string(action.tick) + " expect " + description + ": "
		+ (result ? "pass" : "FAIL") + (actual.empty() ? "" : " (actual: " + actual + ")")
		+ " speed " + to_string(speed), result ? Logger::Level::INFO : Logger::Level::ERROR);
	return result;
}



void ServerScript::Report(const Action &action, MainPanel &mainPanel, const PlayerInfo &player) const
{
	// The engine may still be calculating this tick; read the finished state.
	mainPanel.GetEngine().Wait();
	const Ship *flagship = player.Flagship();
	string text = "none";
	if(flagship && !player.GetPlanet())
	{
		char buffer[200];
		snprintf(buffer, sizeof(buffer), "%.17g %.17g velocity %.17g %.17g facing %.17g",
			flagship->Position().X(), flagship->Position().Y(), flagship->Velocity().X(),
			flagship->Velocity().Y(), flagship->Facing().Degrees());
		text = buffer;
	}
	else if(player.GetPlanet())
		text = "landed on " + player.GetPlanet()->TrueName();
	Logger::Log("script: tick " + to_string(action.tick) + " report flagship " + text, Logger::Level::INFO);
}
