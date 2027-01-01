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

# Test 1: 600 ticks at 60 ticks per second take about ten seconds and exit 0.
CONFIG=$(new_config)
if OUTPUT=$("${EXECUTABLE}" --server --server-ticks 600 --resources "${RESOURCES}" --config "${CONFIG}" 2>&1); then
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

# Test 2: with no saved pilot, server mode exits with an error instead of hanging.
CONFIG=$(new_config)
rm "${CONFIG}/recent.txt"
if "${EXECUTABLE}" --server --server-ticks 60 --resources "${RESOURCES}" --config "${CONFIG}" > /dev/null 2>&1; then
	fail "server mode started with no saved pilot"
else
	pass "server mode refuses to start with no saved pilot"
fi
rm -rf "${CONFIG}"

exit ${FAILED}
