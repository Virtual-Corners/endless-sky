/* ServerSave.h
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

#include <filesystem>
#include <string>

class PlayerInfo;



// Saving in server mode. A crew's career is one save that must survive a
// crash or a full disk: every file is written to a new file and swapped in,
// and a missing save falls back to its newest backup.
namespace ServerSave {
	// Write a file so a crash mid-write leaves the old one: write "<path>.new",
	// flush it to disk, then rename it over the path. Returns false, with the
	// reason in `error`, if any step fails (a full disk, for one); the old
	// file is left as it was.
	bool WriteAtomic(const std::filesystem::path &path, const std::string &data, std::string &error);
	// Before loading: find the pilot's save in this config's saves folder even
	// if recent.txt names another path (a restored or moved career), and if
	// the save is gone (a crash after Endless Sky moved it to a backup, or
	// failed saves), restore its newest backup under the save's name. Points
	// recent.txt at the save. Returns what it did, for the log, or "".
	std::string RecoverRecent();
	// Whether the config ever had a pilot: recent.txt, or any save or backup
	// in the saves folder. A new pilot is never started over one: that would
	// bury a career that failed to load.
	bool HasSaves();
	// Whether a pilot name part is safe for a file name: 1 to 32 ASCII letters
	// and digits.
	bool IsValidNamePart(const std::string &part);
	// Start a new pilot from the start with this identifier, named first and
	// last, and save it. A start with no ship buys the start planet's cheapest
	// ship. Returns an error, or "".
	std::string NewPilot(PlayerInfo &player, const std::string &start, const std::string &first,
		const std::string &last);
}
