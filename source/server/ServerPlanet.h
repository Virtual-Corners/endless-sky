/* ServerPlanet.h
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

#include "Protocol.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>

class Planet;
class PlayerInfo;
class UI;



// Server mode's side of the planet screens, which the controller rebuilds.
// Endless Sky fires some events when a screen opens: spaceport missions and
// news when the spaceport opens, landing offers while the planet screen is on
// top. With nobody opening screens here, each landing fires them once, on
// landing, and picks one spaceport news item for everyone. Trades apply
// against the player's state when they arrive, as the trading panel would.
class ServerPlanet {
public:
	// Longest string PLANET carries, in bytes; longer ones are cut at a
	// character boundary. The controller refuses longer strings.
	static constexpr size_t MAX_STRING = 1024;

	// Once per tick before the panels step. The planet screen is open once
	// landing has run (cargo pooled, missions paid); the landing's news is
	// picked then. The planet panel must be on top for an offer, as it must
	// be for the spaceport's in single-player.
	void Step(PlayerInfo &player, UI &panels, bool planetOpen, bool planetPanelOnTop);
	// Buy (positive) or sell (negative) a commodity now, at the current price,
	// as far as credits, hold space, and cargo allow. Only with the planet
	// screen on top: nothing covers the trading panel in single-player, and a
	// conversation's saves would drop the trade.
	Protocol::Traded Trade(PlayerInfo &player, const Protocol::Trade &trade, bool planetPanelOnTop) const;
	// The PLANET payload once the planet screen is open: empty before that
	// and in flight.
	std::string Payload(const PlayerInfo &player) const;


private:
	void PickNews(const PlayerInfo &player, const Planet &planet);


private:
	const Planet *landedOn = nullptr;
	bool ready = false;
	bool offersDone = true;
	bool blockedDone = true;
	std::minstd_rand newsRandom{static_cast<std::minstd_rand::result_type>(
		std::chrono::steady_clock::now().time_since_epoch().count())};
	std::string newsSpeaker;
	std::string newsMessage;
	std::string newsPortrait;
};
