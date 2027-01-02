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

#include "../Armament.h"
#include "../AsteroidField.h"
#include "../Body.h"
#include "../Engine.h"
#include "../Flotsam.h"
#include "../GameData.h"
#include "../Government.h"
#include "../Hardpoint.h"
#include "../Minable.h"
#include "../Outfit.h"
#include "../Planet.h"
#include "../PlayerInfo.h"
#include "../Preferences.h"
#include "../Projectile.h"
#include "Protocol.h"
#include "../Ship.h"
#include "../ShipEvent.h"
#include "../image/Sprite.h"
#include "../StellarObject.h"
#include "../Swizzle.h"
#include "../System.h"
#include "../Visual.h"
#include "../Weapon.h"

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
	vector<string> &frames, const string &extra)
{
	if(count == numeric_limits<uint16_t>::max())
		return false;
	++count;
	Protocol::Writer object(Protocol::Type::SNAPSHOT);
	object.U32(id).U8(static_cast<uint8_t>(kind)).U32(SpriteId(body.GetSprite(), frames))
		.F32(body.Position().X()).F32(body.Position().Y())
		.F32(body.Velocity().X()).F32(body.Velocity().Y())
		.F32(body.Facing().Degrees()).F32(body.GetFrame(writeStep)).F32(body.Zoom());
	objects += object.Payload() + extra;
	return true;
}



uint32_t ServerState::ModelId(const Ship &ship, vector<string> &frames)
{
	const string key = ship.TrueModelName() + '\n' + ship.VariantName();
	auto it = modelIds.find(key);
	if(it != modelIds.end())
		return it->second;
	const uint32_t id = static_cast<uint32_t>(modelIds.size() + 1);
	modelIds[key] = id;
	Protocol::Writer model(Protocol::Type::MODEL);
	model.U32(id).Str(ship.TrueModelName());
	auto engines = [&model](const vector<Ship::EnginePoint> &points) {
		const size_t count = min<size_t>(points.size(), numeric_limits<uint8_t>::max());
		model.U8(static_cast<uint8_t>(count));
		for(size_t i = 0; i < count; ++i)
			model.F32(points[i].X()).F32(points[i].Y()).F32(points[i].zoom).F32(points[i].facing.Degrees())
				.U8(points[i].side).U8(points[i].steering);
	};
	engines(ship.EnginePoints());
	engines(ship.ReverseEnginePoints());
	engines(ship.SteeringEnginePoints());
	frames.push_back(model.Finish());
	return id;
}



uint32_t ServerState::OutfitId(const Outfit *outfit, vector<string> &frames)
{
	if(!outfit)
		return 0;
	auto it = outfitIds.find(outfit);
	if(it != outfitIds.end())
		return it->second;
	const uint32_t id = static_cast<uint32_t>(outfitIds.size() + 1);
	outfitIds[outfit] = id;
	auto first = [this, &frames](const vector<pair<Drawable, int>> &sprites) {
		return sprites.empty() ? 0 : SpriteId(sprites.front().first.GetSprite(), frames);
	};
	const shared_ptr<const Weapon> &weapon = outfit->GetWeapon();
	const uint32_t flare = first(outfit->FlareSprites());
	const uint32_t reverse = first(outfit->ReverseFlareSprites());
	const uint32_t steering = first(outfit->SteeringFlareSprites());
	const uint32_t hardpoint = weapon ? SpriteId(weapon->HardpointSprite().GetSprite(), frames) : 0;
	frames.push_back(Protocol::Writer(Protocol::Type::OUTFIT).U32(id).Str(outfit->TrueName())
		.U32(flare).U32(reverse).U32(steering).U32(hardpoint).Finish());
	return id;
}



