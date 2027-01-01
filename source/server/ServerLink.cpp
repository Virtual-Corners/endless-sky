/* ServerLink.cpp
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

#include "ServerLink.h"

#include "../Logger.h"
#include "ServerBuildId.h"

#include <vector>

#ifndef _WIN32
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/tcp.h>
#include <unistd.h>
#endif

using namespace std;

namespace {
	// A controller that stops reading for this much pending output is stuck.
	constexpr size_t MAX_OUTGOING = 16 << 20;
	// The controller must authenticate this soon after connecting.
	constexpr chrono::seconds AUTH_TIMEOUT(5);


	void LogFrame([[maybe_unused]] bool debug, [[maybe_unused]] const char *direction,
		[[maybe_unused]] const string &frame)
	{
#ifdef ES_SERVER_PROTOCOL_DEBUG
		if(debug && frame.size() >= 5)
			Logger::Log(string("protocol ") + direction + " " + Protocol::Describe(static_cast<uint8_t>(frame[4]),
				frame.substr(5)), Logger::Level::INFO);
#endif
	}
}



#ifdef _WIN32
// Server mode runs on Linux. The Windows build compiles, but has no socket.
ServerLink::~ServerLink() = default;
bool ServerLink::Listen(uint16_t, string &error)
{
	error = "the server-mode socket isn't supported on Windows";
	return false;
}
ServerLink::Status ServerLink::Connect(chrono::seconds, const string &, uint64_t, string &error)
{
	error = "the server-mode socket isn't supported on Windows";
	return Status::PROTOCOL_ERROR;
}
ServerLink::Status ServerLink::Poll(uint64_t, string &) { return Status::CLOSED; }
ServerLink::Status ServerLink::SendState(uint64_t, const PlayerInfo &, const Engine &, string &)
{
	return Status::CLOSED;
}
void ServerLink::Fail(const string &) {}
void ServerLink::SetDebug(bool) {}
ServerLink::Status ServerLink::Handle(uint8_t, const string &, uint64_t, string &) { return Status::CLOSED; }
ServerLink::Status ServerLink::Read(string &) { return Status::CLOSED; }
ServerLink::Status ServerLink::Send(const string &, string &) { return Status::CLOSED; }
ServerLink::Status ServerLink::Flush(string &) { return Status::CLOSED; }
void ServerLink::RefuseExtraConnections() {}
void ServerLink::Close() {}
#else



ServerLink::~ServerLink()
{
	Close();
	if(listener >= 0)
		close(listener);
}



bool ServerLink::Listen(uint16_t port, string &error)
{
	listener = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if(listener < 0)
	{
		error = "can't create a socket";
		return false;
	}
	const int yes = 1;
	setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
	sockaddr_in address{};
	address.sin_family = AF_INET;
	address.sin_port = htons(port);
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if(bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof(address)) < 0)
	{
		error = "can't listen on 127.0.0.1:" + to_string(port) + " (port in use?)";
		return false;
	}
	if(listen(listener, 4) < 0)
	{
		error = "can't listen on 127.0.0.1:" + to_string(port);
		return false;
	}
	return true;
}



ServerLink::Status ServerLink::Connect(chrono::seconds timeout, const string &expected, uint64_t tick,
	string &error)
{
	token = expected;
	const auto deadline = chrono::steady_clock::now() + timeout;
	while(controller < 0)
	{
		const auto left = chrono::duration_cast<chrono::milliseconds>(deadline - chrono::steady_clock::now());
		if(left.count() <= 0)
		{
			error = "no controller connected within " + to_string(timeout.count()) + " s";
			return Status::PROTOCOL_ERROR;
		}
		pollfd waiting{listener, POLLIN, 0};
		if(poll(&waiting, 1, static_cast<int>(min<int64_t>(left.count(), 1000))) > 0)
			controller = accept4(listener, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
	}
	const int yes = 1;
	setsockopt(controller, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));

	Status status = Send(Protocol::Writer(Protocol::Type::HELLO)
		.U32(Protocol::MAGIC).U16(Protocol::VERSION).Str(ServerBuildId()).Finish(), error);
	// Send HELLO now: the controller waits for it before it authenticates.
	if(status == Status::OK)
		status = Flush(error);
	const auto authDeadline = chrono::steady_clock::now() + AUTH_TIMEOUT;
	while(status == Status::OK && !authenticated)
	{
		const auto left = chrono::duration_cast<chrono::milliseconds>(authDeadline - chrono::steady_clock::now());
		if(left.count() <= 0)
		{
			error = "the controller didn't authenticate within " + to_string(AUTH_TIMEOUT.count()) + " s";
			return Status::PROTOCOL_ERROR;
		}
		pollfd waiting{controller, POLLIN, 0};
		poll(&waiting, 1, static_cast<int>(left.count()));
		status = Poll(tick, error);
	}
	return status;
}



ServerLink::Status ServerLink::Poll(uint64_t tick, string &error)
{
	RefuseExtraConnections();
	Status status = Read(error);
	uint8_t type = 0;
	string body;
	while(status == Status::OK)
	{
		const Protocol::FrameDecoder::Result result = decoder.Next(type, body, error);
		if(result == Protocol::FrameDecoder::Result::NONE)
			break;
		if(result == Protocol::FrameDecoder::Result::ERROR)
			return Status::PROTOCOL_ERROR;
		if(debug)
		{
			string frame(5, '\0');
			frame[4] = static_cast<char>(type);
			LogFrame(debug, "<-", frame + body);
		}
		status = Handle(type, body, tick, error);
	}
	if(status == Status::OK)
		status = Flush(error);
	return status;
}



ServerLink::Status ServerLink::Handle(uint8_t type, const string &body, uint64_t tick, string &error)
{
	if(!authenticated && type != static_cast<uint8_t>(Protocol::Type::AUTH))
	{
		error = "a message before AUTH";
		return Status::PROTOCOL_ERROR;
	}
	switch(static_cast<Protocol::Type>(type))
	{
		case Protocol::Type::AUTH:
		{
			if(authenticated)
			{
				error = "a second AUTH";
				return Status::PROTOCOL_ERROR;
			}
			Protocol::Auth auth;
			if(!Protocol::ParseAuth(body, auth, error))
				return Status::PROTOCOL_ERROR;
			if(auth.version != Protocol::VERSION)
			{
				error = "protocol version " + to_string(auth.version) + " (this server speaks "
					+ to_string(Protocol::VERSION) + ")";
				return Status::PROTOCOL_ERROR;
			}
			if(!Protocol::TokensMatch(auth.token, token))
			{
				error = "wrong token";
				return Status::PROTOCOL_ERROR;
			}
			authenticated = true;
			interval = auth.interval;
			return Send(Protocol::Writer(Protocol::Type::READY).U64(tick).Finish(), error);
		}
		case Protocol::Type::PING:
		{
			uint32_t nonce = 0;
			if(!Protocol::ParsePing(body, nonce, error))
				return Status::PROTOCOL_ERROR;
			return Send(Protocol::Writer(Protocol::Type::PONG).U32(nonce).U64(tick).Finish(), error);
		}
		default:
			error = "unexpected message type " + to_string(type);
			return Status::PROTOCOL_ERROR;
	}
}



ServerLink::Status ServerLink::SendState(uint64_t tick, const PlayerInfo &player, const Engine &engine, string &error)
{
	if(controller < 0)
		return Status::CLOSED;
	if(tick % interval == 0)
	{
		vector<string> frames;
		state.Write(tick, player, engine, frames);
		for(const string &frame : frames)
		{
			const Status status = Send(frame, error);
			if(status != Status::OK)
				return status;
		}
	}
	return Flush(error);
}



void ServerLink::Fail(const string &message)
{
	if(controller < 0)
		return;
	string ignored;
	// The message never contains the token: it's built from fixed text.
	if(Send(Protocol::Writer(Protocol::Type::ERROR).Str(message).Finish(), ignored) == Status::OK)
	{
		// One short, blocking attempt to deliver it.
		int flags = fcntl(controller, F_GETFL);
		fcntl(controller, F_SETFL, flags & ~O_NONBLOCK);
		timeval limit{1, 0};
		setsockopt(controller, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
		Flush(ignored);
	}
	Close();
}



void ServerLink::SetDebug(bool enabled)
{
	debug = enabled;
}



ServerLink::Status ServerLink::Read(string &error)
{
	char buffer[4096];
	while(true)
	{
		const ssize_t count = recv(controller, buffer, sizeof(buffer), 0);
		if(count > 0)
		{
			decoder.Append(buffer, static_cast<size_t>(count));
			continue;
		}
		if(count == 0)
			return Status::CLOSED;
		if(errno == EAGAIN || errno == EWOULDBLOCK)
			return Status::OK;
		if(errno == EINTR)
			continue;
		error = "the connection failed";
		return Status::CLOSED;
	}
}



ServerLink::Status ServerLink::Send(const string &frame, string &error)
{
	LogFrame(debug, "->", frame);
	outgoing += frame;
	if(outgoing.size() > MAX_OUTGOING)
	{
		error = "the controller isn't reading";
		return Status::PROTOCOL_ERROR;
	}
	return Status::OK;
}



ServerLink::Status ServerLink::Flush(string &error)
{
	size_t sent = 0;
	while(sent < outgoing.size())
	{
		const ssize_t count = ::send(controller, outgoing.data() + sent, outgoing.size() - sent, MSG_NOSIGNAL);
		if(count > 0)
			sent += static_cast<size_t>(count);
		else if(count < 0 && errno == EINTR)
			continue;
		else if(count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
			break;
		else
		{
			error = "the connection failed";
			outgoing.clear();
			return Status::CLOSED;
		}
	}
	outgoing.erase(0, sent);
	return Status::OK;
}



void ServerLink::RefuseExtraConnections()
{
	while(true)
	{
		const int extra = accept4(listener, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
		if(extra < 0)
			return;
		close(extra);
	}
}



void ServerLink::Close()
{
	if(controller >= 0)
		close(controller);
	controller = -1;
	outgoing.clear();
}
#endif
