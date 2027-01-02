#!/usr/bin/env python3
# protocol_client.py
# Copyright (c) 2027 by Virtual Corners
#
# Endless Sky is free software: you can redistribute it and/or modify it under the
# terms of the GNU General Public License as published by the Free Software
# Foundation, either version 3 of the License, or (at your option) any later version.
#
# Endless Sky is distributed in the hope that it will be useful, but WITHOUT ANY
# WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A
# PARTICULAR PURPOSE. See the GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License along with
# this program. If not, see <https://www.gnu.org/licenses/>.

"""A test controller for server mode's socket protocol (docs/server-protocol.md).

Usage: protocol_client.py <executable> <resources> <manifest> <config template> <flight script>

Each scenario starts server mode, talks to it, and checks the exit status. Prints
PASS/FAIL lines and exits 1 if any scenario failed.
"""

import math
import os
import secrets
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

EXECUTABLE, RESOURCES, MANIFEST, CONFIG_TEMPLATE, FLIGHT = sys.argv[1:6]
VERSION = 7
MAGIC = 0x56535345
HELLO, AUTH, READY, PING, PONG, SPRITE, SNAPSHOT, SYSTEM, ERROR = 1, 2, 3, 0x10, 0x11, 0x20, 0x21, 0x22, 0x7F
COMMAND = 0x30
MODEL, OUTFIT, SWIZZLE, SHIP_LOOK = 0x23, 0x24, 0x25, 0x26
GALAXY, ROUTE, DEPARTURE, PLOT, DEPART = 0x27, 0x28, 0x29, 0x31, 0x32
PLANET, TRADED, TRADE = 0x2A, 0x2B, 0x33
TRADING, SPACEPORT = 1, 8
NO_SYSTEM = 0xFFFF
READY_TO_GO, WARN, BLOCKED, LAUNCHED, CHANGED = range(5)
SHIP, EFFECT = 1, 7
# COMMAND wire bits (docs/server-protocol.md).
KEYS = ["FORWARD", "LEFT", "RIGHT", "BACK", "AFTERBURNER", "PRIMARY", "SECONDARY", "SELECT", "LAND", "BOARD", "HAIL",
	"SCAN", "JUMP", "FLEET_JUMP", "TARGET", "NEAREST", "NEAREST_ASTEROID", "DEPLOY", "CLOAK", "AUTOSTEER", "SHIFT",
	"MOUSE_TURNING_HOLD", "AIM_TURRET_HOLD", "FIGHT", "GATHER", "HOLD_POSITION", "HOLD_FIRE", "AMMO", "HARVEST",
	"TAKE_OFF", "STOP"]
BIT = {name: 1 << i for i, name in enumerate(KEYS)}
FAILED = 0


def result(ok, text):
	global FAILED
	print(("PASS: " if ok else "FAIL: ") + text, flush=True)
	if not ok:
		FAILED += 1


def free_port():
	with socket.socket() as s:
		s.bind(("127.0.0.1", 0))
		return s.getsockname()[1]


# Test-only game data (tests/server/plugins), for scenarios that need
# content Endless Sky lacks. The sprite manifest records the data sources it
# was written from, so those scenarios use one written with the plugins.
PLUGINS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "plugins")
_plugin_manifest = []


def with_plugins(config):
	shutil.copytree(PLUGINS, os.path.join(config, "plugins"), dirs_exist_ok=True)


def plugin_manifest():
	if not _plugin_manifest:
		config = tempfile.mkdtemp()
		shutil.copytree(CONFIG_TEMPLATE, config, dirs_exist_ok=True)
		with_plugins(config)
		path = os.path.join(config, "plugin-manifest.txt")
		subprocess.run([EXECUTABLE, "--server", "--resources", RESOURCES, "--config", config,
			"--server-write-manifest", path], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=300)
		_plugin_manifest.append(path)
	return _plugin_manifest[0]


class Server:
	def __init__(self, token, extra=(), env_token=True, save="Server Pilot.txt", plugins=False):
		self.port = free_port()
		self.config = tempfile.mkdtemp()
		shutil.copytree(CONFIG_TEMPLATE, self.config, dirs_exist_ok=True)
		if plugins:
			with_plugins(self.config)
		with open(os.path.join(self.config, "recent.txt"), "w") as f:
			f.write(os.path.join(self.config, "saves", save) + "\n")
		env = dict(os.environ)
		env.pop("DISPLAY", None)
		env["SDL_VIDEODRIVER"] = "none-available"
		if env_token:
			env["ES_SERVER_TOKEN"] = token
		else:
			env.pop("ES_SERVER_TOKEN", None)
		self.log = tempfile.TemporaryFile()
		self.process = subprocess.Popen(
			[EXECUTABLE, "--server", "--resources", RESOURCES, "--config", self.config,
			"--server-manifest", plugin_manifest() if plugins else MANIFEST, "--server-port", str(self.port), *extra],
			stdout=self.log, stderr=subprocess.STDOUT, env=env)

	def connect(self, timeout=60):
		deadline = time.time() + timeout
		while time.time() < deadline:
			if self.process.poll() is not None:
				return None
			try:
				return socket.create_connection(("127.0.0.1", self.port), timeout=30)
			except OSError:
				time.sleep(0.1)
		return None

	def wait(self, timeout=30):
		try:
			return self.process.wait(timeout=timeout)
		except subprocess.TimeoutExpired:
			self.process.kill()
			return "timeout"

	def output(self):
		self.log.seek(0)
		return self.log.read().decode(errors="replace")

	def close(self):
		if self.process.poll() is None:
			self.process.kill()
			self.process.wait()
		shutil.rmtree(self.config, ignore_errors=True)


def frame(kind, body=b""):
	return struct.pack("<IB", len(body) + 1, kind) + body


def string(text):
	data = text.encode()
	return struct.pack("<H", len(data)) + data


def read_exact(sock, count):
	data = b""
	while len(data) < count:
		chunk = sock.recv(count - len(data))
		if not chunk:
			raise EOFError
		data += chunk
	return data


def read_frame(sock):
	length, kind = struct.unpack("<IB", read_exact(sock, 5))
	return kind, read_exact(sock, length - 1)


class Body:
	def __init__(self, data):
		self.data, self.offset = data, 0

	def take(self, fmt):
		values = struct.unpack_from("<" + fmt, self.data, self.offset)
		self.offset += struct.calcsize("<" + fmt)
		return values if len(values) > 1 else values[0]

	def string(self):
		length = self.take("H")
		text = self.data[self.offset:self.offset + length].decode()
		self.offset += length
		return text


def read_object(reader):
	"""One snapshot object: id, kind, sprite, x, y, vx, vy, angle, frame, zoom,
	and for ships also swizzle, flags, cloak."""
	common = reader.take("IBIfffffff")
	return common + reader.take("HBf") if common[1] == SHIP else common


def handshake(sock, token, version=VERSION, interval=1):
	kind, body = read_frame(sock)
	reader = Body(body)
	hello = (kind, reader.take("I"), reader.take("H"), reader.string())
	sock.sendall(frame(AUTH, struct.pack("<H", version) + string(token) + struct.pack("<B", interval)))
	return hello


def refused(name, send, expect_text, extra=()):
	"""Start a server, connect, do something wrong, and expect exit 2 with an ERROR."""
	token = secrets.token_hex(16)
	server = Server(token, extra)
	try:
		sock = server.connect()
		if not sock:
			result(False, name + ": couldn't connect\n" + server.output())
			return
		got_error = ""
		try:
			send(sock, token)
			while True:
				kind, body = read_frame(sock)
				if kind == ERROR:
					got_error = Body(body).string()
		except (EOFError, ConnectionResetError, socket.timeout):
			pass
		status = server.wait()
		output = server.output()
		ok = status == 2 and expect_text in got_error and token not in output and token not in got_error
		result(ok, f"{name} (exit {status}, ERROR \"{got_error}\")" + ("" if ok else "\n" + output[-2000:]))
	finally:
		server.close()


