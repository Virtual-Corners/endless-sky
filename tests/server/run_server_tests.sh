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
run_server() {
	timeout --kill-after=5s 120s "${EXECUTABLE}" --server --resources "${RESOURCES}" "$@"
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
rm -rf "${CONFIG}"

# Test 5: a script stopped before its last step fails instead of passing.
CONFIG=$(new_config)
OUTPUT=$(run_server --server-script "${HERE}/flight.txt" --server-ticks 100 --config "${CONFIG}" 2>&1) && STATUS=0 || STATUS=$?
[ "${STATUS}" -eq 1 ] && echo "${OUTPUT}" | grep -q "stopped before the script finished" \
	&& pass "a truncated script fails" \
	|| fail "a truncated script didn't fail (${STATUS}): ${OUTPUT}"
rm -rf "${CONFIG}"

exit ${FAILED}
