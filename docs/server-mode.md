# Server mode

Server mode runs one pilot's universe headless: no window, no OpenGL context, no sprites for drawing, and no audio. A front end drives it over a socket (see `server-protocol.md`, added with the protocol). Server mode is generic. It knows nothing about any particular front end, crew, or game built on it.

## Running it

```
endless-sky --server --config <config dir> [--resources <resources dir>] [--server-manifest <file>]
            [--server-ticks N] [--server-script <file>] [--server-tick-stats] [--tq-threads N]
endless-sky --server --config <config dir> --server-write-manifest <file>
endless-sky --server --config <config dir> --server-check-manifest <file>
```

- `--server` starts server mode instead of the windowed game.
- `--config` is the pilot's own config directory. Server mode loads the pilot named in its `recent.txt`, exactly as the game's "Enter Ship" does, and exits with an error if there is none. Each running server should get its own config directory.
- `--server-ticks N` stops after N ticks. Tests and measurements use it.
- `--server-script <file>` runs a scripted input file for tests (see below). Without `--server-ticks`, server mode stops once the script's last step has run, and exits 1 if any expectation failed.
- `--server-manifest <file>` is the sprite manifest to load (default: `sprite-manifest.txt` in the resources directory). See below.
- `--server-write-manifest <file>` and `--server-check-manifest <file>` write or check the sprite manifest from the images, then exit.
- `--server-load-images` loads images the single-player way instead of the manifest. Parity tests use it.
- `--server-port <port>` listens on `127.0.0.1:<port>` for one controller, authenticated by the `ES_SERVER_TOKEN` environment variable. See `server-protocol.md`. The simulation doesn't tick until the controller authenticates, and stops when it disconnects. Exit status 2 means a protocol error.
- `--server-connect-timeout <seconds>` is how long to wait for the controller (default 30).
- `--server-tick-stats` logs, when the run ends, each tick's work time after the first 300 ticks (wall and whole-process CPU, as mean, nearest-rank 99th percentile, and max in ms), the process's CPU over the whole run, and its resident and peak memory. The first 300 ticks are left out so loading doesn't skew the figures. CPU and memory figures are Linux-only.
- `--server-debug-protocol` prints every protocol message, in development builds only (`server-protocol.md`).
- `--tq-threads N` caps Endless Sky's worker pool, as in the normal game.

Server mode steps the simulation at a fixed 60 ticks per second, Endless Sky's normal frame rate, so ship physics match single-player. A tick that overruns is never dropped: the next tick starts at once and the schedule restarts from there, so the simulation runs late instead of skipping time. Overruns are logged at most once a second with the worst lateness. `SIGTERM` and `SIGINT` stop the loop cleanly, and the pilot is saved if landed, following Endless Sky's rule that the game saves only while landed.

Server mode loads game data with `GameData::BeginLoad`'s `onlyLoadData` and `preventUpload` set. It never calls `GameWindow::Init`, so SDL's video subsystem is never started. Help dialogs never open in server mode, since they're UI tutorials that would stop the simulation.

## Sprite manifest

A data-only load leaves every sprite at zero size, but planet radii, landing, animation, optical tracking, and collisions all read sprite size, frames, area, and collision masks. The sprite manifest carries that data, so server mode never loads an image:

- `--server-write-manifest` reads every sprite's 1x frames from the image files with the game's own decoding (`ImageBuffer::Read`). It records width, height, and frame count. For masked sprites (`ship/` and `asteroid/`), it also records the area (non-transparent pixels, averaged over frames) and the collision-mask outlines of every frame, traced by the game's own `Mask::Create`.
- The manifest is stamped with the server build ID: the git commit (plus `-dirty-<hash of the diff>` for uncommitted changes), or `ES_SERVER_BUILD_ID` when set. A build with neither is `unknown`, and server mode refuses to write or load a manifest for it. Server mode refuses to start with "sprite manifest doesn't match this build" if the IDs differ, or if the manifest is missing.
- The manifest also lists its data sources (`resources`, then each plugin folder). A server whose config loads other plugins refuses it.
- Every value is range-checked on load, each masked sprite must have one mask per frame, and the last line counts the sprites, so a cut-off or corrupt manifest is refused. An image that fails to decode fails the write.
- `--server-check-manifest` re-reads the images and fails on any difference. It then runs the game's own image load (with deferred ship and asteroid sprites forced) and checks every sprite's size and every collision mask against it. It also rebuilds every mask from the manifest and checks that it collides like the traced mask, on rays through and around it (this includes animated sprites).
- `utils/server/server.Dockerfile` needs `--build-arg BUILD_ID=<git commit>`, since the build context has no `.git`. It builds the game, runs the tests, writes and checks the manifest, and packs it into a runtime image with the binary and `data/` but no images, sounds, or shaders. A mismatch fails the image build.