def scenario_stream():
	token = secrets.token_hex(16)
	server = Server(token, ["--server-script", FLIGHT])
	try:
		# A port probe that connects and closes at once must not stop the server.
		probe = server.connect()
		if probe:
			probe.close()
		sock = server.connect()
		if not sock:
			result(False, "stream: couldn't connect\n" + server.output())
			return
		kind, magic, version, build = handshake(sock, token, interval=2)
		result(server.process.poll() is None, "a port probe before the controller doesn't stop server mode")
		result(kind == HELLO and magic == MAGIC and version == VERSION and build,
			f"HELLO carries magic, version {version}, and build \"{build[:12]}...\"")
		kind, body = read_frame(sock)
		if kind != READY:
			time.sleep(1)
			result(False, f"AUTH with the right token gets READY (got type {kind})\n" + server.output()[-3000:])
			return
		result(True, "AUTH with the right token gets READY")

		# Once the controller is attached, server mode stops listening.
		try:
			extra = socket.create_connection(("127.0.0.1", server.port), timeout=5)
			extra.close()
			result(False, "a second connection is refused")
		except ConnectionRefusedError:
			result(True, "a second connection is refused")

		sock.sendall(frame(PING, struct.pack("<I", 424242)))
		sprites, systems, snapshots, pong = {}, [], [], None
		undeclared, bad_fractions, bad_ids = 0, 0, 0
		try:
			while True:
				kind, body = read_frame(sock)
				reader = Body(body)
				if kind == SPRITE:
					sprite = reader.take("I")
					sprites[sprite] = reader.string()
				elif kind == SYSTEM:
					systems.append(reader.string())
				elif kind == PONG:
					pong = reader.take("I")
				elif kind == SNAPSHOT:
					tick, flags, alerts = reader.take("Q"), reader.take("B"), reader.take("B")
					planet = reader.string()
					flagship, target, target_stellar = reader.take("III")
					stats = reader.take("fffff")
					target_stats = reader.take("ff")
					if not all(0.0 <= v <= 1.0 for v in target_stats):
						bad_fractions += 1
					count = reader.take("H")
					objects = [read_object(reader) for _ in range(count)]
					if reader.offset != len(body):
						raise ValueError("snapshot length mismatch")
					undeclared += sum(1 for o in objects if o[2] and o[2] not in sprites)
					shields, hull, energy, heat, fuel = stats
					# Heat can pass 1 when overheated; the others are fractions.
					if flags & 2 and not (all(0 <= v <= 1 for v in (shields, hull, energy, fuel)) and heat >= 0):
						bad_fractions += 1
					ids = [o[0] for o in objects]
					if 0 in ids or len(ids) != len(set(ids)):
						bad_ids += 1
					snapshots.append((tick, flags, planet, flagship, objects, stats))
		except EOFError:
			pass
		status = server.wait()

		ticks = [s[0] for s in snapshots]
		result(pong == 424242, "PING gets a PONG with the same nonce")
		result(systems[:1] == ["Sol"], f"SYSTEM names the starting system: {systems[:1]}")
		result(len(ticks) > 100 and all(b - a == 2 for a, b in zip(ticks, ticks[1:])),
			f"{len(ticks)} snapshots, one every 2 ticks (interval 2), ticks {ticks[:1]}..{ticks[-1:]}")
		landed = [s for s in snapshots if s[1] & 1]
		result(landed and landed[0][2] == "Earth" and not landed[0][4], "landed snapshots name Earth and list no objects")
		in_flight = [s for s in snapshots if not s[1] & 1]
		flying = [s for s in in_flight if s[3] and any(o[0] == s[3] and o[1] == 1 for o in s[4])]
		kinds = set()
		fastest = 0
		for s in flying:
			mine = [o for o in s[4] if o[0] == s[3]][0]
			fastest = max(fastest, (mine[5] ** 2 + mine[6] ** 2) ** 0.5)
			kinds.update(o[1] for o in s[4])
		flagship_ids = {s[3] for s in flying}
		result(in_flight and len(flying) == len(in_flight) and len(flagship_ids) == 1 and fastest > 2,
			f"all {len(in_flight)} flying snapshots list the flagship (one stable id), top speed {fastest:.2f}")
		result({1, 2, 3, 4} <= kinds, f"object kinds seen in flight: {sorted(kinds)} (ship, stellar, minable, asteroid)")
		result(bad_ids == 0, "object ids in every snapshot are nonzero and unique")
		result(undeclared == 0 and sprites, f"every sprite id was declared first ({len(sprites)} sprites)")
		result(bad_fractions == 0, "flagship shields, hull, energy, heat, and fuel are fractions")
		result(status == 0, f"server mode exits 0 when the script ends (exit {status})")
	finally:
		server.close()


def scenario_disconnect():
	token = secrets.token_hex(16)
	server = Server(token)
	try:
		sock = server.connect()
		handshake(sock, token)
		read_frame(sock)
		time.sleep(1)
		sock.close()
		status = server.wait()
		output = server.output()
		result(status == 0 and "the controller disconnected" in output,
			f"a controller disconnect stops server mode with exit 0 (exit {status})")
	finally:
		server.close()


def scenario_timeout():
	server = Server(secrets.token_hex(16), ["--server-connect-timeout", "2"])
	try:
		status = server.wait(120)
		result(status == 2 and "no controller connected within 2 s" in server.output(),
			f"no controller within the connect timeout exits 2 (exit {status})")
	finally:
		server.close()


def command(held=0, aim=None):
	flags, x, y = (1, aim[0], aim[1]) if aim else (0, 0.0, 0.0)
	return frame(COMMAND, struct.pack("<QBff", held, flags, x, y))


class Snapshot:
	def __init__(self, body):
		reader = Body(body)
		self.tick, self.flags, self.alerts = reader.take("Q"), reader.take("B"), reader.take("B")
		self.planet = reader.string()
		self.flagship, self.target, self.target_stellar = reader.take("III")
		self.stats = reader.take("fffff")
		self.target_shields, self.target_hull = reader.take("ff")
		self.objects = [read_object(reader) for _ in range(reader.take("H"))]
		self.landed = bool(self.flags & 1)

	def ship(self):
		mine = [o for o in self.objects if o[0] == self.flagship]
		return mine[0] if mine else None

	def speed(self):
		ship = self.ship()
		return (ship[5] ** 2 + ship[6] ** 2) ** 0.5 if ship else 0.0


def read_galaxy(body):
	reader = Body(body)
	systems = []
	for _ in range(reader.take("H")):
		name = reader.string()
		x, y = reader.take("ff")
		color = (reader.take("B"), reader.take("B"), reader.take("B"))
		flags = reader.take("B")
		links = [reader.take("H") for _ in range(reader.take("B"))]
		planets = [reader.string() for _ in range(reader.take("B"))]
		systems.append({"name": name, "x": x, "y": y, "color": color, "flags": flags, "links": links,
			"planets": planets})
	if reader.offset != len(body):
		raise ValueError("GALAXY length mismatch")
	return systems


def read_route(body):
	reader = Body(body)
	route = [reader.take("H") for _ in range(reader.take("H"))]
	destination = reader.string()
	if reader.offset != len(body):
		raise ValueError("ROUTE length mismatch")
	return route, destination


def plot(system, planet=""):
	return frame(PLOT, struct.pack("<H", system) + string(planet))


def trade(request, commodity, amount):
	return frame(TRADE, struct.pack("<IBi", request, commodity, amount))


def read_planet(body):
	reader = Body(body)
	planet = {"name": reader.string(), "services": reader.take("B"), "credits": reader.take("Q"),
		"free": reader.take("I"), "size": reader.take("I")}
	planet["news"] = (reader.string(), reader.string(), reader.string())
	planet["commodities"] = []
	for _ in range(reader.take("B")):
		name = reader.string()
		price, held = reader.take("II")
		planet["commodities"].append({"name": name, "price": price, "held": held})
	if reader.offset != len(body):
		raise ValueError("PLANET length mismatch")
	return planet


