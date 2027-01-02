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

#include <cstdint>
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
	// Once per tick before the panels step. The planet panel must be on top
	// for an offer, as it must be for the spaceport's in single-player.
	void Step(PlayerInfo &player, UI &panels, bool planetPanelOnTop);
	// Buy (positive) or sell (negative) a commodity now, at the current price,
	// as far as credits, hold space, and cargo allow.
	Protocol::Traded Trade(PlayerInfo &player, const Protocol::Trade &trade) const;
	// The PLANET payload while landed: empty in flight.
	std::string Payload(const PlayerInfo &player) const;


private:
	void PickNews(const PlayerInfo &player, const Planet &planet);


private:
	const Planet *landedOn = nullptr;
	bool offersDone = true;
	std::string newsSpeaker;
	std::string newsMessage;
	std::string newsPortrait;
};