One known difference from single-player is deliberate. Upstream computes a deferred sprite's area (used by optical tracking) from a buffer whose pixels were never read. Large buffers usually come from fresh zeroed memory, so the area is 0 and the windowed game's later upload counts the real value; small buffers can reuse memory and keep a wrong value. The manifest records the intended value, the counted pixels, and the check leaves area out of the single-player comparison.

The build ID covers tracked changes and the names of untracked files, not the content of plugin folders outside the repository. The manifest records plugin folder names only, so rebuild it whenever a plugin's images change.

## Building

Linux builds use Ubuntu's system libraries, so no vcpkg step is needed:

```
docker build -t es-build -f utils/server/build.Dockerfile utils/server
docker run --rm -v "$PWD:/src" -v es-build-dir:/build es-build \
  bash -c "cmake -S /src -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release -DES_USE_VCPKG=OFF && ninja -C /build"
```

## Tests

- Unit tests live in `tests/unit/src/server/` and run with Endless Sky's unit suite.
- `bash tests/server/run_server_tests.sh <executable> <resources>` runs server-mode smoke tests against the fixed test pilot in `tests/server/config/`, with no display available. Every run is bounded by a timeout.

Scripts are Endless Sky data files. Each step runs at a tick:

```
script
	at 60 key d                                # a key press through the active panels
	at 130 command "Forward thrust" 60         # hold an engine command for 60 ticks
	at 200 expect moving                       # landed, flying, moving, faster-than <speed>, stopped, planet <name>, system <name>
	at 210 report                              # logs the flagship position, velocity, and facing
	at 220 expect cargo Food 1                 # tons of a commodity in the fleet's cargo
	at 220 expect mission "<true name>"        # an active mission
	at 220 expect condition "<name>" 1         # a condition's value
	at 220 expect panels 3                     # how many panels are open (2 is landed with no shop open)
	at 230 save                                # ask Endless Sky to save the pilot; fails unless landed
	at 240 land-on Earth                       # make a planet here the flagship's landing target
	at 250 target 1                            # the flagship's weapon target: a player ship index, or none
	at 250 scan-target 2                       # a scan target apart from the weapon target, or none
	at 260 expect scan-target 2                # also: target <index|none>, cargo-scan-above <x>, cargo-scan-below <x>
	at 270 spawn Pirate "Large Northern Pirates" 2   # load tests: place fleets through Endless Sky's NPC code
	at 280 expect spawned-alive-at-least 5     # spawned ships not yet destroyed
	at 300 destroy-flagship                    # protocol tests: lose the flagship in flight
```

Keys are single characters or `return`, `escape`, `space`, `tab`, `up`, and `down`. They go through the open panels the way a keyboard's do, so a script drives Endless Sky's own planet, trading, spaceport, and conversation panels. Some panels set up state for their keys while drawing: the outfitter's and shipyard's catalog moves, and the trading panel's outfit selling and storing. Those keys do nothing headless. Server mode sends no mouse input.

`tests/server/career.txt` runs a career loop headless with `Career Pilot`. It buys a ton of Food, takes off, and lands on Earth, which is when Endless Sky creates the missions it offers (except on the first landing after a load). In the spaceport it accepts James's last intro mission through its conversation. Then it takes off, lands on Earth again, buys a second ton, and saves. `tests/server/career-reload.txt` loads that save in a second server and checks the Food, the active mission, and the mission's conditions. Endless Sky also saves on its own when landing and taking off, and server mode saves on exit while landed; the second ton, bought after the last landing, shows the last save was written.

`tests/server/flight.txt` takes off from Earth, thrusts, and stops. `tests/server/landing.txt` takes off and lands again. The smoke tests run it twice, with the manifest and with images loaded the single-player way, and both must land on Earth. Take-off placement is random, so both runs pass Endless Sky's `--rngseed 7` and `--tq-threads 1` (the engine's worker threads have their own unseeded generators), and the flagship's reported position, velocity, and facing every 20 ticks must match exactly between the two.

## Rules for changes to Endless Sky's own files

Server-mode code lives in its own new files under `source/server/`. A change to an existing Endless Sky file is a small hook, and every hook carries a comment starting `server-mode hook:` so a merge conflict shows what belongs to server mode. To list every hook:

```
git grep -n "server-mode hook:"
```

## Taking upstream updates

This fork stays linked to `endless-sky/endless-sky`, and changes flow one way, from upstream into the fork. Each Endless Sky release is merged in, and the fork also catches up before each development phase starts. Every upstream merge runs the server-mode tests before it lands.

```
git fetch upstream
git switch -c merge-upstream-<version> master
git merge upstream/master
# build, run the unit suite and tests/server/run_server_tests.sh, then open a PR
```