def depart(request, take_off, accepted=""):
	return frame(DEPART, struct.pack("<IB", request, 1 if take_off else 0) + string(accepted))


class Pilot:
	"""Drives one server-mode session: each step sends held keys every snapshot
	until its check passes or its time runs out."""

	def __init__(self, name, save="Command Pilot.txt", extra=(), plugins=False):
		self.name = name
		self.token = secrets.token_hex(16)
		self.server = Server(self.token, extra=extra, save=save, plugins=plugins)
		self.sock = self.server.connect()
		self.sprites, self.systems, self.last = {}, [], None
		self.galaxy, self.route, self.departures = [], None, []
		self.planets, self.trades = [], []
		if not self.sock:
			raise RuntimeError("couldn't connect\n" + self.server.output())
		self.sock.settimeout(30)
		handshake(self.sock, self.token, interval=1)
		kind, _ = read_frame(self.sock)
		if kind != READY:
			raise RuntimeError(f"no READY (type {kind})")

	def next(self):
		while True:
			kind, body = read_frame(self.sock)
			if kind == SPRITE:
				reader = Body(body)
				sprite = reader.take("I")
				self.sprites[sprite] = reader.string()
			elif kind == SYSTEM:
				self.systems.append(Body(body).string())
			elif kind == GALAXY:
				self.galaxy = read_galaxy(body)
			elif kind == ROUTE:
				self.route = read_route(body)
			elif kind == DEPARTURE:
				reader = Body(body)
				request, status = reader.take("I"), reader.take("B")
				self.departures.append((request, status, reader.string()))
			elif kind == PLANET:
				self.planets.append(read_planet(body))
			elif kind == TRADED:
				reader = Body(body)
				self.trades.append((reader.take("I"), reader.take("B"), reader.take("i"), reader.string()))
			elif kind == SNAPSHOT:
				self.last = Snapshot(body)
				return self.last

	def index(self, name):
		found = [i for i, entry in enumerate(self.galaxy) if entry["name"] == name]
		return found[0] if found else None

	def route_names(self):
		return [self.galaxy[i]["name"] if i < len(self.galaxy) else "?" for i in self.route[0]] if self.route else []

	def answer(self, request, seconds=5):
		"""Wait for the DEPARTURE answering a request."""
		found = self.hold(seconds, 0, until=lambda s: any(d[0] == request for d in self.departures))
		return [d for d in self.departures if d[0] == request][0] if found else None

	def hold(self, seconds, held=0, aim=None, until=None, send=True):
		"""Hold keys (resent every snapshot) for up to `seconds`. Returns the
		snapshot where `until` passed, or None when time ran out."""
		deadline = time.time() + seconds
		while time.time() < deadline:
			if send:
				self.sock.sendall(command(held, aim(self.last) if callable(aim) else aim))
			snapshot = self.next()
			if until and until(snapshot):
				return snapshot
		return None

	def press(self, held):
		"""Press and release: held for a few ticks, then nothing for a few."""
		self.hold(0.1, held)
		self.hold(0.1, 0)
		return self.last

	def trade(self, request, commodity, amount, seconds=5):
		"""Send a TRADE and wait for its TRADED and the PLANET after it."""
		before = len(self.planets)
		self.sock.sendall(trade(request, commodity, amount))
		found = self.hold(seconds, 0, until=lambda s: any(t[0] == request for t in self.trades))
		answer = [t for t in self.trades if t[0] == request][0] if found else None
		if answer and answer[1] == 0:
			self.hold(2, 0, until=lambda s: len(self.planets) > before)
		return answer

	def take_off(self):
		# Pressed at once, before the planet screen has opened: the press waits for it.
		return self.hold(20, BIT["TAKE_OFF"], until=lambda s: not s.landed and s.ship()) is not None

	def close(self):
		try:
			self.sock.close()
		except OSError:
			pass
		status = self.server.wait()
		output = self.server.output()
		self.server.close()
		return status, output


def scenario_helm():
	"""The Helm's map and take-off (docs/server-protocol.md: GALAXY, ROUTE, PLOT, DEPART)."""
	name = "helm"
	try:
		pilot = Pilot(name)
	except (RuntimeError, OSError, EOFError) as error:
		result(False, f"{name}: {error}")
		return
	try:
		pilot.hold(10, 0, until=lambda s: pilot.galaxy and pilot.route is not None)
		sol = pilot.index("Sol")
		alpha = pilot.index("Alpha Centauri")
		current = [entry["name"] for entry in pilot.galaxy if entry["flags"] & 4]
		result(sol is not None and alpha is not None and current == ["Sol"],
			f"helm: GALAXY lists the known systems, Sol current ({len(pilot.galaxy)} systems, current {current})")
		linked = sol is not None and alpha is not None and (
			alpha in pilot.galaxy[sol]["links"] or sol in pilot.galaxy[alpha]["links"])
		result(linked and "Earth" in (pilot.galaxy[sol]["planets"] if sol is not None else []),
			"helm: GALAXY links Sol and Alpha Centauri and lists Earth")
		result(pilot.route_names() == ["Alpha Centauri"], f"helm: ROUTE carries the saved plan ({pilot.route_names()})")

		pilot.sock.sendall(plot(NO_SYSTEM))
		cleared = pilot.hold(3, 0, until=lambda s: pilot.route is not None and not pilot.route[0])
		vega = pilot.index("Vega")
		pilot.sock.sendall(plot(vega if vega is not None else NO_SYSTEM))
		plotted = pilot.hold(3, 0, until=lambda s: pilot.route_names()[-1:] == ["Vega"])
		result(cleared is not None and plotted is not None,
			f"helm: PLOT clears the route and plots a new one (to Vega: {pilot.route_names()})")
		pilot.sock.sendall(plot(len(pilot.galaxy) + 5))
		pilot.hold(1, 0, until=lambda s: False)
		result(pilot.route_names()[-1:] == ["Vega"],
			f"helm: a PLOT to an unknown index leaves the route alone ({pilot.route_names()})")
		pilot.sock.sendall(plot(alpha, "No Such Planet"))
		back = pilot.hold(3, 0, until=lambda s: pilot.route_names() == ["Alpha Centauri"])
		result(back is not None and pilot.route[1] == "",
			f"helm: the last plot wins, and a planet GALAXY doesn't list isn't a destination ({pilot.route})")
		pilot.sock.sendall(plot(sol, "Earth"))
		local = pilot.hold(3, 0, until=lambda s: pilot.route == ([], "Earth"))
		result(local is not None, f"helm: a planet in the ship's own system clears the route and stays the destination ({pilot.route})")
		pilot.sock.sendall(plot(alpha))
		pilot.hold(3, 0, until=lambda s: pilot.route_names() == ["Alpha Centauri"])

		pilot.hold(1, 0, until=lambda s: False)
		pilot.sock.sendall(depart(1, False))
		checked = pilot.answer(1)
		result(checked is not None and checked[1] == READY_TO_GO and pilot.last.landed,
			f"helm: DEPART checks without taking off ({checked})")
		pilot.sock.sendall(depart(2, True, "a warning nobody saw"))
		changed = pilot.answer(2)
		result(changed is not None and changed[1] == CHANGED and pilot.last.landed,
			f"helm: DEPART with a different accepted text doesn't launch ({changed})")
		pilot.sock.sendall(depart(3, True, ""))
		launched = pilot.answer(3)
		flying = pilot.hold(10, 0, until=lambda s: not s.landed and s.ship())
		result(launched is not None and launched[1] == LAUNCHED and flying is not None,
			f"helm: DEPART takes off when nothing changed ({launched})")
		pilot.sock.sendall(depart(4, False))
		blocked = pilot.answer(4)
		result(blocked is not None and blocked[1] == BLOCKED, f"helm: DEPART in flight is blocked ({blocked})")
		result(not [d for d in pilot.departures if d[0] == 0], "helm: no forced-launch notice for the Helm's take-off")
	except (OSError, EOFError, TypeError, IndexError, ValueError) as error:
		result(False, f"{name} stopped: {error!r}\n" + pilot.server.output()[-2000:])
	finally:
		status, output = pilot.close()
		result(status == 0, f"{name}: server mode exits 0 on disconnect (exit {status})")


