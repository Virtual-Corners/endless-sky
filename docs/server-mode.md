# Server mode

Server mode runs one pilot's universe headless: no window, no OpenGL context, no sprites for drawing, and no audio. A front end drives it over a socket (see `server-protocol.md`, added with the protocol). Server mode is generic. It knows nothing about any particular front end, crew, or game built on it.

## Running it

```
endless-sky --server --config <config dir> [--resources <resources dir>] [--server-ticks N] [--server-script <file>] [--tq-threads N]
```

- `--server` starts server mode instead of the windowed game.
- `--config` is the pilot's own config directory. Server mode loads the pilot named in its `recent.txt`, exactly as the game's "Enter Ship" does, and exits with an error if there is none. Each running server should get its own config directory.
- `--server-ticks N` stops after N ticks. Tests and measurements use it.
- `--server-script <file>` runs a scripted input file for tests (see below). Without `--server-ticks`, server mode stops once the script's last step has run, and exits 1 if any expectation failed.
- `--tq-threads N` caps Endless Sky's worker pool, as in the normal game.

Server mode steps the simulation at a fixed 60 ticks per second, Endless Sky's normal frame rate, so ship physics match single-player. A tick that overruns is never dropped: the next tick starts at once and the schedule restarts from there, so the simulation runs late instead of skipping time. Overruns are logged at most once a second with the worst lateness. `SIGTERM` and `SIGINT` stop the loop cleanly, and the pilot is saved if landed, following Endless Sky's rule that the game saves only while landed.

Server mode loads game data with `GameData::BeginLoad`'s `onlyLoadData` and `preventUpload` set. It never calls `GameWindow::Init`, so SDL's video subsystem is never started.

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
```

`tests/server/flight.txt` takes off from Earth, thrusts, and stops.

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
