/* ServerPlanet.cpp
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

#include "ServerPlanet.h"

#include "../CargoHold.h"
#include "../GameData.h"
#include "../Government.h"
#include "../Mission.h"
#include "../News.h"
#include "../Panel.h"
#include "../Planet.h"
#include "../PlayerInfo.h"
#include "../Port.h"
#include "../image/Sprite.h"
#include "../text/Substitutor.h"
#include "../System.h"
#include "../UI.h"

#include <algorithm>
#include <functional>
#include <random>
#include <vector>

using namespace std;

namespace {
	// What the spaceport's panels need, as PlanetPanel decides it.
	// Cut a string to PLANET's limit without splitting a UTF-8 character.
	string Clip(const string &value)
	{
		size_t length = min(value.size(), ServerPlanet::MAX_STRING);
		if(length < value.size())
			while(length && (static_cast<unsigned char>(value[length]) & 0xC0) == 0x80)
				--length;
		return value.substr(0, length);
	}



	bool HasSpaceport(const Planet &planet)
	{
		return planet.CanUseServices() && planet.HasNamedPort();
	}
}



void ServerPlanet::Step(PlayerInfo &player, UI &panels, bool planetOpen, bool planetPanelOnTop)
{
	const Planet *planet = player.GetPlanet();
	if(!planet || planet != landedOn)
	{
		landedOn = planet;
		ready = false;
		offersDone = false;
		blockedDone = false;
		newsSpeaker.clear();
		newsMessage.clear();
		newsPortrait.clear();
	}
	if(!planet)
		return;
	if(!ready && planetOpen)
	{
		ready = true;
		PickNews(player, *planet);
	}
	if(!ready || !planetPanelOnTop)
		return;
	if(offersDone)
	{
		// The spaceport panel checks every step it's on top; each blocked
		// mission's notice shows once, one after another as each closes.
		if(!blockedDone && HasSpaceport(*planet))
		{
			const Panel *before = panels.Top().get();
			player.HandleBlockedMissions(Mission::SPACEPORT, panels);
			blockedDone = panels.Top().get() == before;
		}
		return;
	}
	// The planet panel offers landing missions first, on this same step.
	if(player.MissionToOffer(Mission::LANDING))
		return;
	if(!HasSpaceport(*planet) || !planet->GetPort().HasService(Port::ServicesType::OffersMissions))
	{
		offersDone = true;
		blockedDone = true;
		return;
	}
	// One offer a step, as the spaceport panel makes them, until none is left.
	Mission *mission = player.MissionToOffer(Mission::SPACEPORT);
	if(mission)
		mission->Do(Mission::OFFER, player, &panels);
	else
		offersDone = true;
}



Protocol::Traded ServerPlanet::Trade(PlayerInfo &player, const Protocol::Trade &trade, bool planetPanelOnTop) const
{
	using Status = Protocol::TradeStatus;
	Protocol::Traded result{trade.request, Status::REFUSED, 0, string()};
	const Planet *planet = player.GetPlanet();
	const System *system = player.GetSystem();
	if(!planet || !system)
	{
		result.text = "The ship isn't landed.";
		return result;
	}
	if(!ready || planet != landedOn)
	{
		result.text = "The planet screen isn't open yet.";
		return result;
	}
	if(!planetPanelOnTop)
	{
		result.text = "A conversation or message is open over the planet screen, and the crew can't answer it yet.";
		return result;
	}
	if(!planet->CanUseServices() || !planet->GetPort().HasService(Port::ServicesType::Trading)
			|| !system->HasTrade())
	{
		result.text = "There's no trading here.";
		return result;
	}
	const auto &commodities = GameData::Commodities();
	// Only the commodities PLANET lists.
	if(trade.commodity >= min<size_t>(commodities.size(), 255))
	{
		result.text = "There's no such commodity.";
		return result;
	}
	const string &type = commodities[trade.commodity].name;
	const int64_t price = system->Trade(type);
	if(!price)
	{
		result.text = Clip(type + " isn't traded here.");
		return result;
	}
	int64_t amount = trade.amount;
	if(amount > 0)
	{
		amount = min(amount, min<int64_t>(player.Cargo().Free(), player.Accounts().Credits() / price));
		if(amount <= 0)
		{
			result.text = player.Cargo().Free() <= 0 ? "The hold is full." : "There aren't enough credits.";
			return result;
		}
		player.AdjustBasis(type, amount * price);
	}
	else if(amount < 0)
	{
		amount = max<int64_t>(amount, -player.Cargo().Get(type));
		if(!amount)
		{
			result.text = Clip("There's no " + type + " aboard to sell.");
			return result;
		}
		player.AdjustBasis(type, player.GetBasis(type, amount));
	}
	else
	{
		result.text = "Nothing to trade.";
		return result;
	}
	// As TradingPanel::Buy does it.
	amount = player.Cargo().Add(type, amount);
	player.Accounts().AddCredits(-amount * price);
	GameData::AddPurchase(*system, type, amount);
	result.status = Status::DONE;
	result.amount = static_cast<int32_t>(amount);
	return result;
}



string ServerPlanet::Payload(const PlayerInfo &player) const
{
	const Planet *planet = player.GetPlanet();
	const System *system = player.GetSystem();
	if(!planet || !system || !ready || planet != landedOn)
		return string();
	const Port &port = planet->GetPort();
	uint8_t services = 0;
	if(planet->CanUseServices())
	{
		if(port.HasService(Port::ServicesType::Trading) && system->HasTrade())
			services |= Protocol::PLANET_TRADING;
		if(port.HasService(Port::ServicesType::JobBoard))
			services |= Protocol::PLANET_JOBS;
		if(port.HasService(Port::ServicesType::Bank))
			services |= Protocol::PLANET_BANK;
		if(planet->HasNamedPort())
			services |= Protocol::PLANET_SPACEPORT;
		if(!planet->Shipyards().empty())
			services |= Protocol::PLANET_SHIPYARD;
		if(!planet->Outfitters().empty())
			services |= Protocol::PLANET_OUTFITTER;
		if(port.HasService(Port::ServicesType::HireCrew))
			services |= Protocol::PLANET_HIRE_CREW;
	}
	Protocol::Writer out(Protocol::Type::PLANET);
	out.Str(Clip(planet->DisplayName())).U8(services)
		.U64(static_cast<uint64_t>(player.Accounts().Credits()))
		.U32(static_cast<uint32_t>(max(0, player.Cargo().Free())))
		.U32(static_cast<uint32_t>(max(0, player.Cargo().Size())))
		.Str(Clip(newsSpeaker)).Str(Clip(newsMessage)).Str(Clip(newsPortrait));
	const auto &commodities = GameData::Commodities();
	const size_t count = min<size_t>(commodities.size(), 255);
	out.U8(static_cast<uint8_t>(count));
	for(size_t i = 0; i < count; ++i)
	{
		const string &type = commodities[i].name;
		out.Str(Clip(type)).U32(static_cast<uint32_t>(max(0, system->Trade(type))))
			.U32(static_cast<uint32_t>(max(0, player.Cargo().Get(type))));
	}
	return out.Payload();
}



// As SpaceportPanel picks it, once per landing.
void ServerPlanet::PickNews(const PlayerInfo &player, const Planet &planet)
{
	newsSpeaker.clear();
	newsMessage.clear();
	newsPortrait.clear();
	if(!HasSpaceport(planet) || !planet.GetPort().HasNews())
		return;
	vector<const News *> matches;
	for(const auto &it : GameData::SpaceportNews())
		if(!it.second.IsEmpty() && it.second.Matches(&planet))
			matches.push_back(&it.second);
	if(matches.empty())
		return;
	// The item from its own generator, seeded by the day and the planet, so a
	// seeded run picks the same item every time: its phrases and portrait
	// draw from Endless Sky's generator, and how many draws depends on the
	// item, so a clock seed would move seeded runs' later choices.
	minstd_rand pick(static_cast<minstd_rand::result_type>(
		hash<string>{}(planet.TrueName()) ^ static_cast<size_t>(player.GetDate().DaysSinceEpoch())));
	const News *news = matches[uniform_int_distribution<size_t>(0, matches.size() - 1)(pick)];
	const Sprite *portrait = news->Portrait();
	newsPortrait = portrait ? portrait->Name() : string();
	newsSpeaker = news->SpeakerName();
	Substitutor substitutor(&player);
	substitutor.Add("<planet>", planet.DisplayName());
	if(planet.GetGovernment())
		substitutor.Add("<government>", planet.GetGovernment()->DisplayName());
	newsMessage = substitutor.Expand(news->Message());
}