def scenario_departure_warnings():
	"""Pre-flight warnings come back as text, and only that text launches."""
	name = "departure warnings"
	try:
		pilot = Pilot(name, save="Warn Pilot.txt")
	except (RuntimeError, OSError, EOFError) as error:
		result(False, f"{name}: {error}")
		return
	try:
		pilot.hold(2, 0, until=lambda s: False)
		pilot.sock.sendall(depart(1, False))
		checked = pilot.answer(1)
		warned = checked is not None and checked[1] == WARN and "cargo" in checked[2]
		result(warned, f"{name}: too much cargo is a warning, with Endless Sky's text ({checked})")
		pilot.sock.sendall(depart(2, True, ""))
		refused_launch = pilot.answer(2)
		result(refused_launch is not None and refused_launch[1] == CHANGED and pilot.last.landed,
			f"{name}: taking off without accepting the warning doesn't launch ({refused_launch})")
		pilot.sock.sendall(depart(3, True, checked[2] if checked else ""))
		launched = pilot.answer(3)
		flying = pilot.hold(10, 0, until=lambda s: not s.landed and s.ship())
		result(launched is not None and launched[1] == LAUNCHED and flying is not None,
			f"{name}: accepting the same text launches ({launched})")
	except (OSError, EOFError, TypeError, IndexError, ValueError) as error:
		result(False, f"{name} stopped: {error!r}\n" + pilot.server.output()[-2000:])
	finally:
		status, output = pilot.close()
		result(status == 0, f"{name}: server mode exits 0 on disconnect (exit {status})")


def scenario_forced_launch():
	"""A pilot saved while a mission forces departure leaves at once, and the
	controller hears about it (DEPARTURE request 0)."""
	name = "forced launch"
	try:
		pilot = Pilot(name, save="Launch Pilot.txt")
	except (RuntimeError, OSError, EOFError) as error:
		result(False, f"{name}: {error}")
		return
	try:
		flying = pilot.hold(15, 0, until=lambda s: not s.landed and s.ship())
		pilot.hold(1, 0, until=lambda s: any(d[0] == 0 for d in pilot.departures))
		notices = [d for d in pilot.departures if d[0] == 0]
		result(flying is not None and len(notices) == 1 and notices[0][1] == LAUNCHED,
			f"{name}: the ship leaves with no take-off key, and one LAUNCHED notice comes ({notices})")
		result(len(notices) == 1 and notices[0][2] == "Test Escort",
			f"{name}: the notice names the mission kept in the save ({notices})")
	except (OSError, EOFError, TypeError, IndexError, ValueError) as error:
		result(False, f"{name} stopped: {error!r}\n" + pilot.server.output()[-2000:])
	finally:
		status, output = pilot.close()
		result(status == 0, f"{name}: server mode exits 0 on disconnect (exit {status})")


def scenario_planet():
	"""The planet screens' shared state and trading (docs/server-protocol.md: PLANET, TRADE)."""
	name = "planet"
	try:
		pilot = Pilot(name, save="Spaceport Pilot.txt", plugins=True)
	except (RuntimeError, OSError, EOFError) as error:
		result(False, f"{name}: {error}")
		return
	try:
		pilot.hold(10, 0, until=lambda s: pilot.planets)
		pilot.hold(0.5, 0)
		planet = pilot.planets[-1] if pilot.planets else None
		result(planet is not None and planet["name"] == "Earth" and planet["services"] & TRADING
			and planet["services"] & SPACEPORT and planet["size"] > 0,
			f"{name}: landed, PLANET names Earth with trading and a spaceport "
			f"({planet and (planet['name'], planet['services'], planet['free'], planet['size'])})")
		names = [c["name"] for c in planet["commodities"]] if planet else []
		food = names.index("Food") if "Food" in names else None
		result(food is not None and all(c["price"] > 0 for c in planet["commodities"]),
			f"{name}: every commodity has a price on Earth ({len(names)} commodities)")
		if food is None:
			return
		price, held, credits = planet["commodities"][food]["price"], planet["commodities"][food]["held"], planet["credits"]
		bought = pilot.trade(1, food, 5)
		after = pilot.planets[-1]
		result(bought == (1, 0, 5, "") and after["commodities"][food]["held"] == held + 5
			and after["credits"] == credits - 5 * price and after["free"] == planet["free"] - 5,
			f"{name}: TRADE buys 5 Food at {price} ({bought}, credits {credits} to {after['credits']})")
		sold = pilot.trade(2, food, -(held + 10))
		after = pilot.planets[-1]
		result(sold == (2, 0, -(held + 5), "") and after["commodities"][food]["held"] == 0,
			f"{name}: selling more than is aboard sells what is ({sold}, {held + 5} aboard)")
		none = pilot.trade(3, food, -1)
		result(none is not None and none[1] == 1 and none[2] == 0 and "no Food aboard" in none[3],
			f"{name}: selling with none aboard is refused with a reason ({none})")
		free = pilot.planets[-1]["free"]
		most = pilot.trade(4, food, 1000000)
		result(most is not None and most[1] == 0 and most[2] == free and pilot.planets[-1]["free"] == 0,
			f"{name}: a purchase past the hold buys what fits ({most}, {free} tons free)")
		full = pilot.trade(5, food, 1)
		result(full is not None and full[1] == 1 and "hold is full" in full[3],
			f"{name}: with the hold full a purchase is refused ({full})")
		pilot.trade(6, food, -1000000)
		bad = pilot.trade(7, 255, 1)
		result(bad is not None and bad[1] == 1 and "no such commodity" in bad[3],
			f"{name}: an unknown commodity is refused ({bad})")
		news = {p["news"] for p in pilot.planets}
		result(len(news) == 1, f"{name}: every PLANET on one landing carries the same news ({news})")
		count, credits = len(pilot.planets), pilot.planets[-1]["credits"]
		size, free = pilot.planets[-1]["size"], pilot.planets[-1]["free"]
		flying = pilot.take_off()
		pilot.hold(1, 0)
		result(flying and len(pilot.planets) == count, f"{name}: no PLANET in flight")
		late = pilot.trade(8, food, 1, seconds=2)
		result(late is not None and late[1] == 1 and "isn't landed" in late[3],
			f"{name}: a TRADE in flight is refused ({late})")
		# Endless Sky makes the missions it offers on landing, not on a load:
		# land on Earth again. The test plugin's spaceport mission pays 777,000
		# when it's offered (landing itself may cost a little), and no
		# spaceport screen is ever opened here.
		pilot.press(BIT["LAND"])
		landed = pilot.hold(60, 0, until=lambda s: s.landed)
		offered = lambda p: credits + 770000 <= p["credits"] <= credits + 777000
		pilot.hold(10, 0, until=lambda s: len(pilot.planets) > count and offered(pilot.planets[-1]))
		pilot.hold(1, 0)
		again = pilot.planets[count:]
		result(landed is not None and landed.planet == "Earth" and again and offered(again[-1]),
			f"{name}: landing again offers the spaceport's mission at once, with no screen opened "
			f"({landed and landed.planet}, credits {credits} to {again and again[-1]['credits']})")
		result(again and all(p["credits"] <= credits + 777000 for p in again),
			f"{name}: and only once on that landing")
		# The first PLANET of a real landing comes after landing pooled the
		# cargo, and the news is picked then, once.
		first = again[0] if again else None
		result(first is not None and first["size"] == size and first["free"] == free,
			f"{name}: the first PLANET after landing shows the pooled hold "
			f"({first and (first['size'], first['free'])}, before take-off {(size, free)})")
		news = {p["news"] for p in again}
		result(len(news) == 1, f"{name}: every PLANET on a real landing carries the same news ({len(news)} items)")
		# A trade and a take-off in one write apply in the order they came.
		before = len(pilot.planets)
		pilot.sock.sendall(trade(9, food, 1) + depart(10, True, ""))
		launched = pilot.answer(10)
		bought = [t for t in pilot.trades if t[0] == 9]
		result(bought and bought[0][1] == 0 and bought[0][2] == 1 and launched is not None
			and launched[1] == LAUNCHED,
			f"{name}: a TRADE just before a DEPART trades, then the ship leaves ({bought}, {launched})")
		# And the other way round, once landed again: the take-off first.
		pilot.hold(1, 0)
		pilot.press(BIT["LAND"])
		pilot.hold(60, 0, until=lambda s: s.landed)
		before = len(pilot.planets)
		pilot.hold(10, 0, until=lambda s: len(pilot.planets) > before)
		pilot.sock.sendall(depart(11, True, "") + trade(12, food, 1))
		launched = pilot.answer(11)
		late = [t for t in pilot.trades if t[0] == 12] if pilot.hold(5, 0,
			until=lambda s: any(t[0] == 12 for t in pilot.trades)) else []
		# With no fixed seed, Endless Sky's own spaceport missions can offer a
		# conversation on this landing; then the take-off is blocked and the
		# trade is refused for the same cover. Either way the trade sees what
		# the DEPART left.
		gone = launched is not None and launched[1] == LAUNCHED and late and late[0][1] == 1 \
			and "isn't landed" in late[0][3]
		covered = launched is not None and launched[1] == BLOCKED and "dialog" in launched[2] \
			and late and late[0][1] == 1 and "can't answer it yet" in late[0][3]
		result(gone or covered,
			f"{name}: a TRADE just after a DEPART sees what the DEPART left ({launched}, {late})")
	finally:
		status, output = pilot.close()
		result(status == 0, f"{name}: server mode exits 0 on disconnect (exit {status})")


