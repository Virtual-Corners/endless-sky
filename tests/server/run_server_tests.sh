#!/bin/bash
# Server-mode smoke tests. Runs the server mode of the given executable against
# a copy of the fixed test config and checks that it loads, ticks at the fixed
# rate without a window or OpenGL context, and exits cleanly.
#
# Usage: run_server_tests.sh <endless-sky executable> <resources directory>
set -euo pipefail

EXECUTABLE=$(realpath "$1")
RESOURCES=$(realpath "$2")
HERE=$(cd "$(dirname "$0")" && pwd)
FAILED=0

fail() { echo "FAIL: $*"; FAILED=1; }
pass() { echo "PASS: $*"; }

# Each test gets a fresh copy of the config, since the game writes into it.
new_config() {
  local dir
  dir=$(mktemp -d)
  cp -r "${HERE}/config/." "${dir}/"
  echo "${dir}/saves/Server Pilot.txt" > "${dir}/recent.txt"
  echo "${dir}"
}

# No display is available to server mode: any attempt to open a window or an
# OpenGL context would fail or use a real video driver.
unset DISPLAY WAYLAND_DISPLAY
export SDL_VIDEODRIVER=none-available

# Every run is bounded so a hang fails instead of stalling CI.
run_raw() {
  timeout --kill-after=5s 300s "${EXECUTABLE}" --server --resources "${RESOURCES}" "$@"
}

