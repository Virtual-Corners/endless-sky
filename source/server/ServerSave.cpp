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
#include "../Phrase.h"
#include "../PilotProfile.h"
#include "../Planet.h"
#include "../PlayerInfo.h"
#include "../Preferences.h"
#include "../Ship.h"
#include "../StartConditions.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <system_error>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

using namespace std;

namespace {
	// Replace `to` with `from` in one step. Windows: MoveFileExW replaces an
	// existing file and, with write-through, returns once the move is on disk.
	// Elsewhere rename(2) replaces it; syncing the directory makes the new
	// entry survive a power loss.
	bool Replace(const filesystem::path &from, const filesystem::path &to, string &error)
	{
#ifdef _WIN32
		if(!MoveFileExW(from.wstring().c_str(), to.wstring().c_str(),
				MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
		{
			error = "error " + to_string(GetLastError()) + " replacing the file";
			return false;
		}
#else
		if(rename(from.string().c_str(), to.string().c_str()) != 0)
		{
			error = strerror(errno);
			return false;
		}
		int directory = open(to.parent_path().string().c_str(), O_RDONLY);
		if(directory >= 0)
		{
			fsync(directory);
			close(directory);
		}
#endif
		return true;
	}



	// The pilot saves in the saves folder that aren't backups.
	vector<filesystem::path> PilotSaves()
	{
		vector<filesystem::path> out;
		for(const filesystem::path &path : Files::List(Files::Saves()))
		{
			const string name = path.filename().string();
			// Backups (~~previous-N) and snapshots (Name~Title) have a "~".
			if(name.ends_with(".txt") && name.find('~') == string::npos)
				out.push_back(path);
		}
		return out;
	}
}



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
		ok = Replace(temporary, path, error);
	if(!ok)
	{
		error_code ignored;
		filesystem::remove(temporary, ignored);
	}
	return ok;
}



string ServerSave::RecoverRecent()
{
	const filesystem::path recentFile = Files::Config() / "recent.txt";
	string recent = Files::Read(recentFile);
	while(!recent.empty() && recent.back() <= ' ')
		recent.pop_back();
	string error;
	string done;

	// recent.txt holds an absolute path. A career restored from a backup or
	// moved to another volume keeps its saves but not that path, so look for
	// the save by its name in this config's saves folder.
	filesystem::path save;
	if(recent.ends_with(".txt"))
		save = Files::Saves() / filesystem::path(recent).filename();
	else
	{
		// No recent.txt: a career has one pilot, so use its save if there's one.
		const vector<filesystem::path> saves = PilotSaves();
		if(saves.size() != 1)
			return "";
		save = saves.front();
	}
	const string stem = save.string().substr(0, save.string().length() - 4);

	if(!Files::Exists(save))
	{
		// A crash after Endless Sky moved the save to its backups and before the
		// new one was written, or failed saves (a full disk) that shifted the
		// backups along. The lowest-numbered backup left is the newest.
		const int count = max(Preferences::GetPreviousSaveCount(), 1);
		filesystem::path backup;
		for(int i = 1; i <= count && backup.empty(); ++i)
			if(Files::Exists(stem + "~~previous-" + to_string(i) + ".txt"))
				backup = stem + "~~previous-" + to_string(i) + ".txt";
		if(backup.empty())
			return "";
		if(!WriteAtomic(save, Files::Read(backup), error))
			return "the save was missing and its backup couldn't be restored: " + error;
		done = "the save was missing; restored its newest backup, " + backup.filename().string() + ".";
	}
	if(recent != save.string())
	{
		if(!WriteAtomic(recentFile, save.string() + '\n', error))
			return done + " recent.txt couldn't be updated: " + error;
		done += (done.empty() ? "" : " ") + string("recent.txt now names this config's save.");
	}
	return done;
}



bool ServerSave::HasSaves()
{
	// recent.txt is written with every save, so a config that has one had a
	// pilot, even if its saves folder didn't come back from a restore.
	if(Files::Exists(Files::Config() / "recent.txt"))
		return true;
	for(const filesystem::path &path : Files::List(Files::Saves()))
		if(path.filename().string().ends_with(".txt"))
			return true;
	return false;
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

	// The default start has no ship: a new player buys one at the start
	// planet's shipyard. Until the crew has a shipyard screen (qmsh, 2C), the
	// new pilot buys the cheapest one there with its own credits, as a player
	// would, so its debts and money are the start's.
	if(player.Ships().empty())
	{
		const Planet *planet = player.GetPlanet();
		const Ship *cheapest = nullptr;
		if(planet)
			for(const Ship *model : planet->ShipyardStock())
				if(!cheapest || model->Cost() < cheapest->Cost())
					cheapest = model;
		if(!cheapest)
			return "the start planet has no shipyard to buy a first ship from.";
		if(!player.BuyShip(cheapest, GameData::Phrases().Get("civilian")->Get()))
			return "the new pilot can't afford the start planet's cheapest ship.";
	}
	player.Save();
	if(!Files::Exists(Files::Saves() / (first + " " + last + ".txt")))
		return "the new pilot couldn't be saved.";
	return "";
}
