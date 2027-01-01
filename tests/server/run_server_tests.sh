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

# Test 6: the manifest matches the images exactly, and masks rebuilt from it
# collide exactly like masks traced from the images (including animated sprites).
CONFIG=$(new_config)
OUTPUT=$(run_raw --server-check-manifest "${MANIFEST}" --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -eq 0 ] && echo "${OUTPUT}" | grep -q "^0 difference(s)" \
	&& pass "manifest matches the images: $(echo "${OUTPUT}" | grep -o 'Probed.*' | tr '\n' ' ')" \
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
rm -rf "${CONFIG}"

# Test 8: landing parity. The same landing script passes with the manifest and
# with images loaded the single-player way.
for MODE in manifest images; do
	CONFIG=$(new_config)
	if [ "${MODE}" = manifest ]; then
		OUTPUT=$(run_server --server-script "${HERE}/landing.txt" --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
	else
		OUTPUT=$(run_raw --server-load-images --server-script "${HERE}/landing.txt" --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
	fi
	[ "${STATUS}" -eq 0 ] && echo "${OUTPUT}" | grep -q "script: 3 passed, 0 failed" \
		&& pass "landed on Earth with ${MODE}" \
		|| fail "landing with ${MODE} failed (${STATUS}): ${OUTPUT}"
	rm -rf "${CONFIG}"
done
rm -rf "${MANIFEST_DIR}"

exit ${FAILED}
