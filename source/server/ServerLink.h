/* ServerLink.h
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

#include "Protocol.h"
#include "ServerState.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>

class Engine;
class PlayerInfo;



// Server mode's connection to its one controller, over loopback TCP (see
// docs/server-protocol.md). Sockets are non-blocking; nothing here waits
// longer than the timeouts it's given.
class ServerLink {
public:
	enum class Status {
		OK,
		// The controller closed the connection.
		CLOSED,
		// The controller broke the protocol, or timed out during the handshake.
		PROTOCOL_ERROR,
	};


public:
	ServerLink() = default;
	ServerLink(const ServerLink &) = delete;
	ServerLink &operator=(const ServerLink &) = delete;
	~ServerLink();

	// Listen on 127.0.0.1 only.
	bool Listen(uint16_t port, std::string &error);
	// Wait for the controller to connect and authenticate with this token. A
	// connection that closes before sending anything is dropped, and waiting
	// goes on. Returns CLOSED if stopRequested() turns true while waiting.
	Status Connect(std::chrono::seconds timeout, const std::string &token, uint64_t tick,
		const std::function<bool()> &stopRequested, std::string &error);
	// Handle everything the controller has sent, and (once authenticated) refuse
	// extra connections.
	Status Poll(uint64_t tick, std::string &error);
	// Send this tick's state if it's due, and flush what's pending.
	Status SendState(uint64_t tick, const PlayerInfo &player, const Engine &engine, std::string &error);
	// Send an ERROR message (best effort) and close the connection.
	void Fail(const std::string &message);
	// Print every message as text (development builds only).
	void SetDebug(bool debug);


private:
	Status Handle(uint8_t type, const std::string &body, uint64_t tick, std::string &error);
	Status Send(const std::string &frame, std::string &error);
	Status Flush(std::string &error);
	void RefuseExtraConnections();
	void Close();


private:
	int listener = -1;
	int controller = -1;
	bool authenticated = false;
	bool debug = false;
	int interval = 1;
	std::string token;
	std::string outgoing;
	Protocol::FrameDecoder decoder{Protocol::MAX_CONTROLLER_FRAME};
	ServerState state;
};