def scenario_planet_conversation():
	"""A trade waits for the conversation over the planet screen: Endless Sky
	saves a snapshot from before the conversation, which would drop it."""
	name = "planet conversation"
	try:
		pilot = Pilot(name, save="Conversation Pilot.txt", plugins=True)
	except (RuntimeError, OSError, EOFError) as error:
		result(False, f"{name}: {error}")
		return
	try:
		pilot.hold(10, 0, until=lambda s: pilot.planets)
		planet = pilot.planets[-1] if pilot.planets else None
		names = [c["name"] for c in planet["commodities"]] if planet else []
		food = names.index("Food") if "Food" in names else 0
		count = len(pilot.planets)
		# Offers are made on a real landing, not on a load.
		result(pilot.take_off(), f"{name}: TAKE_OFF leaves the planet")
		pilot.hold(1, 0)
		pilot.press(BIT["LAND"])
		landed = pilot.hold(60, 0, until=lambda s: s.landed)
		pilot.hold(10, 0, until=lambda s: len(pilot.planets) > count)
		# The offer opens on a tick after the planet screen does; a trade
		# before it is in the conversation's snapshot, so only wait for it.
		pilot.hold(2, 0)
		covered = pilot.trade(1, food, 1)
		result(landed is not None and covered is not None and covered[1] == 1
			and "can't answer it yet" in covered[3],
			f"{name}: a TRADE under the spaceport's conversation is refused "
			f"({landed and landed.planet}, {covered})")
	finally:
		status, output = pilot.close()
		result(status == 0, f"{name}: server mode exits 0 on disconnect (exit {status})")


def scenario_port_restores():
	"""A worn ship leaves Earth full (plfx). Snapshots carry no stats while
	landed, and take-off applies the port's recharges too, so this checks
	what the port restores, not whether landing or take-off did it."""
	name = "port restores"
	try:
		pilot = Pilot(name, save="Worn Pilot.txt")
	except (RuntimeError, OSError, EOFError) as error:
		result(False, f"{name}: {error}")
		return
	try:
		# Snapshots carry no ship stats while landed: read them on leaving.
		# Taking off recharges with the port's recharges too, so this checks
		# the port restores, not which of the two did.
		flying = pilot.take_off()
		stats = pilot.last.stats if flying else None
		result(stats is not None and stats[0] > 0.99 and stats[1] > 0.99 and stats[4] > 0.99,
			f"{name}: a ship saved with low shields, hull, and fuel leaves Earth restored ({stats})")
	finally:
		status, output = pilot.close()
		result(status == 0, f"{name}: server mode exits 0 on disconnect (exit {status})")


def scenario_turret_aim():
	"""The turret aim override (held AIM_TURRET_HOLD) points turret fire at the
	aim point, a world position, as the windowed game aims at the mouse."""
	name = "turret aim"
	try:
		pilot = Pilot(name, save="Turret Pilot.txt")
	except (RuntimeError, OSError, EOFError) as error:
		result(False, f"{name}: {error}")
		return
	try:
		result(pilot.take_off(), f"{name}: TAKE_OFF leaves the planet")
		pilot.hold(3, BIT["STOP"], until=lambda s: s.speed() < 0.2)
		flagship = pilot.last.flagship

		def fire(offset):
			"""Hold the override and fire at flagship + offset; the mean
			direction of the new blaster shots' velocity relative to the ship.
			Only shots first seen near the flagship count, so other ships'
			fire in Sol doesn't."""
			seen, sums, count = set(), [0.0, 0.0], [0]
			def blaster(o):
				return o[1] == 5 and pilot.sprites.get(o[2]) == "projectile/blaster"
			def collect(s):
				ship = s.ship()
				for o in s.objects:
					if blaster(o) and o[0] not in seen:
						seen.add(o[0])
						if math.hypot(o[3] - ship[3], o[4] - ship[4]) < 100:
							count[0] += 1
							sums[0] += o[5] - ship[5]
							sums[1] += o[6] - ship[6]
				return False
			aim = lambda s: (s.ship()[3] + offset[0], s.ship()[4] + offset[1])
			# The turret turns at its own rate (3.6 degrees a tick): let it
			# swing around first, and count only shots fired after that.
			pilot.hold(1.5, BIT["AIM_TURRET_HOLD"], aim=aim)
			seen.update(o[0] for o in pilot.last.objects)
			pilot.hold(1.5, BIT["AIM_TURRET_HOLD"] | BIT["PRIMARY"], aim=aim, until=collect)
			pilot.hold(0.5, 0, until=collect)
			return count[0], math.degrees(math.atan2(sums[0], -sums[1])) % 360 if count[0] else None

		east = fire((600.0, 0.0))
		west = fire((-600.0, 0.0))
		north = fire((0.0, -600.0))
		result(east[0] >= 2 and angle_gap(east[1], 90) < 10,
			f"{name}: held AIM_TURRET_HOLD fires the turret toward an aim point to the east ({east[0]} shots, heading {east[1]})")
		result(west[0] >= 2 and angle_gap(west[1], 270) < 10,
			f"{name}: and toward one to the west ({west[0]} shots, heading {west[1]})")
		result(north[0] >= 2 and angle_gap(north[1], 0) < 10,
			f"{name}: and toward one to the north ({north[0]} shots, heading {north[1]})")
		result(pilot.last.flagship == flagship, f"{name}: the same flagship throughout")
	except (OSError, EOFError, TypeError, IndexError, ValueError) as error:
		result(False, f"{name} stopped: {error!r}\n" + pilot.server.output()[-2000:])
	finally:
		status, output = pilot.close()
		result(status == 0, f"{name}: server mode exits 0 on disconnect (exit {status})")


