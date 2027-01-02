/* ServerState.h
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

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

class Body;
class Engine;
class Outfit;
class Planet;
class PlayerInfo;
class Ship;
class Sprite;
class Swizzle;
class System;



// Builds the world-state stream: SYSTEM, SPRITE, and SNAPSHOT frames (see
// docs/server-protocol.md). It reads the engine's simulation, which must not be
// running while it does (call Engine::Wait() first).
class ServerState {
public:
	// Objects other than ships and stellar objects are sent only within this
	// distance of the flagship.
	static constexpr double NEARBY = 4000.;

	// Alert causes in SNAPSHOT (server-protocol.md).
	static constexpr uint8_t ALERT_HOSTILE_TARGET = 1;
	static constexpr uint8_t ALERT_DAMAGED = 2;
	static constexpr uint8_t ALERT_SCANNED = 4;

	// Note this tick's alert causes. Call every tick, after the engine's step
	// finishes and before the next one starts, so each of its events is seen
	// once; the next SNAPSHOT reports everything noted since the last one.
	void Observe(const PlayerInfo &player, const Engine &engine);
	// Append this tick's frames: a SYSTEM frame if the pilot entered a new
	// system, SPRITE frames for sprites not yet described, then the SNAPSHOT.
	void Write(uint64_t tick, const PlayerInfo &player, const Engine &engine, std::vector<std::string> &frames);
	// The system at an index of the last GALAXY sent, or null.
	const System *GalaxySystem(uint16_t index) const;
	// The planets GALAXY lists for a system, which PLOT may name as the
	// destination: landable, drawn, not wormholes, in a system the pilot can view.
	static std::vector<const Planet *> OfferedPlanets(const PlayerInfo &player, const System &system);


private:
	enum class Kind : uint8_t {
		SHIP = 1,
		STELLAR = 2,
		MINABLE = 3,
		ASTEROID = 4,
		PROJECTILE = 5,
		FLOTSAM = 6,
		EFFECT = 7,
	};

	// An id for an object known by a shared pointer. A new object at a freed
	// object's address gets a new id, since the old weak pointer has expired.
	template<class T>
	uint32_t SharedId(const std::shared_ptr<T> &object);
	uint32_t SpriteId(const Sprite *sprite, std::vector<std::string> &frames);
	// Add an object to the snapshot, unless it's full. Returns whether it was
	// added. `extra` is appended after the common fields (a ship's look).
	bool AddObject(std::string &objects, uint16_t &count, uint32_t id, Kind kind, const Body &body,
		std::vector<std::string> &frames, const std::string &extra = std::string());
	// Drawing descriptors (mvds): each is sent once, before its first use.
	uint32_t ModelId(const Ship &ship, std::vector<std::string> &frames);
	uint32_t OutfitId(const Outfit *outfit, std::vector<std::string> &frames);
	uint16_t SwizzleId(const Swizzle *swizzle, std::vector<std::string> &frames);
	// A ship's model, engine outfits, and hardpoints: before its first
	// snapshot, and again whenever they change.
	void SendLook(uint32_t id, const Ship &ship, std::vector<std::string> &frames);
	// The per-ship fields a snapshot adds after the common ones.
	std::string ShipExtra(const Ship &ship, std::vector<std::string> &frames);
	// The known map (GALAXY) and the travel plan (ROUTE), each when it changes.
	void WriteGalaxy(uint64_t tick, const PlayerInfo &player, std::vector<std::string> &frames);
	void WriteRoute(const PlayerInfo &player, std::vector<std::string> &frames);


private:
	const System *system = nullptr;
	uint32_t nextId = 0;
	std::map<const void *, std::pair<std::weak_ptr<const void>, uint32_t>> sharedIds;
	std::map<uint32_t, uint32_t> projectileIds;
	// Stellar objects and asteroids, by index, for the current system.
	std::vector<uint32_t> stellarIds;
	std::vector<uint32_t> asteroidIds;
	std::map<const Sprite *, uint32_t> spriteIds;
	// Keyed by model and variant name: a variant can move its engines.
	std::map<std::string, uint32_t> modelIds;
	std::map<const Outfit *, uint32_t> outfitIds;
	std::map<const Swizzle *, uint16_t> swizzleIds;
	std::map<uint32_t, uint32_t> visualIds;
	// The last SHIP_LOOK payload sent for each live ship, so a look is sent
	// again when it changes (new outfits after a landing).
	std::map<uint32_t, std::string> lookPayloads;
	// Engine::step at the snapshot being written, for animation frames.
	int writeStep = 0;

	// The systems of the last GALAXY, in its order, and their indexes.
	std::vector<const System *> galaxy;
	std::map<const System *, uint16_t> galaxyIndex;
	std::string galaxyPayload;
	std::string routePayload;
	// The map is checked at least this often (and on a new system or a landing).
	static constexpr uint64_t GALAXY_CHECK_TICKS = 60;
	uint64_t lastGalaxyCheck = 0;
	bool galaxyLanded = false;
	bool galaxyDue = true;

	uint8_t alerts = 0;
	const Ship *lastFlagship = nullptr;
	int lastDamageTimer = 0;
	// Engine::step when last observed: it doesn't advance while the engine waits.
	int lastStep = 0;
};
