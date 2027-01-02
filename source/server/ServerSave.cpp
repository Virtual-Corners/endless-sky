/* ServerSave.cpp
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

#include "ServerSave.h"

#include "../Files.h"
#include "../GameData.h"
#include "../Gamerules.h"
#include "../PilotProfile.h"
#include "../PlayerInfo.h"
#include "../StartConditions.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <system_error>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

using namespace std;



bool ServerSave::WriteAtomic(const filesystem::path &path, const string &data, string &error)
{
	filesystem::path temporary = path;
	temporary += ".new";
	FILE *file = fopen(temporary.string().c_str(), "wb");
	if(!file)
	{
		error = strerror(errno);
		return false;
	}
	bool ok = fwrite(data.data(), 1, data.size(), file) == data.size() && fflush(file) == 0;
#ifdef _WIN32
	ok = ok && _commit(_fileno(file)) == 0;
#else
	ok = ok && fsync(fileno(file)) == 0;
#endif
	if(!ok)
		error = strerror(errno);
	if(fclose(file) != 0 && ok)
	{
		ok = false;
		error = strerror(errno);
	}
	if(ok)
	{
		error_code code;
		filesystem::rename(temporary, path, code);
		if(code)
		{
			ok = false;
			error = code.message();
		}
	}
	if(!ok)
	{
		error_code ignored;
		filesystem::remove(temporary, ignored);
	}
	return ok;
}



string ServerSave::RecoverRecent()
{
	string recent = Files::Read(Files::Config() / "recent.txt");
	while(!recent.empty() && recent.back() <= ' ')
		recent.pop_back();
	if(recent.empty() || !recent.ends_with(".txt") || Files::Exists(recent))
		return "";
	const string backup = recent.substr(0, recent.length() - 4) + "~~previous-1.txt";
	if(!Files::Exists(backup))
		return "";
	string error;
	if(!WriteAtomic(recent, Files::Read(backup), error))
		return "the save was missing and its backup couldn't be restored: " + error;
	return "the save was missing; restored its newest backup.";
}



bool ServerSave::IsValidNamePart(const string &part)
{
	if(part.empty() || part.length() > 32)
		return false;
	for(char c : part)
		if(!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
			return false;
	return true;
}



string ServerSave::NewPilot(PlayerInfo &player, const string &start, const string &first, const string &last)
{
	const StartConditions *chosen = nullptr;
	for(const StartConditions &it : GameData::StartOptions())
		if(it.Identifier() == start)
			chosen = &it;
	if(!chosen)
		return "no start named \"" + start + "\" in the game data.";

	Gamerules gamerules;
	gamerules.Replace(GameData::DefaultGamerules());
	shared_ptr<PilotProfile> pilot = PilotProfile::NewProfile();
	pilot->New(gamerules);
	player.New(*chosen, pilot);
	player.SetName(first, last);
	player.Save();
	if(!Files::Exists(Files::Saves() / (first + " " + last + ".txt")))
		return "the new pilot couldn't be saved.";
	return "";
}
