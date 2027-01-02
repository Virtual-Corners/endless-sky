/* ServerState.cpp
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

#include "ServerState.h"

#include "../AsteroidField.h"
#include "../Body.h"
#include "../Engine.h"
#include "../Flotsam.h"
#include "../Government.h"
#include "../Minable.h"
#include "../Planet.h"
#include "../PlayerInfo.h"
#include "../Projectile.h"
#include "Protocol.h"
#include "../Ship.h"
#include "../ShipEvent.h"
#include "../image/Sprite.h"
#include "../StellarObject.h"
#include "../System.h"

#include <algorithm>
#include <cmath>
#include <limits>

using namespace std;

namespace {
	// Decorative asteroids repeat every this many units in each direction.
	constexpr double ASTEROID_WRAP = 4096.;
}



template<class T>
uint32_t ServerState::SharedId(const shared_ptr<T> &object)
{
	auto it = sharedIds.find(object.get());
	if(it != sharedIds.end() && !it->second.first.expired())
		return it->second.second;
	const uint32_t id = ++nextId;
	sharedIds[object.get()] = make_pair(weak_ptr<const void>(object), id);
	return id;
}



uint32_t ServerState::SpriteId(const Sprite *sprite, vector<string> &frames)
{
	if(!sprite)
		return 0;
	auto it = spriteIds.find(sprite);
	if(it != spriteIds.end())
		return it->second;
	const uint32_t id = static_cast<uint32_t>(spriteIds.size() + 1);
	spriteIds[sprite] = id;
	frames.push_back(Protocol::Writer(Protocol::Type::SPRITE)
		.U32(id).Str(sprite->Name()).F32(sprite->Width()).F32(sprite->Height())
		.U16(static_cast<uint16_t>(min(sprite->Frames(), 65535))).Finish());
	return id;
}



bool ServerState::AddObject(string &objects, uint16_t &count, uint32_t id, Kind kind, const Body &body,
	vector<string> &frames)
{
	if(count == numeric_limits<uint16_t>::max())
		return false;
	++count;
	Protocol::Writer object(Protocol::Type::SNAPSHOT);
	object.U32(id).U8(static_cast<uint8_t>(kind)).U32(SpriteId(body.GetSprite(), frames))
		.F32(body.Position().X()).F32(body.Position().Y())
		.F32(body.Velocity().X()).F32(body.Velocity().Y())
		.F32(body.Facing().Degrees());
	objects += object.Payload();
	return true;
}



void ServerState::Observe(const PlayerInfo &player, const Engine &engine)
{
	const Ship *flagship = player.Flagship();
	if(!flagship || player.GetPlanet() || flagship->IsDestroyed())
	{
		// Nothing from flight carries over to a landed or lost ship.
		lastFlagship = nullptr;
		alerts = 0;
		return;
	}

	// Hit: a weapon or a hazard struck the flagship since the last tick.
	// Ship::DoTakeDamage resets the damage overlay timer on every hit, and
	// only there; the ship's own shield costs (firing, thrusting, cloaking)
	// never do, so those aren't mistaken for an attack. The timer counts down
	// each step, so a hit shows as a timer that didn't go down. The engine
	// doesn't step while a conversation or dialog covers the main panel, and
	// a ship jumping or landing skips the count down, so only a tick that
	// stepped with the ship in normal flight counts.
	const int timer = flagship->DamageOverlayTimer();
	const bool stepped = engine.step != lastStep;
	lastStep = engine.step;
	const bool counting = stepped && !flagship->IsHyperspacing() && !flagship->IsLanding();
	if(counting && flagship == lastFlagship && timer > 0 && timer >= lastDamageTimer)
		alerts |= ALERT_DAMAGED;
	lastFlagship = flagship;
	lastDamageTimer = timer;

	// A ship hostile to the player has the flagship as its target.
	for(const shared_ptr<Ship> &ship : engine.ships)
		if(ship.get() != flagship && ship->GetSystem() == flagship->GetSystem() && !ship->IsDestroyed()
				&& !ship->IsDisabled() && ship->GetGovernment() && ship->GetGovernment()->IsEnemy()
				&& ship->GetTargetShip().get() == flagship)
		{
			alerts |= ALERT_HOSTILE_TARGET;
			break;
		}

	// Another ship finished a cargo or outfit scan of the flagship. The step
	// that just finished left its events here; the next step moves them on.
	for(const ShipEvent &event : engine.eventQueue)
		if((event.Type() & (ShipEvent::SCAN_CARGO | ShipEvent::SCAN_OUTFITS))
				&& event.Target().get() == flagship && event.Actor().get() != flagship)
			alerts |= ALERT_SCANNED;
}



void ServerState::Write(uint64_t tick, const PlayerInfo &player, const Engine &engine, vector<string> &frames)
{
	const System *current = player.GetSystem();
	if(current != system)
	{
		// A new system: every object id from the old one is retired.
		system = current;
		sharedIds.clear();
		projectileIds.clear();
		stellarIds.clear();
		asteroidIds.clear();
		frames.push_back(Protocol::Writer(Protocol::Type::SYSTEM)
			.Str(system ? system->TrueName() : string()).Finish());
	}

	const Ship *flagship = player.Flagship();
	const Planet *planet = player.GetPlanet();
	const bool inFlight = flagship && !planet;
	const Point center = flagship ? flagship->Position() : Point();
	auto nearby = [&center](const Point &position) {
		return position.Distance(center) <= NEARBY;
	};

	string objects;
	uint16_t count = 0;
	uint32_t flagshipId = 0;
	uint32_t targetId = 0;
	uint32_t targetStellarId = 0;
	if(inFlight)
	{
		// Ships in this system: the flagship, escorts, and everyone else. Fully
		// cloaked ships that aren't the pilot's are hidden, as on screen.
		// The flagship goes first, so a full snapshot always has it, and only
		// ships actually sent can be named as the flagship or the target.
		map<const Ship *, uint32_t> shipIds;
		vector<shared_ptr<Ship>> ordered;
		for(const shared_ptr<Ship> &ship : engine.ships)
			if(ship.get() == flagship)
				ordered.insert(ordered.begin(), ship);
			else
				ordered.push_back(ship);
		for(const shared_ptr<Ship> &ship : ordered)
		{
			if(ship->GetSystem() != system || (ship->IsCloaked() && !ship->IsYours()))
				continue;
			const uint32_t id = SharedId(ship);
			if(AddObject(objects, count, id, Kind::SHIP, *ship, frames))
				shipIds[ship.get()] = id;
		}
		auto it = shipIds.find(flagship);
		flagshipId = it == shipIds.end() ? 0 : it->second;
		const shared_ptr<Ship> target = flagship->GetTargetShip();
		it = shipIds.find(target.get());
		targetId = it == shipIds.end() ? 0 : it->second;

		if(system)
		{
			const vector<StellarObject> &stellar = system->Objects();
			stellarIds.resize(stellar.size());
			for(size_t i = 0; i < stellar.size(); ++i)
			{
				if(!stellarIds[i])
					stellarIds[i] = ++nextId;
				if(AddObject(objects, count, stellarIds[i], Kind::STELLAR, stellar[i], frames)
						&& flagship->GetTargetStellar() == &stellar[i])
					targetStellarId = stellarIds[i];
			}
		}

		for(const shared_ptr<Minable> &minable : engine.asteroids.minables)
			if(nearby(minable->Position()))
				AddObject(objects, count, SharedId(minable), Kind::MINABLE, *minable, frames);

		// Send the copy of each repeating asteroid nearest the flagship.
		const auto &asteroids = engine.asteroids.asteroids;
		asteroidIds.resize(asteroids.size());
		for(size_t i = 0; i < asteroids.size(); ++i)
		{
			if(!asteroidIds[i])
				asteroidIds[i] = ++nextId;
			Point offset = asteroids[i].Position() - center;
			offset = Point(offset.X() - ASTEROID_WRAP * round(offset.X() / ASTEROID_WRAP),
				offset.Y() - ASTEROID_WRAP * round(offset.Y() / ASTEROID_WRAP));
			if(offset.Length() > NEARBY)
				continue;
			const Body copy(asteroids[i], center + offset, asteroids[i].Velocity(), asteroids[i].Facing());
			AddObject(objects, count, asteroidIds[i], Kind::ASTEROID, copy, frames);
		}

		// Every live projectile keeps its id, even while out of range, so one
		// that comes back into range is still the same object.
		map<uint32_t, uint32_t> liveProjectiles;
		for(const Projectile &projectile : engine.projectiles)
		{
			auto found = projectileIds.find(projectile.StreamId());
			const uint32_t id = found == projectileIds.end() ? ++nextId : found->second;
			liveProjectiles[projectile.StreamId()] = id;
			if(nearby(projectile.Position()))
				AddObject(objects, count, id, Kind::PROJECTILE, projectile, frames);
		}
		projectileIds.swap(liveProjectiles);

		for(const shared_ptr<Flotsam> &item : engine.flotsam)
			if(nearby(item->Position()))
				AddObject(objects, count, SharedId(item), Kind::FLOTSAM, *item, frames);

		// Forget objects that are gone, so the map doesn't grow without bound.
		for(auto it = sharedIds.begin(); it != sharedIds.end(); )
			it = it->second.first.expired() ? sharedIds.erase(it) : next(it);
	}

	Protocol::Writer snapshot(Protocol::Type::SNAPSHOT);
	// Endless Sky keeps a destroyed flagship as the player's flagship (the game
	// is over, but nothing clears it), so it's flagged rather than left out.
	const bool destroyed = flagship && flagship->IsDestroyed();
	snapshot.U64(tick).U8((planet ? 1 : 0) | (flagship ? 2 : 0) | (destroyed ? 4 : 0)).U8(alerts)
		.Str(planet ? planet->TrueName() : string()).U32(flagshipId).U32(targetId).U32(targetStellarId);
	alerts = 0;
	// A destroyed ship's hull is negative, so fractions are clamped to the range
	// the protocol promises.
	auto fraction = [](double value) { return static_cast<float>(max(0., min(1., value))); };
	if(flagship)
		snapshot.F32(fraction(flagship->ShieldFraction())).F32(fraction(flagship->HullFraction()))
			.F32(fraction(flagship->EnergyFraction())).F32(static_cast<float>(max(0., flagship->HeatFraction())))
			.F32(fraction(flagship->FuelFraction()));
	else
		snapshot.F32(0.f).F32(0.f).F32(0.f).F32(0.f).F32(0.f);
	snapshot.U16(count).Raw(objects);
	frames.push_back(snapshot.Finish());
}