# The sprite manifest for this build, written once from the images.
MANIFEST_DIR=$(mktemp -d)
MANIFEST="${MANIFEST_DIR}/sprite-manifest.txt"
CONFIG=$(new_config)
OUTPUT=$(run_raw --server-write-manifest "${MANIFEST}" --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
rm -rf "${CONFIG}"
if [ "${STATUS}" -ne 0 ] || [ ! -s "${MANIFEST}" ]; then
  echo "FAIL: could not write the sprite manifest (${STATUS}): ${OUTPUT}"
  exit 1
fi
pass "wrote the sprite manifest ($(grep -c '^sprite' "${MANIFEST}") sprites, $(grep -c '^mask' "${MANIFEST}") mask frames, $(du -h "${MANIFEST}" | cut -f1))"

run_server() {
  run_raw --server-manifest "${MANIFEST}" "$@"
}

# Test 1: 600 ticks at 60 ticks per second take about ten seconds and exit 0.
CONFIG=$(new_config)
if OUTPUT=$(run_server --server-ticks 600 --config "${CONFIG}" 2>&1); then
  echo "${OUTPUT}" | grep -q "server: stopped after 600 ticks" \
    && pass "server mode ran 600 ticks and stopped" \
    || fail "server mode did not report 600 ticks: ${OUTPUT}"
  # The ticks themselves (after loading) must take 10 seconds at 60 per second.
  SIM_SECONDS=$(echo "${OUTPUT}" | sed -n 's/.*stopped after 600 ticks in \([0-9.]*\) s.*/\1/p')
  [ -n "${SIM_SECONDS}" ] && (( $(echo "${SIM_SECONDS} >= 9.9 && ${SIM_SECONDS} <= 10.5" | bc) )) \
    && pass "600 ticks took ${SIM_SECONDS}s (fixed 60 ticks/second)" \
    || fail "600 ticks took ${SIM_SECONDS}s; expected about 10s"
  echo "${OUTPUT}" | grep -qi "window\|opengl" \
    && fail "server mode mentioned a window or OpenGL: ${OUTPUT}" \
    || pass "no window or OpenGL messages"
else
  fail "server mode exited with an error: ${OUTPUT}"
fi
rm -rf "${CONFIG}"

# Test 2: with no saved pilot, server mode exits 1 with a clear error instead of hanging.
CONFIG=$(new_config)
rm "${CONFIG}/recent.txt"
OUTPUT=$(run_server --server-ticks 60 --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -eq 1 ] && echo "${OUTPUT}" | grep -q "no saved pilot found" \
  && pass "server mode refuses to start with no saved pilot" \
  || fail "expected exit 1 and a no-pilot error, got ${STATUS}: ${OUTPUT}"
rm -rf "${CONFIG}"

# Test 3: a malformed tick count is refused with exit 1, not a crash.
CONFIG=$(new_config)
OUTPUT=$(run_server --server-ticks -5 --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -eq 1 ] && echo "${OUTPUT}" | grep -q "needs a positive whole number" \
  && pass "a malformed --server-ticks is refused" \
  || fail "expected exit 1 for --server-ticks -5, got ${STATUS}: ${OUTPUT}"
rm -rf "${CONFIG}"

# Test 4: the simulation runs in flight: take off, thrust, and stop.
CONFIG=$(new_config)
OUTPUT=$(run_server --server-script "${HERE}/flight.txt" --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -eq 0 ] && echo "${OUTPUT}" | grep -q "script: 7 passed, 0 failed" \
  && pass "took off, flew, and stopped under server mode" \
  || fail "flight script failed (${STATUS}): ${OUTPUT}"
echo "${OUTPUT}" | grep -q "no collision masks\|collision mask not found" \
  && fail "sprites were missing collision masks in flight" \
  || pass "every sprite in flight had its collision masks"
rm -rf "${CONFIG}"

# Test 5: a script stopped before its last step fails instead of passing.
CONFIG=$(new_config)
OUTPUT=$(run_server --server-script "${HERE}/flight.txt" --server-ticks 100 --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -eq 1 ] && echo "${OUTPUT}" | grep -q "stopped before the script finished" \
  && pass "a truncated script fails" \
  || fail "a truncated script didn't fail (${STATUS}): ${OUTPUT}"
rm -rf "${CONFIG}"

# Test 6: the manifest matches the images exactly; sizes and masks match the
# game's own image load; and masks rebuilt from it collide exactly like masks
# traced from the images (including animated sprites).
CONFIG=$(new_config)
OUTPUT=$(run_raw --server-check-manifest "${MANIFEST}" --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -eq 0 ] && echo "${OUTPUT}" | grep -q "^0 difference(s)" \
  && pass "manifest matches the images: $(echo "${OUTPUT}" | grep -oE '(Matched|Probed).*' | tr '\n' ' ')" \
  || fail "manifest check failed (${STATUS}): ${OUTPUT}"
rm -rf "${CONFIG}"

# Test 7: a manifest from another build, or no manifest, is refused with a clear error.
sed '2s/.*/build\tsome-other-build/' "${MANIFEST}" > "${MANIFEST_DIR}/other.txt"
CONFIG=$(new_config)
OUTPUT=$(run_raw --server-manifest "${MANIFEST_DIR}/other.txt" --server-ticks 60 --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -eq 1 ] && echo "${OUTPUT}" | grep -q "sprite manifest doesn't match this build" \
  && pass "a manifest from another build is refused" \
  || fail "expected a build mismatch refusal, got ${STATUS}: ${OUTPUT}"
OUTPUT=$(run_raw --server-manifest "${MANIFEST_DIR}/missing.txt" --server-ticks 60 --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -eq 1 ] && pass "a missing manifest is refused" || fail "a missing manifest was accepted: ${OUTPUT}"
# A cut-off manifest, a corrupt one, and one for other data sources are refused.
head -n 1000 "${MANIFEST}" > "${MANIFEST_DIR}/cut.txt"
sed '0,/^sprite\t/s/^\(sprite\t[^\t]*\t\)[0-9]*/\1-5/' "${MANIFEST}" > "${MANIFEST_DIR}/corrupt.txt"
sed 's/^source\tresources$/source\tresources\nsource\tsome-plugin/' "${MANIFEST}" > "${MANIFEST_DIR}/plugin.txt"
awk 'BEGIN{skip=0} /^sprite\tship\//{if(!done){skip=1; done=1; print; next}} /^sprite\t/{skip=0} skip&&(/^mask$/||/^outline\t/){next} {print}' "${MANIFEST}" > "${MANIFEST_DIR}/stripped.txt"
for BAD in cut:incomplete corrupt:"out of range" plugin:"other data sources" stripped:"masks don't match"; do
  OUTPUT=$(run_raw --server-manifest "${MANIFEST_DIR}/${BAD%%:*}.txt" --server-ticks 60 --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
  [ "${STATUS}" -eq 1 ] && echo "${OUTPUT}" | grep -q "${BAD#*:}" \
    && pass "a ${BAD%%:*} manifest is refused" \
    || fail "expected a ${BAD%%:*} manifest to be refused, got ${STATUS}: ${OUTPUT}"
done
rm -rf "${CONFIG}"

# Test 8: landing parity. The same landing script passes with the manifest and
# with images loaded the single-player way, along the same flight path. Take-off
# placement is random, so both runs use the same fixed seed (--rngseed). The
# engine's worker threads have their own unseeded generators, so both runs use
# one worker thread.
for MODE in manifest images; do
  CONFIG=$(new_config)
  if [ "${MODE}" = manifest ]; then
    OUTPUT=$(run_server --rngseed 7 --tq-threads 1 --server-script "${HERE}/landing.txt" --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
  else
    OUTPUT=$(run_raw --rngseed 7 --tq-threads 1 --server-load-images --server-script "${HERE}/landing.txt" --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
  fi
  [ "${STATUS}" -eq 0 ] && echo "${OUTPUT}" | grep -q "script: 3 passed, 0 failed" \
    && pass "landed on Earth with ${MODE}" \
    || fail "landing with ${MODE} failed (${STATUS}): ${OUTPUT}"
  echo "${OUTPUT}" | grep -o "script: tick .* report .*" > "${MANIFEST_DIR}/path-${MODE}.txt"
  rm -rf "${CONFIG}"
done
[ -s "${MANIFEST_DIR}/path-manifest.txt" ] && diff "${MANIFEST_DIR}/path-manifest.txt" "${MANIFEST_DIR}/path-images.txt" > /dev/null \
  && pass "both modes flew the same path: $(tail -n 1 "${MANIFEST_DIR}/path-manifest.txt")" \
  || fail "the flight paths differ: $(diff "${MANIFEST_DIR}/path-manifest.txt" "${MANIFEST_DIR}/path-images.txt" | head -n 6)"
# Test 9: the socket protocol (docs/server-protocol.md), driven by a test
# controller: handshake, state stream, refusals, and exit statuses.
while IFS= read -r LINE; do
  case "${LINE}" in
    PASS:*) echo "${LINE}" ;;
    FAIL:*) echo "${LINE}"; FAILED=1 ;;
    *) echo "  ${LINE}" ;;
  esac
done < <(timeout --kill-after=5s 600s python3 "${HERE}/protocol_client.py" "${EXECUTABLE}" "${RESOURCES}" \
  "${MANIFEST}" "${HERE}/config" "${HERE}/flight.txt" 2>&1 || echo "FAIL: the protocol tests exited with an error")

# Test 10: a release build contains no protocol debug printer. Builds configured
# with -DES_SERVER_PROTOCOL_DEBUG=ON are development builds and skip this check.
if [ -z "${ES_SERVER_PROTOCOL_DEBUG_BUILD:-}" ]; then
  grep -a -q -e "--server-debug-protocol" -e "<redacted>" "${EXECUTABLE}" \
    && fail "the release binary contains the protocol debug printer" \
    || pass "the release binary contains no protocol debug printer"
fi

# Test 11: career actions through Endless Sky's own panels, headless
# (docs/server-mode.md): buy, accept a mission in its conversation, take off,
# land, and save; then a second server loads that save and checks it.
CONFIG=$(new_config)
echo "${CONFIG}/saves/Career Pilot.txt" > "${CONFIG}/recent.txt"
OUTPUT=$(run_server --rngseed 7 --tq-threads 1 --server-script "${HERE}/career.txt" --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -eq 0 ] && echo "${OUTPUT}" | grep -q "script: 17 passed, 0 failed" \
  && pass "bought Food, accepted a mission in its conversation, flew, landed on Earth, bought more, and saved" \
  || fail "the career script failed (${STATUS}): $(echo "${OUTPUT}" | grep -E "FAIL|rror" | head -n 6)"
OUTPUT=$(run_server --server-script "${HERE}/career-reload.txt" --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -eq 0 ] && echo "${OUTPUT}" | grep -q "script: 6 passed, 0 failed" \
  && pass "the reloaded save holds the Food bought after the last landing and the accepted mission" \
  || fail "the reloaded save is missing career changes (${STATUS}): $(echo "${OUTPUT}" | grep -E "FAIL|rror" | head -n 6)"
rm -rf "${CONFIG}"

# Test 12: a scan target apart from the weapon target (the spst hooks in Ship,
# Engine, and PlayerInfo).
CONFIG=$(new_config)
echo "${CONFIG}/saves/Scan Pilot.txt" > "${CONFIG}/recent.txt"
OUTPUT=$(run_server --rngseed 7 --tq-threads 1 --server-script "${HERE}/scan-target.txt" --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -eq 0 ] && echo "${OUTPUT}" | grep -q "script: 21 passed, 0 failed" \
  && pass "a separate scan target keeps its progress when the weapon target changes" \
  || fail "the scan-target script failed (${STATUS}): $(echo "${OUTPUT}" | grep -E "FAIL|rror" | head -n 6)"
rm -rf "${CONFIG}"

# Test 13: the load-test tools. spawn places fleets, and --server-tick-stats
# reports per-tick times and memory.
CONFIG=$(new_config)
OUTPUT=$(run_server --rngseed 7 --tq-threads 1 --server-script "${HERE}/spawn.txt" --server-ticks 360 --server-tick-stats \
  --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -eq 0 ] && echo "${OUTPUT}" | grep -q "script: 2 passed, 0 failed" \
  && echo "${OUTPUT}" | grep -q "tick stats: 60 ticks after the first 300; wall ms mean" \
  && echo "${OUTPUT}" | grep -q "memory: resident [0-9]* kB" \
  && pass "spawned fleets fly, and tick stats and memory are reported" \
  || fail "the spawn script or tick stats failed (${STATUS}): $(echo "${OUTPUT}" | grep -E "FAIL|rror|tick stats|memory" | head -n 6)"
rm -rf "${CONFIG}"

# Test 14: with no saved pilot, --server-new-pilot starts one from the
# "default" start and saves it; the next run loads that save instead.
CONFIG=$(mktemp -d)
OUTPUT=$(run_server --server-ticks 60 --server-new-pilot ST1a2b3c4d e5f60718 --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
SAVE="${CONFIG}/saves/ST1a2b3c4d e5f60718.txt"
[ "${STATUS}" -eq 0 ] && echo "${OUTPUT}" | grep -q "started a new pilot from the default start" \
  && [ -s "${SAVE}" ] && grep -q "^ship " "${SAVE}" && grep -q "ST1a2b3c4d e5f60718.txt" "${CONFIG}/recent.txt" \
  && pass "--server-new-pilot starts and saves a pilot from the default start" \
  || fail "the new pilot wasn't started and saved (${STATUS}): $(echo "${OUTPUT}" | tail -n 5)"
OUTPUT=$(run_server --server-ticks 60 --server-new-pilot ST1a2b3c4d e5f60718 --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -eq 0 ] && ! echo "${OUTPUT}" | grep -q "started a new pilot" \
  && pass "a saved pilot is loaded, not replaced, on the next run" \
  || fail "the second run didn't load the save (${STATUS}): $(echo "${OUTPUT}" | tail -n 5)"
ls "${CONFIG}/saves" | grep -q "\.new$" \
  && fail "a temporary save file was left behind: $(ls "${CONFIG}/saves")" \
  || pass "saves are swapped in, with no temporary file left"
rm -rf "${CONFIG}"

# Test 15: a crash after Endless Sky moved the save to its backup, and before
# the new save was in place, leaves only the backup: it's restored and loaded.
CONFIG=$(new_config)
mv "${CONFIG}/saves/Server Pilot.txt" "${CONFIG}/saves/Server Pilot~~previous-1.txt"
OUTPUT=$(run_server --server-ticks 60 --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -eq 0 ] && echo "${OUTPUT}" | grep -q "restored its newest backup" \
  && [ -s "${CONFIG}/saves/Server Pilot.txt" ] \
  && pass "a missing save is restored from its newest backup" \
  || fail "the backup wasn't restored (${STATUS}): $(echo "${OUTPUT}" | tail -n 5)"
rm -rf "${CONFIG}"

# Test 16: a pilot name that isn't plain letters and digits is refused.
CONFIG=$(mktemp -d)
OUTPUT=$(run_server --server-ticks 60 --server-new-pilot "../x" y --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -ne 0 ] && echo "${OUTPUT}" | grep -q "names are 1 to 32 letters and digits" \
  && [ ! -e "${CONFIG}/saves" -o -z "$(ls "${CONFIG}/saves" 2>/dev/null)" ] \
  && pass "an unsafe new pilot name is refused" \
  || fail "expected a refused name, got ${STATUS}: ${OUTPUT}"
rm -rf "${CONFIG}"

# Test 17: failed saves (a full disk) shift the backups along without writing
# a new previous-1, so the newest backup left is previous-2: it's restored.
CONFIG=$(new_config)
mv "${CONFIG}/saves/Server Pilot.txt" "${CONFIG}/saves/Server Pilot~~previous-2.txt"
OUTPUT=$(run_server --server-ticks 60 --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -eq 0 ] && echo "${OUTPUT}" | grep -q "restored its newest backup, Server Pilot~~previous-2.txt" \
  && pass "the newest backup left is restored, whatever its number" \
  || fail "previous-2 wasn't restored (${STATUS}): $(echo "${OUTPUT}" | tail -n 5)"
rm -rf "${CONFIG}"

# Test 18: a career restored to another path keeps its saves but recent.txt
# names the old path. The save is found in this config and recent.txt fixed.
CONFIG=$(new_config)
echo "/nowhere/old-volume/saves/Server Pilot.txt" > "${CONFIG}/recent.txt"
OUTPUT=$(run_server --server-ticks 60 --server-new-pilot Fresh Pilot --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -eq 0 ] && echo "${OUTPUT}" | grep -q "recent.txt now names this config's save" \
  && ! echo "${OUTPUT}" | grep -q "started a new pilot" \
  && grep -qx "${CONFIG}/saves/Server Pilot.txt" "${CONFIG}/recent.txt" \
  && [ ! -e "${CONFIG}/saves/Fresh Pilot.txt" ] \
  && pass "a moved career loads its own save, not a new pilot" \
  || fail "the moved career didn't load (${STATUS}): $(echo "${OUTPUT}" | tail -n 5)"
rm -rf "${CONFIG}"

# Test 19: saves that can't be loaded are never buried under a new pilot.
CONFIG=$(new_config)
mv "${CONFIG}/saves/Server Pilot.txt" "${CONFIG}/saves/Server Pilot~~previous-spaceport.txt"
OUTPUT=$(run_server --server-ticks 60 --server-new-pilot Server Pilot --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -ne 0 ] && echo "${OUTPUT}" | grep -q "not starting a new pilot over it" \
  && [ ! -e "${CONFIG}/saves/Server Pilot.txt" ] \
  && pass "a career that fails to load isn't replaced by a new pilot" \
  || fail "expected a refusal, got ${STATUS}: $(echo "${OUTPUT}" | tail -n 5)"
rm -rf "${CONFIG}"

# Test 20: a config restored without its saves folder still had a pilot
# (recent.txt), so no new pilot replaces it.
CONFIG=$(new_config)
rm -rf "${CONFIG}/saves"
OUTPUT=$(run_server --server-ticks 60 --server-new-pilot Server Pilot --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -ne 0 ] && echo "${OUTPUT}" | grep -q "not starting a new pilot over it" \
  && [ ! -e "${CONFIG}/saves/Server Pilot.txt" ] \
  && pass "a config that had a pilot never gets a new one" \
  || fail "expected a refusal, got ${STATUS}: $(echo "${OUTPUT}" | tail -n 5)"
rm -rf "${CONFIG}"

rm -rf "${MANIFEST_DIR}"

exit ${FAILED}