uint16_t ServerState::SwizzleId(const Swizzle *swizzle, vector<string> &frames)
{
	if(!swizzle || swizzle->IsIdentity())
		return 0;
	auto it = swizzleIds.find(swizzle);
	if(it != swizzleIds.end())
		return it->second;
	if(swizzleIds.size() >= numeric_limits<uint16_t>::max())
		return 0;
	const uint16_t id = static_cast<uint16_t>(swizzleIds.size() + 1);
	swizzleIds[swizzle] = id;
	Protocol::Writer message(Protocol::Type::SWIZZLE);
	message.U16(id).Str(swizzle->TrueName());
	const float *matrix = swizzle->MatrixPtr();
	for(int i = 0; i < 16; ++i)
		message.F32(matrix[i]);
	frames.push_back(message.Finish());
	return id;
}



void ServerState::SendLook(uint32_t id, const Ship &ship, vector<string> &frames)
{
	const uint32_t model = ModelId(ship, frames);
	Protocol::Writer look(Protocol::Type::SHIP_LOOK);
	look.U32(id).U32(model);
	// Outfits that draw engine flares, each with how many are installed.
	vector<pair<uint32_t, int>> flares;
	for(const auto &[outfit, count] : ship.Outfits())
		if(!outfit->FlareSprites().empty() || !outfit->ReverseFlareSprites().empty()
				|| !outfit->SteeringFlareSprites().empty())
			flares.emplace_back(OutfitId(outfit, frames), count);
	const size_t flareCount = min<size_t>(flares.size(), numeric_limits<uint8_t>::max());
	look.U8(static_cast<uint8_t>(flareCount));
	for(size_t i = 0; i < flareCount; ++i)
		look.U32(flares[i].first).U16(static_cast<uint16_t>(min(flares[i].second, 65535)));
	const vector<Hardpoint> &hardpoints = ship.Weapons();
	const size_t pointCount = min<size_t>(hardpoints.size(), numeric_limits<uint8_t>::max());
	look.U8(static_cast<uint8_t>(pointCount));
	for(size_t i = 0; i < pointCount; ++i)
	{
		const Hardpoint &point = hardpoints[i];
		look.F32(point.GetPoint().X()).F32(point.GetPoint().Y()).U8(point.IsTurret() ? 1 : 0)
			.U32(OutfitId(point.GetOutfit(), frames)).F32(point.GetIdleAngle().Degrees());
	}
	// What a HUD shows for a ship it targets.
	const Government *government = ship.GetGovernment();
	look.Str(ship.GivenName()).Str(ship.DisplayModelName())
		.Str(government ? government->DisplayName() : string("No Government"));
	string &sent = lookPayloads[id];
	if(sent == look.Payload())
		return;
	sent = look.Payload();
	frames.push_back(look.Finish());
}



