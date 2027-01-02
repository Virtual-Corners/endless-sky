/* ServerInput.h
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
#include "../Point.h"

#include <chrono>
#include <cstdint>

class UI;



// The controller's input in server mode: the held-key bitmask from the last
// COMMAND message, and an optional world-space aim point. Endless Sky's engine
// reads the held keys in place of the keyboard, so its own key-press
// detection, debounce, and modifier rules run unchanged.
namespace ServerInput {
	using Clock = std::chrono::steady_clock;

	// Wire bits of the held-key bitmask (docs/server-protocol.md). These are the
	// protocol's own numbering, not Endless Sky's internal command bits.
	enum Bit : int {
		FORWARD, LEFT, RIGHT, BACK, AFTERBURNER, PRIMARY, SECONDARY, SELECT, LAND, BOARD, HAIL, SCAN, JUMP,
		FLEET_JUMP, TARGET, NEAREST, NEAREST_ASTEROID, DEPLOY, CLOAK, AUTOSTEER, SHIFT, MOUSE_TURNING_HOLD,
		AIM_TURRET_HOLD, FIGHT, GATHER, HOLD_POSITION, HOLD_FIRE, AMMO, HARVEST,
		// Server mode only: leave the planet (the planet panel's depart key).
		TAKE_OFF,
		// Endless Sky's "Stop your ship", which the windowed game reads as
		// Shift+BACK. Its own bit lets a crew's merged input keep it when
		// another player holds an unshifted key.
		STOP,
		// Endless Sky's "Toggle turret tracking", a main-panel key the engine
		// never reads: server mode toggles the setting on each press.
		TURRET_TRACKING,
		BIT_COUNT
	};
	// BOARD, HAIL, and SCAN open screens (boarding, hailing, scan results) that
	// a controller can't close until server mode surfaces panels, and AMMO is a
	// main-panel key the engine never reads, so the protocol refuses all four.
	constexpr uint64_t VALID_BITS = ((uint64_t(1) << BIT_COUNT) - 1)
		& ~(uint64_t(1) << BOARD) & ~(uint64_t(1) << HAIL) & ~(uint64_t(1) << SCAN) & ~(uint64_t(1) << AMMO);
	// A bitmask with no update for this long counts as all keys released.
	constexpr std::chrono::milliseconds STALE_AFTER{250};

	// The engine commands for a wire bitmask (TAKE_OFF and TURRET_TRACKING have
	// no engine command).
	// STOP is the engine's own stop command.
	Command ToCommand(uint64_t bits);

	// Store the controller's latest input.
	void Set(uint64_t bits, bool hasAim, Point aim, Clock::time_point now);
	// Forget all input (no controller).
	void Reset();
	// The held bits as of now: none if the last update is STALE_AFTER old or more.
	uint64_t HeldBits(Clock::time_point now);
	Command Held(Clock::time_point now);
	// Whether the latest input, if not stale, carried an aim point.
	bool HasAim(Clock::time_point now);
	Point Aim();

	// Send a key press and release through the active panels, exactly as a
	// keyboard would (for panels that read keys, such as the planet panel).
	void PressKey(UI &panels, int key);
}
