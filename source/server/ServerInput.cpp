/* ServerInput.cpp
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

#include "ServerInput.h"

#include "../UI.h"

#include "../SDL.h"

using namespace std;

namespace {
	// The input is written and read on the main thread, between simulation steps
	// (the engine's calculation reads the aim point only while the main thread
	// waits for it).
	uint64_t held = 0;
	bool hasAim = false;
	Point aim;
	ServerInput::Clock::time_point updated;
	bool everUpdated = false;
}



Command ServerInput::ToCommand(uint64_t bits)
{
	static const Command COMMANDS[BIT_COUNT] = {
		Command::FORWARD, Command::LEFT, Command::RIGHT, Command::BACK, Command::AFTERBURNER, Command::PRIMARY,
		Command::SECONDARY, Command::SELECT, Command::LAND, Command::BOARD, Command::HAIL, Command::SCAN,
		Command::JUMP, Command::FLEET_JUMP, Command::TARGET, Command::NEAREST, Command::NEAREST_ASTEROID,
		Command::DEPLOY, Command::CLOAK, Command::AUTOSTEER, Command::SHIFT, Command::MOUSE_TURNING_HOLD,
		Command::AIM_TURRET_HOLD, Command::FIGHT, Command::GATHER, Command::HOLD_POSITION, Command::HOLD_FIRE,
		Command::AMMO, Command::HARVEST, Command::NONE, Command::STOP, Command::NONE,
	};
	Command command;
	for(int bit = 0; bit < BIT_COUNT; ++bit)
		if(bits & (uint64_t(1) << bit))
			command |= COMMANDS[bit];
	return command;
}



void ServerInput::Set(uint64_t bits, bool withAim, Point point, Clock::time_point now)
{
	held = bits & VALID_BITS;
	hasAim = withAim;
	if(withAim)
		aim = point;
	updated = now;
	everUpdated = true;
}



void ServerInput::Reset()
{
	held = 0;
	hasAim = false;
	everUpdated = false;
}



uint64_t ServerInput::HeldBits(Clock::time_point now)
{
	if(!everUpdated || now - updated >= STALE_AFTER)
		return 0;
	return held;
}



Command ServerInput::Held(Clock::time_point now)
{
	return ToCommand(HeldBits(now));
}



bool ServerInput::HasAim(Clock::time_point now)
{
	// A stale aim point is dropped like stale keys, so a silent controller
	// can't leave the ship steering or aiming at its last point.
	return hasAim && everUpdated && now - updated < STALE_AFTER;
}



Point ServerInput::Aim()
{
	return aim;
}



void ServerInput::PressKey(UI &panels, int key)
{
	for(const bool down : {true, false})
	{
		SDL_Event event{};
#ifdef ES_USE_SDL3
		event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
		event.key.key = key;
		event.key.down = down;
#else
		event.type = down ? SDL_KEYDOWN : SDL_KEYUP;
		event.key.keysym.sym = key;
		event.key.state = down ? SDL_PRESSED : SDL_RELEASED;
#endif
		panels.Handle(event);
	}
}
