/* TickClock.cpp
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

#include "TickClock.h"

#include <algorithm>

using namespace std;



TickClock::TickClock(int ticksPerSecond, Clock::time_point start)
	: ticksPerSecond(max(1, ticksPerSecond)),
	period(chrono::duration_cast<Clock::duration>(chrono::nanoseconds(1000000000 / this->ticksPerSecond))),
	base(start)
{
}



TickClock::Clock::duration TickClock::EndTick(Clock::time_point now)
{
	++ticks;
	const Clock::time_point deadline = Deadline();
	if(now <= deadline)
	{
		++ticksSinceBase;
		return deadline - now;
	}

	// This tick overran. Run the next one at once, and restart the schedule
	// from now rather than bursting to catch up.
	const Clock::duration late = now - deadline;
	++totalOverruns;
	++pending.count;
	pending.worst = max(pending.worst, late);
	base = now;
	ticksSinceBase = 1;
	return Clock::duration::zero();
}



uint64_t TickClock::Ticks() const
{
	return ticks;
}



TickClock::Clock::duration TickClock::Period() const
{
	return period;
}



TickClock::OverrunReport TickClock::TakeOverrunReport()
{
	OverrunReport report = pending;
	pending = OverrunReport();
	return report;
}



uint64_t TickClock::TotalOverruns() const
{
	return totalOverruns;
}



TickClock::Clock::time_point TickClock::Deadline() const
{
	const auto nanoseconds = chrono::nanoseconds(static_cast<int64_t>(ticksSinceBase * 1000000000ULL / ticksPerSecond));
	return base + chrono::duration_cast<Clock::duration>(nanoseconds);
}
