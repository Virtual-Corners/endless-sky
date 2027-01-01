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
VERSION = 1
MAGIC = 0x56535345
HELLO, AUTH, READY, PING, PONG, SPRITE, SNAPSHOT, SYSTEM, ERROR = 1, 2, 3, 0x10, 0x11, 0x20, 0x21, 0x22, 0x7F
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


class Server:
    def __init__(self, token, extra=(), env_token=True):
        self.port = free_port()
        self.config = tempfile.mkdtemp()
        shutil.copytree(CONFIG_TEMPLATE, self.config, dirs_exist_ok=True)
        with open(os.path.join(self.config, "recent.txt"), "w") as f:
            f.write(os.path.join(self.config, "saves", "Server Pilot.txt") + "\n")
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
             "--server-manifest", MANIFEST, "--server-port", str(self.port), *extra],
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

        # A second controller is turned away while the first is attached.
        extra = socket.create_connection(("127.0.0.1", server.port), timeout=5)
        try:
            second = extra.recv(1)
            result(second == b"", "a second connection is closed at once")
        except (ConnectionResetError, socket.timeout) as error:
            result(isinstance(error, ConnectionResetError), "a second connection is closed at once")
        extra.close()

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
                    tick, flags = reader.take("Q"), reader.take("B")
                    planet = reader.string()
                    flagship, target = reader.take("I"), reader.take("I")
                    stats = reader.take("fffff")
                    count = reader.take("H")
                    objects = [reader.take("IBIfffff") for _ in range(count)]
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


def scenario_no_token():
    server = Server("", env_token=False)
    try:
        status = server.wait(60)
        result(status == 1 and "needs ES_SERVER_TOKEN" in server.output(),
            f"--server-port without ES_SERVER_TOKEN exits 1 (exit {status})")
    finally:
        server.close()


scenario_stream()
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
scenario_timeout()
scenario_no_token()
sys.exit(1 if FAILED else 0)
