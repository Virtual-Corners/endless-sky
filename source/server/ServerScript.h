/* ServerScript.h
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

#pragma once

#include "../Command.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

class MainPanel;
class PlayerInfo;
class Ship;
class UI;



// A scripted input harness for server-mode tests. A script is an Endless Sky
// data file:
//
//   script
//       at 60 key d
//       at 120 command "Forward thrust" 60
//       at 200 expect flying
//
// "key" sends a key press and release through the active panels, exactly as a
// keyboard would. "command" holds an engine command for the given number of
// ticks. "expect" checks the game state at that tick: landed, flying, moving,
// "faster-than <speed>", stopped (in flight), "planet <name>", or
// "system <name>". Failed expectations are logged and counted. "report" logs
// the flagship's position, velocity, and facing, so two runs can be compared.
class ServerScript {
public:
	bool Load(const std::filesystem::path &path, std::string &error);

	// Run every step due at this tick.
	void Step(uint64_t tick, UI &panels, MainPanel &mainPanel, const PlayerInfo &player);
	// Whether every step has run.
	bool IsDone(uint64_t tick) const;
	int Failures() const;
	int Passes() const;


private:
	struct Action {
		uint64_t tick = 0;
		enum class Type { KEY, COMMAND, EXPECT, REPORT, SAVE, LAND_ON, TARGET, SCAN_TARGET, SPAWN, DESTROY_FLAGSHIP }
			type = Type::KEY;
		// For LAND_ON: the planet to make the flagship's landing target.
		// For SPAWN: the fleet to place, its government, and how many copies.
		std::string planet;
		std::string government;
		int count = 0;
		// For TARGET and SCAN_TARGET: an index into the player's ships (0 is the
		// flagship), or -1 for none.
		int ship = -1;
		int key = 0;
		Command command;
		uint64_t duration = 1;
		std::vector<std::string> expectation;
		// The step's position in the script, for error messages.
		int line = 0;
	};
	struct Hold {
		Command command;
		uint64_t untilTick = 0;
	};


private:
	void Report(const Action &action, MainPanel &mainPanel, const PlayerInfo &player) const;
	bool Check(const Action &action, UI &panels, MainPanel &mainPanel, const PlayerInfo &player) const;


private:
	std::vector<Action> actions;
	std::vector<Hold> holds;
	size_t next = 0;
	uint64_t lastTick = 0;
	int failures = 0;
	int passes = 0;
	// Ships placed by spawn steps, to count how many are still flying.
	std::vector<std::weak_ptr<Ship>> spawned;
};
