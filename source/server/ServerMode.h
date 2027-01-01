/* ServerMode.h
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

class PlayerInfo;



// Headless server mode: runs one pilot's universe with no window, no OpenGL
// context, no sprites for drawing, and no audio, advancing the simulation at a
// fixed 60 ticks per second. Nothing here knows about any particular front end.
namespace ServerMode {
	// Whether the command line asks for server mode ("--server").
	bool IsRequested(const char *const *argv);
	// Run server mode until it is told to stop. Returns the process exit code.
	int Run(const char *const *argv, PlayerInfo &player);
	// Whether this process is running server mode. Hooks in Endless Sky's own
	// code use this to skip UI-only behavior, such as help dialogs.
	bool IsRunning();
}
