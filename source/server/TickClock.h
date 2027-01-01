/* TickClock.h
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

#include <chrono>
#include <cstdint>



// Schedules server mode's fixed-rate simulation ticks. A tick that runs past
// its deadline is never dropped: the next tick starts at once and the schedule
// restarts from that moment, so the simulation runs late instead of skipping
// time. Overruns are counted so the caller can log them.
class TickClock {
public:
	using Clock = std::chrono::steady_clock;


public:
	TickClock(int ticksPerSecond, Clock::time_point start);

	// Mark the end of one tick's work at the given time. Returns how long to
	// wait before starting the next tick (zero if this tick overran).
	Clock::duration EndTick(Clock::time_point now);

	// The number of ticks completed so far.
	uint64_t Ticks() const;
	// The nominal length of one tick.
	Clock::duration Period() const;

	// Overrun statistics since the last call to TakeOverrunReport().
	struct OverrunReport {
		uint64_t count = 0;
		Clock::duration worst{};
	};
	OverrunReport TakeOverrunReport();
	// The total number of overruns since the clock started.
	uint64_t TotalOverruns() const;


private:
	// The deadline of the Nth tick after the base is computed from N, so the
	// schedule never drifts from rounding the period.
	Clock::time_point Deadline() const;


private:
	int ticksPerSecond;
	Clock::duration period;
	Clock::time_point base;
	uint64_t ticksSinceBase = 1;
	uint64_t ticks = 0;
	uint64_t totalOverruns = 0;
	OverrunReport pending;
};