string ServerState::ShipExtra(const Ship &ship, vector<string> &frames)
{
	const double steering = ship.SteeringDirection();
	const uint8_t flags = (ship.IsThrusting() ? 1 : 0) | (ship.IsReversing() ? 2 : 0)
		| (ship.IsSteering() && steering < 0. ? 4 : 0) | (ship.IsSteering() && steering > 0. ? 8 : 0);
	Protocol::Writer extra(Protocol::Type::SNAPSHOT);
	extra.U16(SwizzleId(ship.GetSwizzle(), frames)).U8(flags).F32(static_cast<float>(ship.Cloaking()));
	return extra.Payload();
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



const System *ServerState::GalaxySystem(uint16_t index) const
{
	return index < galaxy.size() ? galaxy[index] : nullptr;
}



vector<const Planet *> ServerState::OfferedPlanets(const PlayerInfo &player, const System &system)
{
	vector<const Planet *> planets;
	if(!player.CanView(system))
		return planets;
	const Ship *flagship = player.Flagship();
	for(const StellarObject &object : system.Objects())
		if(object.HasSprite() && object.HasValidPlanet() && !object.GetPlanet()->IsWormhole()
				&& object.GetPlanet()->IsAccessible(flagship))
			planets.push_back(object.GetPlanet());
	return planets;
}



// The systems the pilot's map shows, as Endless Sky's map chooses them: valid,
// accessible, and seen. Names only where the pilot knows them; colors, links,
// and planets only where the pilot can view the system.
void ServerState::WriteGalaxy(uint64_t tick, const PlayerInfo &player, vector<string> &frames)
{
	const bool landed = player.GetPlanet();
	if(!galaxyDue && tick < lastGalaxyCheck + GALAXY_CHECK_TICKS && landed == galaxyLanded)
		return;
	galaxyDue = false;
	lastGalaxyCheck = tick;
	galaxyLanded = landed;

	vector<const System *> seen;
	for(const auto &it : GameData::Systems())
	{
		const System &candidate = it.second;
		if(candidate.IsValid() && !candidate.Inaccessible() && player.HasSeen(candidate))
			seen.push_back(&candidate);
		if(seen.size() == Protocol::NO_SYSTEM)
			break;
	}
	map<const System *, uint16_t> index;
	for(size_t i = 0; i < seen.size(); ++i)
		index[seen[i]] = static_cast<uint16_t>(i);

	const Ship *flagship = player.Flagship();
	Protocol::Writer message(Protocol::Type::GALAXY);
	message.U16(static_cast<uint16_t>(seen.size()));
	for(const System *entry : seen)
	{
		const bool canView = player.CanView(*entry);
		message.Str(player.KnowsName(*entry) ? entry->DisplayName() : string());
		message.F32(entry->Position().X()).F32(entry->Position().Y());
		const Government *government = entry->GetGovernment();
		const float *color = government && canView ? government->GetColor().Get() : nullptr;
		for(int i = 0; i < 3; ++i)
			message.U8(color ? static_cast<uint8_t>(clamp(color[i], 0.f, 1.f) * 255.f + .5f) : 0);
		uint8_t flags = 0;
		if(canView)
			flags |= 1;
		if(canView && entry->IsInhabited(flagship))
			flags |= 2;
		if(entry == player.GetSystem())
			flags |= 4;
		if(player.HasVisited(*entry))
			flags |= 8;
		message.U8(flags);
		// Each link once, from its lower index, between two seen systems one of
		// which the pilot can view (as the map draws them).
		vector<uint16_t> links;
		for(const System *link : entry->Links())
		{
			auto found = index.find(link);
			if(found != index.end() && found->second > index[entry] && (canView || player.CanView(*link)))
				links.push_back(found->second);
		}
		links.resize(min<size_t>(links.size(), 255));
		message.U8(static_cast<uint8_t>(links.size()));
		for(uint16_t link : links)
			message.U16(link);
		vector<string> planets;
		for(const Planet *planet : OfferedPlanets(player, *entry))
			if(planets.size() < 255)
				planets.push_back(planet->DisplayName());
		message.U8(static_cast<uint8_t>(planets.size()));
		for(const string &name : planets)
			message.Str(name);
	}
	const string payload = message.Payload();
	if(payload == galaxyPayload)
		return;
	galaxyPayload = payload;
	galaxy = std::move(seen);
	galaxyIndex = std::move(index);
	frames.push_back(message.Finish());
	// Indexes may have moved: the route is sent again with the new ones.
	routePayload.clear();
}



// The travel plan, next jump first, and the destination planet.
void ServerState::WriteRoute(const PlayerInfo &player, vector<string> &frames)
{
	const vector<const System *> &plan = player.TravelPlan();
	Protocol::Writer message(Protocol::Type::ROUTE);
	const size_t count = min<size_t>(plan.size(), Protocol::NO_SYSTEM - 1);
	message.U16(static_cast<uint16_t>(count));
	for(size_t i = 0; i < count; ++i)
	{
		auto found = galaxyIndex.find(plan[plan.size() - 1 - i]);
		message.U16(found != galaxyIndex.end() ? found->second : Protocol::NO_SYSTEM);
	}
	const Planet *destination = player.TravelDestination();
	message.Str(destination ? destination->DisplayName() : string());
	const string payload = message.Payload();
	if(payload == routePayload)
		return;
	routePayload = payload;
	frames.push_back(message.Finish());
}



void ServerState::Write(uint64_t tick, const PlayerInfo &player, const Engine &engine, vector<string> &frames)
{
	const System *current = player.GetSystem();
	if(current != system)
		galaxyDue = true;
	WriteGalaxy(tick, player, frames);
	WriteRoute(player, frames);
	if(current != system)
	{
		// A new system: every object id from the old one is retired.
		system = current;
		sharedIds.clear();
		projectileIds.clear();
		visualIds.clear();
		lookPayloads.clear();
		stellarIds.clear();
		asteroidIds.clear();
		frames.push_back(Protocol::Writer(Protocol::Type::SYSTEM)
			.Str(system ? system->TrueName() : string()).Finish());
	}

	const Ship *flagship = player.Flagship();
	const Planet *planet = player.GetPlanet();
	const bool inFlight = flagship && !planet;
	const Point center = flagship ? flagship->Position() : Point();
	writeStep = engine.step;
	auto nearby = [&center](const Point &position) {
		return position.Distance(center) <= NEARBY;
	};

	string objects;
	uint16_t count = 0;
	uint32_t flagshipId = 0;
	uint32_t targetId = 0;
	// The target's shields and hull, for the HUD, while it's in this system and
	// targetable (as Endless Sky's own HUD shows them).
	float targetShields = 0.f;
	float targetHull = 0.f;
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
			SendLook(id, *ship, frames);
			if(AddObject(objects, count, id, Kind::SHIP, *ship, frames, ShipExtra(*ship, frames)))
				shipIds[ship.get()] = id;
		}
		auto it = shipIds.find(flagship);
		flagshipId = it == shipIds.end() ? 0 : it->second;
		const shared_ptr<Ship> target = flagship->GetTargetShip();
		it = shipIds.find(target.get());
		targetId = it == shipIds.end() ? 0 : it->second;
		if(targetId && target->GetSystem() == flagship->GetSystem() && target->IsTargetable())
		{
			targetShields = static_cast<float>(max(0., min(1., target->ShieldFraction())));
			targetHull = static_cast<float>(max(0., min(1., target->HullFraction())));
		}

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

		// Effects (explosions, impacts, engine flames): short-lived, so their
		// ids come from a counter hook like projectiles'.
		map<uint32_t, uint32_t> liveVisuals;
		for(const Visual &visual : engine.visuals)
		{
			auto found = visualIds.find(visual.StreamId());
			const uint32_t id = found == visualIds.end() ? ++nextId : found->second;
			liveVisuals[visual.StreamId()] = id;
			if(nearby(visual.Position()))
				AddObject(objects, count, id, Kind::EFFECT, visual, frames);
		}
		visualIds.swap(liveVisuals);

		for(const shared_ptr<Flotsam> &item : engine.flotsam)
			if(nearby(item->Position()))
				AddObject(objects, count, SharedId(item), Kind::FLOTSAM, *item, frames);

		// Forget objects that are gone, so the map doesn't grow without bound.
		for(auto it = sharedIds.begin(); it != sharedIds.end(); )
			if(it->second.first.expired())
			{
				lookPayloads.erase(it->second.second);
				it = sharedIds.erase(it);
			}
			else
				++it;
	}

	Protocol::Writer snapshot(Protocol::Type::SNAPSHOT);
	// Endless Sky keeps a destroyed flagship as the player's flagship (the game
	// is over, but nothing clears it), so it's flagged rather than left out.
	const bool destroyed = flagship && flagship->IsDestroyed();
	const bool focused = Preferences::Has(Preferences::TURRETS_FOCUS_FIRE);
	snapshot.U64(tick).U8((planet ? 1 : 0) | (flagship ? 2 : 0) | (destroyed ? 4 : 0) | (focused ? 8 : 0))
		.U8(alerts)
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
	snapshot.F32(targetShields).F32(targetHull);
	snapshot.U16(count).Raw(objects);
	frames.push_back(snapshot.Finish());
}
