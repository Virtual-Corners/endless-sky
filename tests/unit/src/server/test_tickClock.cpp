/* test_tickClock.cpp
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
#include "../../../../source/server/TickClock.h"

// ... and any system includes needed for the test file.
#include <chrono>

namespace { // test namespace

// #region mock data
using Clock = TickClock::Clock;
using std::chrono::milliseconds;
using std::chrono::microseconds;
// #endregion mock data



// #region unit tests
TEST_CASE( "TickClock keeps a fixed 60 ticks per second", "[tickClock]" ) {
	const Clock::time_point start{};
	TickClock clock(60, start);
	const auto period = clock.Period();
	CHECK( std::chrono::duration_cast<microseconds>(period).count() == 16666 );

	SECTION( "A fast tick waits until its deadline" ) {
		const auto wait = clock.EndTick(start + milliseconds(5));
		CHECK( wait == start + period - (start + milliseconds(5)) );
		CHECK( clock.Ticks() == 1 );
		CHECK( clock.TotalOverruns() == 0 );
	}
	SECTION( "Deadlines advance by one period per tick, so 60 on-time ticks span one second" ) {
		Clock::time_point now = start;
		for(int i = 0; i < 60; ++i)
			now += clock.EndTick(now + milliseconds(1)) + milliseconds(1);
		CHECK( clock.Ticks() == 60 );
		CHECK( clock.TotalOverruns() == 0 );
		// Exact: deadlines come from the tick count, so rounding the period never drifts.
		CHECK( now - start == std::chrono::seconds(1) );
	}
}

TEST_CASE( "TickClock runs late instead of dropping ticks", "[tickClock]" ) {
	const Clock::time_point start{};
	TickClock clock(60, start);
	const auto period = clock.Period();

	// The first tick takes 50 ms, about three periods.
	Clock::time_point now = start + milliseconds(50);
	CHECK( clock.EndTick(now) == Clock::duration::zero() );
	CHECK( clock.TotalOverruns() == 1 );

	// The next tick is not skipped or doubled up: its deadline is one period after
	// the overrun, so a tick that finishes in 1 ms waits out the rest of it.
	CHECK( clock.EndTick(now + milliseconds(1)) == period - milliseconds(1) );
	CHECK( clock.Ticks() == 2 );
	CHECK( clock.TotalOverruns() == 1 );

	const auto report = clock.TakeOverrunReport();
	CHECK( report.count == 1 );
	CHECK( report.worst == milliseconds(50) - period );
	// Taking the report clears it, but not the total.
	CHECK( clock.TakeOverrunReport().count == 0 );
	CHECK( clock.TotalOverruns() == 1 );
}
// #endregion unit tests



} // test namespace