def angle_gap(a, b):
	return abs((a - b + 180) % 360 - 180)


def scenario_flight_commands():
	try:
		pilot = Pilot("flight")
	except (RuntimeError, OSError, EOFError) as error:
		result(False, f"flight commands: {error}")
		return
	try:
		start = pilot.hold(5, 0, until=lambda s: True)
		result(start.landed and start.planet == "Earth", "the command pilot starts landed on Earth")
		result(pilot.take_off(), "TAKE_OFF leaves the planet")
		flagship = pilot.last.flagship

		pilot.hold(1.5, 0)
		before = pilot.last.speed()
		pilot.hold(1.5, BIT["FORWARD"])
		thrusting = pilot.last.speed()
		result(thrusting > before + 1, f"held FORWARD accelerates the flagship ({before:.2f} to {thrusting:.2f})")

		# Stop sending: after the 250 ms staleness limit the keys count as released.
		pilot.hold(0.4, send=False)
		released = pilot.last.speed()
		pilot.hold(1.5, send=False)
		later = pilot.last.speed()
		result(later <= released + 0.05, f"silent controller: thrust stops after 250 ms ({released:.2f} then {later:.2f})")

		# STOP is shift+BACK, translated by the engine's own key handling.
		stopped = pilot.hold(20, BIT["SHIFT"] | BIT["BACK"], until=lambda s: s.speed() < 0.2)
		result(stopped is not None, f"held SHIFT+BACK stops the flagship (speed {pilot.last.speed():.2f})")
		# STOP has its own bit too, for a crew whose merged keys can't keep SHIFT.
		pilot.hold(1.5, BIT["FORWARD"])
		moving = pilot.last.speed()
		stopped = pilot.hold(20, BIT["STOP"], until=lambda s: s.speed() < 0.2)
		result(moving > 1 and stopped is not None,
			f"held STOP stops the flagship ({moving:.2f} to {pilot.last.speed():.2f})")

		# Mouse turning with no aim point steers nowhere. The stop autopilot
		# keeps correcting for a moment after the speed check, so let the ship
		# settle and require it to hold still with no keys first.
		pilot.hold(2, 0)
		facing = pilot.last.ship()[7]
		pilot.hold(0.5, 0)
		settled = angle_gap(pilot.last.ship()[7], facing)
		facing = pilot.last.ship()[7]
		pilot.hold(1, BIT["MOUSE_TURNING_HOLD"])
		drift = angle_gap(pilot.last.ship()[7], facing)
		result(settled < 0.1 and drift < 0.1,
			f"MOUSE_TURNING_HOLD with no aim point doesn't turn (moved {drift:.2f} degrees; {settled:.2f} with no keys)")

		# Mouse turning: face a world point to the east of the flagship.
		east = lambda s: (s.ship()[3] + 2000.0, s.ship()[4])
		turned = pilot.hold(5, BIT["MOUSE_TURNING_HOLD"], aim=east, until=lambda s: angle_gap(s.ship()[7], 90) < 3)
		result(turned is not None, f"MOUSE_TURNING_HOLD turns toward the aim point (facing {pilot.last.ship()[7]:.1f})")

		# Fire the gun: projectiles appear, each keeping its id while it flies.
		tracks = {}
		def collect(s):
			for o in s.objects:
				if o[1] == 5:
					tracks.setdefault(o[0], []).append((s.tick, o[3], o[4]))
			return False
		pilot.hold(1.0, BIT["PRIMARY"], until=collect)
		pilot.hold(0.5, 0, until=collect)
		moving = [t for t in tracks.values() if len(t) > 3 and t[-1][1:] != t[0][1:]]
		result(len(moving) >= 2, f"held PRIMARY fires: {len(tracks)} projectiles, {len(moving)} tracked across snapshots")

		# Target cycling through escorts (shift+TARGET), then back to none.
		first = pilot.press(BIT["SHIFT"] | BIT["TARGET"])
		first = pilot.hold(0.2, 0, until=lambda s: True)
		escort = first.target
		result(escort and escort != flagship and any(o[0] == escort and o[1] == 1 for o in first.objects),
			f"SHIFT+TARGET selects the escort (target {escort})")
		pilot.press(BIT["SHIFT"] | BIT["TARGET"])
		after = pilot.hold(0.2, 0, until=lambda s: True)
		result(after.target == 0, f"a second SHIFT+TARGET cycles past the only escort (target {after.target})")

		# LAND picks a planet; pressing it again soon after cycles to another.
		pilot.press(BIT["LAND"])
		one = pilot.hold(0.3, 0, until=lambda s: s.target_stellar)
		pilot.press(BIT["LAND"])
		two = pilot.hold(0.3, 0, until=lambda s: s.target_stellar and s.target_stellar != one.target_stellar) if one else None
		result(one is not None and two is not None,
			f"LAND targets a planet and a second press cycles it ({one and one.target_stellar} to {two and two.target_stellar})")
		# TAKE_OFF held through the approach is a press made in flight: it must
		# not take off again once landed.
		landed = pilot.hold(90, BIT["TAKE_OFF"], until=lambda s: s.landed)
		result(landed is not None and landed.planet, f"the autopilot lands ({landed and landed.planet})")
		stayed = pilot.hold(2, BIT["TAKE_OFF"], until=lambda s: not s.landed)
		result(landed is not None and stayed is None, "TAKE_OFF held through a landing doesn't take off again")
	except (OSError, EOFError, TypeError, IndexError) as error:
		result(False, f"flight commands stopped: {error!r}\n" + pilot.server.output()[-2000:])
	finally:
		status, output = pilot.close()
		result(status == 0, f"flight commands: server mode exits 0 on disconnect (exit {status})")


JUMP_TIMES = []


def scenario_jump(fleet, shifted=False):
	name = ("fleet jump (SHIFT+JUMP)" if shifted else "fleet jump") if fleet else "jump"
	try:
		pilot = Pilot(name)
	except (RuntimeError, OSError, EOFError) as error:
		result(False, f"{name}: {error}")
		return
	try:
		result(pilot.take_off(), f"{name}: TAKE_OFF leaves the planet")
		pilot.hold(1, 0)
		key = (BIT["SHIFT"] | BIT["JUMP"] if shifted else BIT["FLEET_JUMP"]) if fleet else BIT["JUMP"]
		if fleet and shifted:
			# The engine turns SHIFT+JUMP into a fleet jump; like a held JUMP, it
			# waits while held and jumps on release.
			pilot.hold(0.5, key)
			arrived = pilot.hold(90, 0, until=lambda s: pilot.systems[-1:] == ["Alpha Centauri"])
		elif fleet:
			# Fleet jump is a press: the flagship waits for its escorts, then jumps.
			pressed = time.time()
			pilot.press(key)
			arrived = pilot.hold(90, 0, until=lambda s: pilot.systems[-1:] == ["Alpha Centauri"])
			if arrived:
				# The control for the held-JUMP check: how long a jump that
				# doesn't wait takes from a standing start after take-off.
				JUMP_TIMES.append(time.time() - pressed)
		else:
			# A held JUMP waits (the engine sends WAIT); releasing it jumps. The
			# key is held longer than the fleet jump's press-to-arrival time, so a
			# jump that ignored the hold would have left Sol.
			held_for = max(JUMP_TIMES + [10.0]) + 2
			early = pilot.hold(held_for, key, until=lambda s: pilot.systems[-1:] != ["Sol"])
			released = time.time()
			arrived = pilot.hold(90, 0, until=lambda s: pilot.systems[-1:] == ["Alpha Centauri"])
			took = time.time() - released
			control = f"{JUMP_TIMES[0]:.1f} s" if JUMP_TIMES else "unmeasured (the fleet jump failed)"
			result(early is None and arrived is not None and bool(JUMP_TIMES),
				f"held JUMP waits while the key is held ({held_for:.1f} s held; a pressed jump took {control};"
				f" arrival {took:.1f} s after release)")
		result(arrived is not None, f"{name} reaches Alpha Centauri along the travel plan (systems {pilot.systems})")
		if arrived and fleet:
			barge = pilot.sprites.get(arrived.ship()[2]) if arrived.ship() else None
			companion = pilot.hold(10, 0, until=lambda s: s.ship() and any(
				o[0] != s.flagship and o[1] == 1 and pilot.sprites.get(o[2]) == barge
				and ((o[3] - s.ship()[3]) ** 2 + (o[4] - s.ship()[4]) ** 2) ** 0.5 < 3000 for o in s.objects))
			result(companion is not None, "the escort arrives with the flagship")
	except (OSError, EOFError, TypeError, IndexError) as error:
		result(False, f"{name} stopped: {error!r}\n" + pilot.server.output()[-2000:])
	finally:
		status, output = pilot.close()
		result(status == 0, f"{name}: server mode exits 0 on disconnect (exit {status})")


