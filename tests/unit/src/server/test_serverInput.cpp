/* test_serverInput.cpp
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

#include "es-test.hpp"

// Include only the tested class's header.
#include "../../../../source/server/ServerInput.h"

// ... and any system includes needed for the test file.
#include <chrono>

namespace { // test namespace

// #region mock data
using ServerInput::Bit;
using ServerInput::Clock;

uint64_t Wire(Bit bit)
{
	return uint64_t(1) << bit;
}

// Command has no equality operator: two commands match when neither has a bit the other lacks.
bool Same(const Command &a, const Command &b)
{
	return !a.AndNot(b) && !b.AndNot(a);
}
// #endregion mock data



// #region unit tests
TEST_CASE( "Wire bits map to the engine's commands", "[serverInput]" ) {
	CHECK( Same(ServerInput::ToCommand(Wire(ServerInput::FORWARD)), Command::FORWARD) );
	CHECK( Same(ServerInput::ToCommand(Wire(ServerInput::SHIFT) | Wire(ServerInput::BACK)),
		Command::SHIFT | Command::BACK) );
	CHECK( Same(ServerInput::ToCommand(Wire(ServerInput::HARVEST)), Command::HARVEST) );
	CHECK( Same(ServerInput::ToCommand(Wire(ServerInput::FLEET_JUMP)), Command::FLEET_JUMP) );
	// TAKE_OFF is handled by server mode, not the engine.
	CHECK_FALSE( ServerInput::ToCommand(Wire(ServerInput::TAKE_OFF)) );
	CHECK( Same(ServerInput::ToCommand(Wire(ServerInput::STOP)), Command::STOP) );
	CHECK( ServerInput::VALID_BITS & Wire(ServerInput::STOP) );
	// TURRET_TRACKING toggles a setting in server mode: no engine command.
	CHECK_FALSE( ServerInput::ToCommand(Wire(ServerInput::TURRET_TRACKING)) );
	CHECK( ServerInput::VALID_BITS & Wire(ServerInput::TURRET_TRACKING) );
	// Every wire bit below TAKE_OFF maps to its own engine command.
	const uint64_t all = (uint64_t(1) << ServerInput::TAKE_OFF) - 1;
	for(int bit = 0; bit < ServerInput::TAKE_OFF; ++bit)
	{
		const Command one = ServerInput::ToCommand(uint64_t(1) << bit);
		CHECK( one );
		CHECK_FALSE( ServerInput::ToCommand(all & ~(uint64_t(1) << bit)).Has(one) );
	}
	CHECK_FALSE( ServerInput::VALID_BITS & Wire(ServerInput::BOARD) );
	CHECK_FALSE( ServerInput::VALID_BITS & Wire(ServerInput::HAIL) );
	CHECK_FALSE( ServerInput::VALID_BITS & Wire(ServerInput::AMMO) );
	CHECK_FALSE( ServerInput::VALID_BITS & Wire(ServerInput::SCAN) );
	CHECK( ServerInput::VALID_BITS & Wire(ServerInput::TAKE_OFF) );
	CHECK_FALSE( ServerInput::VALID_BITS >> ServerInput::BIT_COUNT );
}

TEST_CASE( "Held keys go stale", "[serverInput]" ) {
	ServerInput::Reset();
	const Clock::time_point start{};
	CHECK( ServerInput::HeldBits(start) == 0 );
	ServerInput::Set(Wire(ServerInput::FORWARD), false, Point(), start);
	// No update for 250 ms counts as all keys released.
	CHECK( ServerInput::HeldBits(start + std::chrono::milliseconds(249)) == Wire(ServerInput::FORWARD) );
	CHECK( ServerInput::HeldBits(start + std::chrono::milliseconds(250)) == 0 );
	CHECK( Same(ServerInput::Held(start), Command::FORWARD) );
	CHECK_FALSE( ServerInput::HasAim(start) );
	// Bits beyond the protocol's are dropped.
	ServerInput::Set(~uint64_t(0), true, Point(3., 4.), start);
	CHECK( ServerInput::HeldBits(start) == ServerInput::VALID_BITS );
	CHECK( ServerInput::HasAim(start) );
	CHECK( ServerInput::Aim().X() == 3. );
	// The aim point goes stale with the keys.
	CHECK( ServerInput::HasAim(start + std::chrono::milliseconds(249)) );
	CHECK_FALSE( ServerInput::HasAim(start + std::chrono::milliseconds(250)) );
	// A later input without an aim point clears it.
	ServerInput::Set(0, false, Point(), start);
	CHECK_FALSE( ServerInput::HasAim(start) );
	ServerInput::Reset();
	CHECK( ServerInput::HeldBits(start) == 0 );
}
// #endregion unit tests



} // test namespace
