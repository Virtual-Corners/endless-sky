/* Visual.h
Copyright (c) 2017 by Michael Zahniser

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

#include "Body.h"

#include "Angle.h"
#include "Point.h"

#include <cstdint>

class Effect;



// A Visual is the object created by an Effect. This is a separate class from
// Effect to allow it to be much more lightweight.
class Visual : public Body {
public:
	Visual() = default;
	Visual(const Effect &effect, Point pos, Point vel, Angle facing, Point hitVelocity = Point(),
		double inheritedZoom = 1., double parentZoom = 1.);

	// Step the effect forward.
	void Move();

	// server-mode hook: a number no other visual in this process has, for the
	// state stream (Endless Sky keeps visuals in a vector with no identity).
	uint32_t StreamId() const;


private:
	// server-mode hook: see StreamId().
	static uint32_t NextStreamId();
	uint32_t streamId = NextStreamId();

	Angle spin;
	int lifetime = 0;
};
