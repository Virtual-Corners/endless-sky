# Server protocol

Server mode (see `server-mode.md`) is driven by one controller over a socket. This document is the protocol's contract. It's generic: it describes one pilot's universe and knows nothing about any particular front end.

**Protocol version: 5.** Version 2 added the snapshot's flagship-destroyed flag. Version 3 added the snapshot's alert causes. Version 4 added what a client needs to draw the view: each object's animation frame and zoom, each ship's swizzle, engine flags, and cloak, effect objects, and the `MODEL`, `OUTFIT`, `SWIZZLE`, and `SHIP_LOOK` descriptors. Version 5 added what a HUD shows of the target: its shields and hull in the snapshot, and each ship's name, type, and government in `SHIP_LOOK`. Any change to a message's layout or meaning bumps the version. Both sides refuse a version other than their own.

## Connection

- Server mode listens on `127.0.0.1` only, on the port given by `--server-port <port>`. Without that flag there is no socket. It listens before loading the game data, so a port conflict fails at once; a controller that connects early waits until loading finishes and `HELLO` arrives. The socket uses POSIX calls (Linux and macOS); Windows builds compile without it. Server mode ignores `SIGPIPE`.
- The controller's token is passed in the `ES_SERVER_TOKEN` environment variable (at least 16 characters), never on the command line, so it doesn't show in process listings. Server mode refuses to start with `--server-port` and no valid token.
- Server mode accepts one controller. Until the controller has authenticated, the simulation doesn't tick. If no controller connects within `--server-connect-timeout <seconds>` (default 30), server mode exits with status 2. A controller that connects must send `AUTH` within 5 seconds of `HELLO`, or server mode exits with status 2.
- Server mode stops listening once the controller authenticates, so later connections are refused by the system. A connection that closes before sending anything (a port probe) is dropped, and server mode goes on waiting for the controller. SIGTERM and SIGINT end the wait with status 0.
- A connection that stays silent for 5 seconds before `AUTH` is a protocol error, like any other. Only a process on the same machine can connect.
- Server mode removes `ES_SERVER_TOKEN` from its environment once it has read it.
- When the controller disconnects, server mode saves the pilot if landed (Endless Sky's own rule) and exits with status 0. The controller owns the process's lifetime.
- Server mode reads at most 64 KiB from the controller per tick and handles each complete frame as it arrives.
- Any protocol error ends the process with status 2, after a best-effort `ERROR` message: a bad frame, an unknown message type, a field out of range, a wrong token, a wrong version, or a message before authentication that isn't `AUTH`.

## Framing

Every message is a frame:

| Field | Type | Notes |
|---|---|---|
| length | u32 | Bytes that follow (type and body). At least 1. |
| type | u8 | Message type. |
| body | bytes | Per message type. |

All integers are little-endian. `f32` is an IEEE 754 single. `str` is a `u16` byte length followed by that many UTF-8 bytes. A frame from the controller may be at most 4,096 bytes long (length field included). Frames from server mode have no fixed limit.

## Handshake

1. On connect, server mode sends `HELLO`.
2. The controller sends `AUTH` within 5 seconds. Any other message, or none, is a protocol error.
3. If the version and token match, server mode sends `READY`, and the simulation starts ticking. Otherwise it sends `ERROR` and exits.

## Messages from server mode

### `HELLO` (0x01)

| Field | Type | Notes |
|---|---|---|
| magic | u32 | `0x56535345` ("ESSV" in memory order) |
| version | u16 | The protocol version. |
| build | str | The server build ID (see `server-mode.md`). |

### `READY` (0x03)

| Field | Type | Notes |
|---|---|---|
| tick | u64 | The tick the simulation starts from. |

### `ERROR` (0x7F)

| Field | Type | Notes |
|---|---|---|
| message | str | Why the connection is ending. Never contains the token. |

### `PONG` (0x11)

| Field | Type | Notes |
|---|---|---|
| nonce | u32 | Copied from `PING`. |
| tick | u64 | The current tick. |

### `SPRITE` (0x20)

Sent once per sprite, before the first `SNAPSHOT` that uses its id.

| Field | Type | Notes |
|---|---|---|
| sprite | u32 | The id snapshots use. Never 0. |
| name | str | Endless Sky's sprite name, such as `ship/star barge`. |
| width | f32 | Pixels at 1x. |
| height | f32 | Pixels at 1x. |
| frames | u16 | Animation frames. |

### `SYSTEM` (0x22)

Sent after `READY` and whenever the pilot enters a new system, before the first `SNAPSHOT` in it. Object ids from the previous system are retired.

| Field | Type | Notes |
|---|---|---|
| name | str | The system's true name. |

### `MODEL` (0x23)

Sent once per ship model and variant (a variant can move its engines), before the first `SHIP_LOOK` that uses it. Engine points are where a ship's flares draw.

| Field | Type | Notes |
|---|---|---|
| model | u32 | The id `SHIP_LOOK` uses. Never 0. |
| name | str | Endless Sky's true model name, such as `Star Barge`. |
| engines | engine list | Forward engine points. |
| reverse engines | engine list | Reverse engine points. |
| steering engines | engine list | Steering engine points. |

An engine list is a u8 count (at most 255; any more are left out), then per point: x (f32) and y (f32) in pixels at 1x from the sprite's center, with +y toward the ship's stern; zoom (f32), the flare's scale; facing (f32) in degrees, relative to the ship; side (u8: 0 drawn under the ship, 1 over it); steering (u8: 0 none, 1 left, 2 right; steering engines only).

### `OUTFIT` (0x24)

Sent once per outfit, before the first `SHIP_LOOK` that uses it.

| Field | Type | Notes |
|---|---|---|
| outfit | u32 | The id `SHIP_LOOK` uses. Never 0. |
| name | str | Endless Sky's true outfit name. |
| flare | u32 | A `SPRITE` id for the forward engine flare, or 0. |
| reverse flare | u32 | A `SPRITE` id for the reverse flare, or 0. |
| steering flare | u32 | A `SPRITE` id for the steering flare, or 0. |
| hardpoint | u32 | A `SPRITE` id drawn at a hardpoint holding this weapon, or 0. |

Only the first flare sprite of each kind is sent.

### `SWIZZLE` (0x25)

Sent once per swizzle, before the first `SNAPSHOT` that uses it. A swizzle recolors a ship's sprite for its government.

| Field | Type | Notes |
|---|---|---|
| swizzle | u16 | The id snapshots use. Never 0; 0 in a snapshot means no recoloring. |
| name | str | Endless Sky's swizzle name. |
| matrix | f32[16] | Endless Sky's 4x4 color matrix, as `Swizzle::MatrixPtr` gives it: entry 4i + j is how much input channel j (red, green, blue, alpha) adds to output channel i. |

### `SHIP_LOOK` (0x26)

Sent before the first `SNAPSHOT` that lists a ship, and again whenever its look changes (new outfits after a landing). A ship's look is forgotten with its id.

| Field | Type | Notes |
|---|---|---|
| ship | u32 | The ship's object id. |
| model | u32 | A `MODEL` id. |
| flare count | u8 | Installed outfits that draw engine flares (at most 255). |
| flares | (outfit u32, count u16)[flare count] | An `OUTFIT` id and how many are installed. |
| hardpoint count | u8 | The ship's hardpoints (at most 255). |
| hardpoints | hardpoint[hardpoint count] | x, y (f32, pixels at 1x from the sprite's center), turret (u8, 1 for a turret), outfit (u32, an `OUTFIT` id or 0 when empty), angle (f32, the idle angle in degrees relative to the ship; a turret's live aim isn't sent). |
| name | str | The ship's given name. |
| type | str | Its model's display name. |
| government | str | Its government's display name, or "No Government". |

### `SNAPSHOT` (0x21)

Sent on every tick whose number is a multiple of `interval` (from `AUTH`), after that tick's simulation step has finished. Tick numbers count from 0 at `READY` and never repeat.

| Field | Type | Notes |
|---|---|---|
| tick | u64 | The tick this snapshot describes. |
| flags | u8 | Bit 0: landed. Bit 1: the pilot has a flagship. Bit 2: the flagship is destroyed (Endless Sky keeps a destroyed flagship as the pilot's flagship, so bit 1 stays set). |
| alerts | u8 | What happened to the flagship in flight since the last snapshot. Bit 0: a ship hostile to the pilot has it as its target. Bit 1: a weapon or a hazard hit it (the ship's own shield costs for firing, thrusting, or cloaking don't count). Bit 2: another ship finished a cargo or outfit scan of it. Other bits are 0. Always 0 while landed. |
| planet | str | The planet landed on, or empty. |
| flagship | u32 | The flagship's object id, or 0. |
| target | u32 | The flagship's target ship's object id, or 0. |
| target stellar | u32 | The object id of the stellar object the flagship is headed for (set by `LAND`), or 0. |
| shields | f32 | Flagship shields, 0 to 1. |
| hull | f32 | Flagship hull, 0 to 1 (0 once destroyed). |
| energy | f32 | Flagship energy, 0 to 1. |
| heat | f32 | Flagship heat, 0 to 1 (can exceed 1 when overheated). |
| fuel | f32 | Flagship fuel, 0 to 1. |
| target shields | f32 | The target's shields, 0 to 1, while it's in this system and targetable; otherwise 0. |
| target hull | f32 | The target's hull, likewise. |
| count | u16 | Objects that follow. |
| objects | object[count] | See below. |

Each object:

| Field | Type | Notes |
|---|---|---|
| id | u32 | Stable for the object's life in this system. Never 0. |
| kind | u8 | 1 ship, 2 stellar object, 3 minable, 4 asteroid, 5 projectile, 6 flotsam, 7 effect. |
| sprite | u32 | A `SPRITE` id, or 0 if the object has no sprite. |
| x, y | f32 | Position, in world units. |
| vx, vy | f32 | Velocity, in world units per tick. |
| angle | f32 | Facing, in degrees (0 is up, clockwise). |
| frame | f32 | The sprite's animation frame now; a fraction blends two frames. Server mode animates from the sprite manifest's frame counts. |
| zoom | f32 | The drawn scale: 1 normally, smaller while landing or taking off. |

A ship (kind 1) then adds:

| Field | Type | Notes |
|---|---|---|
| swizzle | u16 | A `SWIZZLE` id, or 0. |
| engines | u8 | Bit 0: thrusting. Bit 1: reversing. Bit 2: steering left. Bit 3: steering right. Other bits are 0. |
| cloak | f32 | 0 visible to 1 fully cloaked. |

Which objects are sent, while in flight: every ship in the system (the flagship included, fully cloaked ships that aren't the pilot's left out), every stellar object, and the minables, asteroids, projectiles, effects, and flotsam within 4,000 units of the flagship. Effects are explosions, impacts, and other short-lived visuals. While landed, `count` is 0.

Decorative asteroids repeat every 4,096 units in both directions. Each is sent once, at the copy nearest the flagship; a client draws the other copies by adding multiples of 4,096.

A snapshot lists at most 65,535 objects; any more are left out. Strings longer than 65,535 bytes are cut.

Ids of ships, minables, and flotsam follow the object. Stellar object ids follow their index in the system's object list, which Endless Sky doesn't reorder during a visit. Projectile and effect ids come from counters in the fork's `Projectile` and `Visual` (marked hooks), since Endless Sky keeps both in vectors with no identity of their own. Ids are never reused within a process.

## Messages from the controller

### `AUTH` (0x02)

| Field | Type | Notes |
|---|---|---|
| version | u16 | Must equal server mode's version. |
| token | str | Must equal `ES_SERVER_TOKEN`, 16 to 256 bytes. |
| interval | u8 | Ticks between snapshots, 1 to 60. |

### `PING` (0x10)

| Field | Type | Notes |
|---|---|---|
| nonce | u32 | Returned in `PONG`. |

### `COMMAND` (0x30)

The keys the pilot is holding right now, and where they're aiming. Send the full bitmask every frame, releases included. A bitmask (and its aim point) with no update for 250 ms counts as all keys released, so a lost connection or a stalled controller can't leave a ship thrusting, firing, or steering.

With no fresh aim point, server mode turns off mouse steering and the turret override, whatever Endless Sky's mouse-control preferences say.

Server mode reads the latest bitmask once per tick, so hold a key for at least one tick (about 17 ms): a press and release that both arrive between two ticks is never seen.

| Field | Type | Notes |
|---|---|---|
| held | u64 | One bit per held key (below). Reserved bits are a protocol error. |
| flags | u8 | Bit 0: the aim point is set. Other bits are reserved and a protocol error. |
| aim x, aim y | f32 | The aim point in world units, where the mouse would be. Must be finite, within 1e9. |

Server mode hands the held keys to Endless Sky's engine in place of the keyboard, so the engine's own rules apply: a key press is a change from released to held; `LAND` and `BOARD` pressed again within a second cycle their target; a held `JUMP` waits and the jump starts on release; `SHIFT`+`BACK` is a stop; `SHIFT`+`JUMP` is a fleet jump; `SHIFT`+`TARGET` cycles through escorts. The aim point stands in for the mouse, for `MOUSE_TURNING_HOLD` and turret aiming.

| Bit | Key | | Bit | Key |
|---|---|---|---|---|
| 0 | `FORWARD` | | 15 | `NEAREST` |
| 1 | `LEFT` | | 16 | `NEAREST_ASTEROID` |
| 2 | `RIGHT` | | 17 | `DEPLOY` |
| 3 | `BACK` | | 18 | `CLOAK` |
| 4 | `AFTERBURNER` | | 19 | `AUTOSTEER` |
| 5 | `PRIMARY` | | 20 | `SHIFT` |
| 6 | `SECONDARY` | | 21 | `MOUSE_TURNING_HOLD` |
| 7 | `SELECT` | | 22 | `AIM_TURRET_HOLD` |
| 8 | `LAND` | | 23 | `FIGHT` |
| 9 | `BOARD` (refused) | | 24 | `GATHER` |
| 10 | `HAIL` (refused) | | 25 | `HOLD_POSITION` |
| 11 | `SCAN` (refused) | | 26 | `HOLD_FIRE` |
| 12 | `JUMP` | | 27 | `AMMO` (refused) |
| 13 | `FLEET_JUMP` | | 28 | `HARVEST` |
| 14 | `TARGET` | | 29 | `TAKE_OFF` |

Bits 30 to 63 are reserved. `BOARD`, `HAIL`, and `SCAN` keep their numbers but are refused like reserved bits, since they open screens (boarding, hailing, scan results) that the protocol gives the controller no way to close. `AMMO` is refused too: it's a main-screen key (a preference toggle) that the engine never reads. The wire numbering is the protocol's own and doesn't follow Endless Sky's internal command bits.

`TAKE_OFF` is server mode's own: a new press made while landed presses the planet screen's depart key, so the planet's own departure checks run. A press held while the planet screen isn't on top yet (it opens a tick after landing) waits for it. It's never sent to any other screen: a mission dialog reads that key as "decline". If a departure check opens a warning dialog, the pilot stays landed; dialogs come with a later issue. Elsewhere `TAKE_OFF` does nothing.

Other keys that open a screen in the windowed game (the map, the info screen) aren't in the list. Landing opens the planet screen, which `TAKE_OFF` leaves; missions' conversations and dialogs there come with a later issue.

## Debug printing

Debug builds (`CMAKE_BUILD_TYPE=Debug`) configured with the CMake option `-DES_SERVER_PROTOCOL_DEBUG=ON` accept `--server-debug-protocol` (with a multi-config generator, only the Debug configuration gets it), which logs every message in both directions as readable text. Tokens are printed as `<redacted>`. CMake refuses the option for any other build type. Release builds don't compile the printer at all: the flag and its code don't exist, and `tests/server/run_server_tests.sh` checks the binary for it.
