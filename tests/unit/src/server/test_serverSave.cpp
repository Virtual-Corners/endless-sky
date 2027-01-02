/* test_serverSave.cpp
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
#include "../../../../source/server/ServerSave.h"

// ... and any system includes needed for the test file.
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace { // test namespace

// #region mock data
std::filesystem::path TemporaryDirectory()
{
	const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
	std::filesystem::path dir = std::filesystem::temp_directory_path() / ("es-server-save-" + std::to_string(stamp));
	std::filesystem::create_directories(dir);
	return dir;
}

std::string ReadAll(const std::filesystem::path &path)
{
	std::ifstream in(path, std::ios::binary);
	std::stringstream out;
	out << in.rdbuf();
	return out.str();
}
// #endregion mock data



// #region unit tests
TEST_CASE( "WriteAtomic replaces a file and leaves no temporary behind", "[serverSave]" ) {
	const auto dir = TemporaryDirectory();
	const auto path = dir / "Crew Pilot.txt";
	std::string error;
	REQUIRE( ServerSave::WriteAtomic(path, "first", error) );
	REQUIRE( ServerSave::WriteAtomic(path, "second save", error) );
	CHECK( ReadAll(path) == "second save" );
	CHECK_FALSE( std::filesystem::exists(dir / "Crew Pilot.txt.new") );
	std::filesystem::remove_all(dir);
}

TEST_CASE( "WriteAtomic keeps the old file when the write fails", "[serverSave]" ) {
	const auto dir = TemporaryDirectory();
	const auto path = dir / "Crew Pilot.txt";
	std::string error;
	REQUIRE( ServerSave::WriteAtomic(path, "last good save", error) );
	// The temporary file can't be created: a directory holds its name.
	std::filesystem::create_directory(dir / "Crew Pilot.txt.new");
	CHECK_FALSE( ServerSave::WriteAtomic(path, "cut off", error) );
	CHECK_FALSE( error.empty() );
	CHECK( ReadAll(path) == "last good save" );
	CHECK_FALSE( ServerSave::WriteAtomic(dir / "missing" / "file.txt", "x", error) );
	std::filesystem::remove_all(dir);
}

TEST_CASE( "New pilot names are plain letters and digits", "[serverSave]" ) {
	CHECK( ServerSave::IsValidNamePart("ST3fa9c2b1") );
	CHECK_FALSE( ServerSave::IsValidNamePart("") );
	CHECK_FALSE( ServerSave::IsValidNamePart("../x") );
	CHECK_FALSE( ServerSave::IsValidNamePart("two words") );
	CHECK_FALSE( ServerSave::IsValidNamePart(std::string(33, 'a')) );
}
// #endregion unit tests



} // test namespace
