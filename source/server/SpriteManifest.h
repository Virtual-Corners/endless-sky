/* SpriteManifest.h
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



// The sprite manifest carries what the simulation needs to know about every
// sprite (width, height, frame count, area, and per-frame collision masks), so
// server mode can fill sprite data without loading any images.
//
// It's written from the image files with the game's own decoding and mask
// tracing, stamped with the server build ID, and loaded by server mode, which
// refuses a manifest from another build.
namespace SpriteManifest {
	// Write the manifest from the image files of every source. Only the list of
	// sources needs to be loaded.
	bool Write(const std::filesystem::path &path, std::string &error);
	// Fill every sprite's dimensions, area, and collision masks from the
	// manifest. Call after the data-only load and before scaling masks.
	bool Load(const std::filesystem::path &path, std::string &error);
	// Compare the manifest with the image files, check that masks rebuilt from
	// it collide exactly like traced ones, and check sizes and masks against the
	// game's own image load, which must already have run. Returns false and
	// describes every difference.
	bool Compare(const std::filesystem::path &path, std::string &report);
}