def scenario_alerts(script_name, bits, checks, save="Alert Pilot.txt"):
	"""Snapshots report alert causes: a hostile ship targeting the flagship
	(bit 0), damage to it (bit 1), and a finished scan of it (bit 2)."""
	name = "alerts"
	script = os.path.join(os.path.dirname(os.path.abspath(__file__)), script_name)
	try:
		# A fixed seed on one thread makes the AI's choices (where a fleet
		# arrives, whether a surveillance ship scans) the same on every run.
		# Seed 1 brings the pirates in range within the script's window; of
		# seeds 1 to 8, 1, 2, and 4 pass all three scripts. Anything that draws
		# random numbers changes which seeds work (animated sprites' random
		# start frames moved it off seed 3; the spaceport news's phrases and
		# portrait draw on landing, for an item seeded by the day and planet):
		# if the data or AI changes, probe seeds with only these scenarios and
		# pick another.
		pilot = Pilot(name, save=save,
			extra=("--rngseed", "1", "--tq-threads", "1", "--server-script", script))
	except (RuntimeError, OSError, EOFError) as error:
		result(False, f"{name}: {error}")
		return
	seen = {"landed": 0, "flying": 0, "last": 0, "shields": 1.0}
	try:
		def note(s):
			key = "landed" if s.landed else "flying"
			seen[key] |= s.alerts
			seen["last"] = s.tick
			if not s.landed and s.tick >= 300:
				seen["shields"] = min(seen["shields"], s.stats[0])
			return False
		pilot.hold(20, 0, send=False, until=lambda s: note(s) or s.tick >= 150)
		result(seen["landed"] == 0, f"{name}: no alerts while landed (bits {seen['landed']})")
		try:
			pilot.hold(60, 0, send=False, until=lambda s: note(s) or (seen["flying"] & bits) == bits)
		except EOFError:
			pass  # the script ended first; report what was seen
		for bit, text in checks:
			result(seen["flying"] & bit, f"{name}: {text} (bits {seen['flying']})")
		if not checks:
			# Sol's own patrols may scan the ship (bit 2); nothing may target or hit it.
			# The gun costs shields to fire, so this is the case a shield drop
			# would get wrong; it only counts if the script ran to its end.
			status = pilot.server.wait()
			ran = status == 0 and seen["last"] >= 880 and seen["shields"] < 0.999
			result(ran and seen["flying"] & 3 == 0,
				f"{name}: no attack alerts in quiet flight, firing and thrust included (bits {seen['flying']}, "
				f"exit {status}, last tick {seen['last']}, lowest shields {seen['shields']:.3f})")
	except (OSError, EOFError, TypeError, IndexError) as error:
		result(False, f"{name} stopped: {error!r}\n" + pilot.server.output()[-2000:])
	finally:
		pilot.close()


def scenario_destroyed_flagship():
	"""A destroyed flagship stays the pilot's flagship in Endless Sky; the snapshot
	flags it (bit 2) and keeps its fractions in range."""
	name = "destroyed flagship"
	script = os.path.join(os.path.dirname(os.path.abspath(__file__)), "destroy-flagship.txt")
	try:
		pilot = Pilot(name, save="Server Pilot.txt", extra=("--server-script", script))
	except (RuntimeError, OSError, EOFError) as error:
		result(False, f"{name}: {error}")
		return
	try:
		before = pilot.hold(20, 0, send=False, until=lambda s: 200 <= s.tick < 300)
		after = pilot.hold(20, 0, send=False, until=lambda s: s.tick >= 330)
		result(before is not None and before.flags & 2 and not before.flags & 4 and not before.landed,
			f"{name}: in flight before, the destroyed bit is clear (flags {before.flags if before else None})")
		result(after is not None and after.flags & 2 and after.flags & 4,
			f"{name}: after, the pilot still has a flagship and it's flagged destroyed"
			f" (flags {after.flags if after else None})")
		result(after is not None and all(0 <= v <= 1 for v in after.stats[:3] + after.stats[4:])
			and after.stats[1] == 0 and after.stats[3] >= 0,
			f"{name}: fractions stay in range, hull 0 (stats {after.stats if after else None})")
		# The script ends at tick 360; server mode then exits on its own.
		try:
			pilot.hold(20, 0, send=False)
		except (OSError, EOFError):
			pass
	except (OSError, EOFError, TypeError, IndexError) as error:
		result(False, f"{name} stopped: {error!r}\n" + pilot.server.output()[-2000:])
	finally:
		status, output = pilot.close()
		result(status == 0, f"{name}: server mode exits 0 when the script ends (exit {status})")


def scenario_view():
	"""The drawing descriptors (mvds): every ship's look, model, outfits, and
	swizzle are declared before a snapshot uses them, and snapshots carry
	animation frames, engine flags, and effects. Runs view.txt's fight."""
	token = secrets.token_hex(16)
	server = Server(token, ["--server-script", os.path.join(os.path.dirname(FLIGHT), "view.txt"),
		"--rngseed", "3", "--tq-threads", "1"])
	sprites, models, outfits, swizzles, looks = {}, {}, {}, {}, {}
	late, sizes, thrusting, kinds, swizzled, effects, animated = [], [], 0, set(), set(), 0, 0
	named, targeted, bad_target = 0, 0, 0
	# ES_VIEW_RECORD names a file to keep the raw frames in, for measuring the
	# game server's relay against a real fight. Not set in CI.
	record = open(os.environ["ES_VIEW_RECORD"], "wb") if os.environ.get("ES_VIEW_RECORD") else None
	try:
		sock = server.connect()
		handshake(sock, token, interval=1)
		read_frame(sock)
		while True:
			kind, body = read_frame(sock)
			if record:
				record.write(frame(kind, body))
			reader = Body(body)
			if kind == SPRITE:
				sprite = reader.take("I")
				sprites[sprite] = reader.string()
			elif kind == MODEL:
				model, name = reader.take("I"), reader.string()
				points = []
				for _ in range(3):
					points.append([reader.take("ffffBB") for _ in range(reader.take("B"))])
				if reader.offset != len(body):
					raise ValueError("MODEL length mismatch")
				models[model] = (name, points)
			elif kind == OUTFIT:
				outfit, name = reader.take("I"), reader.string()
				ids = reader.take("IIII")
				late += [f"outfit {name} sprite {i}" for i in ids if i and i not in sprites]
				outfits[outfit] = (name, ids)
			elif kind == SWIZZLE:
				swizzle, name = reader.take("H"), reader.string()
				swizzles[swizzle] = (name, reader.take("f" * 16))
			elif kind == SHIP_LOOK:
				ship, model = reader.take("II")
				flares = [reader.take("IH") for _ in range(reader.take("B"))]
				hardpoints = [reader.take("ffBIf") for _ in range(reader.take("B"))]
				given, model_name, government = reader.string(), reader.string(), reader.string()
				if reader.offset != len(body):
					raise ValueError("SHIP_LOOK length mismatch")
				if model_name and government:
					named += 1
				late += [f"ship {ship} model {model}"] if model not in models else []
				late += [f"ship {ship} outfit {o}" for o, _ in flares if o not in outfits]
				late += [f"ship {ship} hardpoint outfit {h[3]}" for h in hardpoints if h[3] and h[3] not in outfits]
				looks[ship] = (model, flares, hardpoints)
			elif kind == SNAPSHOT:
				snapshot = Snapshot(body)
				values = (snapshot.target_shields, snapshot.target_hull)
				if not all(0.0 <= v <= 1.0 for v in values) or (not snapshot.target and any(values)):
					bad_target += 1
				if snapshot.target and snapshot.target_hull > 0:
					targeted += 1
				if snapshot.tick % 3 == 0:
					sizes.append(len(body) + 5)
				for o in snapshot.objects:
					kinds.add(o[1])
					if o[1] == SHIP:
						if o[0] not in looks:
							late.append(f"snapshot ship {o[0]} before its look")
						if o[10] and o[10] not in swizzles:
							late.append(f"snapshot swizzle {o[10]}")
						if o[10]:
							swizzled.add(o[0])
						if o[0] == snapshot.flagship and o[11] & 1:
							thrusting += 1
					elif o[1] == EFFECT:
						effects += 1
						if o[8] > 0:
							animated += 1
	except EOFError:
		pass
	except (OSError, ValueError, struct.error) as error:
		result(False, f"view stopped: {error!r}\n" + server.output()[-2000:])
	finally:
		if record:
			record.close()
		status = server.wait()
		server.close()
	result(not late, f"view: every model, outfit, sprite, and swizzle is declared before use ({late[:3]})")
	flared = [o for o in outfits.values() if o[1][0]]
	armed = [h for look in looks.values() for h in look[2] if h[3] and outfits[h[3]][1][3]]
	result(models and flared and armed and any(m[1][0] for m in models.values()),
		f"view: {len(looks)} ship looks over {len(models)} models, {len(flared)} flare outfits,"
		f" {len(armed)} hardpoints with a sprite")
	result(swizzled and all(len(m[1]) == 16 for m in swizzles.values()),
		f"view: {len(swizzled)} ships drawn with one of {len(swizzles)} swizzles")
	result(thrusting > 0, f"view: the flagship's thrust flag was set in {thrusting} snapshots")
	result(effects > 0 and 5 in kinds, f"view: {effects} effect and some projectile entries in the fight")
	result(animated > effects // 10, f"view: effects animate ({animated} of {effects} past frame 0)")
	result(named > 0 and named >= len(looks),
		f"view: every ship look names its type and government ({named} looks)")
	result(bad_target == 0 and targeted > 0, f"view: target shields and hull stay 0 to 1, and 0 with no target "
		f"({bad_target} bad, {targeted} snapshots with a live target)")
	result(status == 0, f"view: server mode exits 0 when the script ends (exit {status})")
	if sizes:
		ordered = sorted(sizes)
		print(f"view: server mode's snapshot bytes, every third tick: median {ordered[len(ordered) // 2]},"
			f" 95th percentile {ordered[len(ordered) * 95 // 100]}, largest {ordered[-1]}", flush=True)


def scenario_no_token():
	server = Server("", env_token=False)
	try:
		status = server.wait(60)
		result(status == 1 and "needs ES_SERVER_TOKEN" in server.output(),
			f"--server-port without ES_SERVER_TOKEN exits 1 (exit {status})")
	finally:
		server.close()


scenario_stream()
scenario_view()
scenario_disconnect()
refused("a wrong token is refused",
	lambda sock, token: handshake(sock, "x" * 32), "wrong token")
refused("a wrong protocol version is refused",
	lambda sock, token: handshake(sock, token, version=VERSION + 1), "protocol version")
refused("a message before AUTH is refused",
	lambda sock, token: (read_frame(sock), sock.sendall(frame(PING, struct.pack("<I", 1)))), "before AUTH")
refused("an oversized frame is refused",
	lambda sock, token: (read_frame(sock), sock.sendall(struct.pack("<I", 100000))), "bad frame length")
refused("a malformed frame just before the controller closes is refused",
	lambda sock, token: (read_frame(sock), sock.sendall(frame(AUTH, b"\x01")), sock.shutdown(socket.SHUT_WR)),
	"malformed AUTH")
refused("a connection closed in the middle of a frame is refused",
	lambda sock, token: (handshake(sock, token), read_frame(sock), sock.sendall(b"\x09\x00\x00"),
		sock.shutdown(socket.SHUT_WR)), "in the middle of a message")
refused("a malformed AUTH is refused",
	lambda sock, token: (read_frame(sock), sock.sendall(frame(AUTH, b"\x01"))), "malformed AUTH")
refused("an unknown message type is refused after AUTH",
	lambda sock, token: (handshake(sock, token), read_frame(sock), sock.sendall(frame(0x55))), "unexpected message")
refused("a COMMAND holding a reserved key bit is refused",
	lambda sock, token: (handshake(sock, token), read_frame(sock), sock.sendall(command(1 << 40))), "reserved key bits")
refused("a COMMAND holding AMMO is refused",
	lambda sock, token: (handshake(sock, token), read_frame(sock), sock.sendall(command(BIT["AMMO"]))),
	"reserved key bits")
refused("a COMMAND holding SCAN is refused",
	lambda sock, token: (handshake(sock, token), read_frame(sock), sock.sendall(command(BIT["SCAN"]))),
	"reserved key bits")
refused("a COMMAND holding HAIL is refused",
	lambda sock, token: (handshake(sock, token), read_frame(sock), sock.sendall(command(BIT["HAIL"]))),
	"reserved key bits")
refused("a COMMAND with a non-finite aim point is refused",
	lambda sock, token: (handshake(sock, token), read_frame(sock),
		sock.sendall(command(0, (float("nan"), 0.0)))), "aim point")
refused("a malformed COMMAND is refused",
	lambda sock, token: (handshake(sock, token), read_frame(sock), sock.sendall(frame(COMMAND, b"\x01"))),
	"malformed COMMAND")
refused("a malformed PLOT is refused",
	lambda sock, token: (handshake(sock, token), read_frame(sock), sock.sendall(frame(PLOT, b"\x01"))),
	"malformed PLOT")
refused("a DEPART with request 0 is refused",
	lambda sock, token: (handshake(sock, token), read_frame(sock), sock.sendall(depart(0, False))),
	"request 0")
refused("a TRADE with request 0 is refused",
	lambda sock, token: (handshake(sock, token), read_frame(sock), sock.sendall(trade(0, 0, 1))),
	"request 0")
refused("a malformed TRADE is refused",
	lambda sock, token: (handshake(sock, token), read_frame(sock), sock.sendall(frame(TRADE, b"\x01"))),
	"malformed TRADE")
refused("a DEPART with an unknown mode is refused",
	lambda sock, token: (handshake(sock, token), read_frame(sock),
		sock.sendall(frame(DEPART, struct.pack("<IB", 1, 7) + string("")))), "unknown mode")
scenario_helm()
scenario_departure_warnings()
scenario_forced_launch()
scenario_turret_aim()
scenario_planet()
scenario_planet_conversation()
scenario_port_restores()
scenario_flight_commands()
scenario_jump(True)
scenario_jump(False)
scenario_jump(True, shifted=True)
scenario_destroyed_flagship()
scenario_alerts("alerts-attack.txt", 3,
	[(1, "a hostile ship targets the flagship"), (2, "the flagship is damaged")])
scenario_alerts("alerts-scan.txt", 4, [(4, "another ship scans the flagship")])
scenario_alerts("alerts-quiet.txt", 8, [], save="Quiet Pilot.txt")
scenario_timeout()
scenario_no_token()
sys.exit(1 if FAILED else 0)
