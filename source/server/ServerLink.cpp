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
#include "ServerInput.h"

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
	// Read at most this much per poll, so a peer that never stops writing can't
	// stall the simulation or grow the input buffer.
	constexpr size_t READ_BUDGET = 64 << 10;


	// Give up on delivering a final ERROR after this long.
	constexpr chrono::seconds FAIL_DEADLINE(1);

#ifndef _WIN32
	// Make a socket non-blocking and close-on-exec (portable: no accept4).
	bool Prepare(int socket)
	{
		const int flags = fcntl(socket, F_GETFL);
		return flags >= 0 && fcntl(socket, F_SETFL, flags | O_NONBLOCK) == 0
			&& fcntl(socket, F_SETFD, FD_CLOEXEC) == 0;
	}

#ifdef MSG_NOSIGNAL
	constexpr int SEND_FLAGS = MSG_NOSIGNAL;
#else
	// Server mode ignores SIGPIPE where there's no MSG_NOSIGNAL (macOS).
	constexpr int SEND_FLAGS = 0;
#endif
#endif

#ifdef ES_SERVER_PROTOCOL_DEBUG
	void LogFrame(bool debug, const char *direction, uint8_t type, const string &body)
	{
		if(debug)
			Logger::Log(string("protocol ") + direction + " " + Protocol::Describe(type, body), Logger::Level::INFO);
	}
#endif
}



#ifdef _WIN32
// Server mode runs on Linux. The Windows build compiles, but has no socket.
ServerLink::~ServerLink() = default;
bool ServerLink::Listen(uint16_t, string &error)
{
	error = "the server-mode socket isn't supported on Windows";
	return false;
}
ServerLink::Status ServerLink::Connect(chrono::seconds, const string &, uint64_t, const function<bool()> &,
	string &error)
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
ServerLink::Status ServerLink::Send(const string &, string &) { return Status::CLOSED; }
ServerLink::Status ServerLink::Flush(string &) { return Status::CLOSED; }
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
	listener = socket(AF_INET, SOCK_STREAM, 0);
	if(listener < 0 || !Prepare(listener))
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
	// ::bind, not std::bind: with `using namespace std`, libc++ picks std::bind.
	if(::bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof(address)) < 0)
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
	const function<bool()> &stopRequested, string &error)
{
	token = expected;
	const auto deadline = chrono::steady_clock::now() + timeout;
	while(true)
	{
		// Accept a connection, checking for a stop request at least every 200 ms.
		while(controller < 0)
		{
			const auto left = chrono::duration_cast<chrono::milliseconds>(deadline - chrono::steady_clock::now());
			if(stopRequested())
			{
				error = "stopped while waiting for a controller";
				return Status::CLOSED;
			}
			if(left.count() <= 0)
			{
				error = "no controller connected within " + to_string(timeout.count()) + " s";
				return Status::PROTOCOL_ERROR;
			}
			pollfd waiting{listener, POLLIN, 0};
			if(poll(&waiting, 1, static_cast<int>(min<int64_t>(left.count(), 200))) > 0)
			{
				controller = accept(listener, nullptr, nullptr);
				if(controller >= 0 && !Prepare(controller))
					Close();
				else if(controller < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR
						&& errno != ECONNABORTED)
				{
					// Out of descriptors, say: retrying would only spin.
					error = "can't accept a connection";
					return Status::PROTOCOL_ERROR;
				}
			}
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
			if(stopRequested())
			{
				error = "stopped while waiting for AUTH";
				return Status::CLOSED;
			}
			if(left.count() <= 0)
			{
				error = "the controller didn't authenticate within " + to_string(AUTH_TIMEOUT.count()) + " s";
				return Status::PROTOCOL_ERROR;
			}
			pollfd waiting{controller, POLLIN, 0};
			poll(&waiting, 1, static_cast<int>(min<int64_t>(left.count(), 200)));
			status = Poll(tick, error);
		}
		if(status == Status::CLOSED && authenticated)
			error = "the controller disconnected right after authenticating";
		if(status != Status::CLOSED || authenticated)
			return status;
		// A connection that closed cleanly before authenticating (a port probe,
		// say) broke no rule: drop it and wait for the controller again.
		Logger::Log("server: a connection closed before authenticating; still waiting for the controller.",
			Logger::Level::WARNING);
		Close();
		decoder = Protocol::FrameDecoder(Protocol::MAX_CONTROLLER_FRAME);
	}
}



ServerLink::Status ServerLink::Poll(uint64_t tick, string &error)
{
	// Read in chunks, handling complete frames after each one, so the input
	// buffer never holds much more than one frame and a bad length is caught
	// as soon as it arrives.
	char buffer[4096];
	size_t budget = READ_BUDGET;
	bool closed = false;
	while(budget && !closed)
	{
		const ssize_t count = recv(controller, buffer, min(sizeof(buffer), budget), 0);
		if(count > 0)
		{
			budget -= static_cast<size_t>(count);
			decoder.Append(buffer, static_cast<size_t>(count));
		}
		else if(count == 0)
			closed = true;
		else if(errno == EINTR)
			continue;
		else if(errno == EAGAIN || errno == EWOULDBLOCK)
			break;
		else
		{
			error = "the connection failed";
			return Status::CLOSED;
		}

		uint8_t type = 0;
		string body;
		while(true)
		{
			const Protocol::FrameDecoder::Result result = decoder.Next(type, body, error);
			if(result == Protocol::FrameDecoder::Result::NONE)
				break;
			if(result == Protocol::FrameDecoder::Result::ERROR)
				return Status::PROTOCOL_ERROR;
#ifdef ES_SERVER_PROTOCOL_DEBUG
			LogFrame(debug, "<-", type, body);
#endif
			const Status status = Handle(type, body, tick, error);
			if(status != Status::OK)
				return status;
		}
	}
	if(closed)
	{
		// Everything complete was handled above; a partial frame is an error.
		if(decoder.Pending())
		{
			error = "the connection closed in the middle of a message";
			return Status::PROTOCOL_ERROR;
		}
		return Status::CLOSED;
	}
	return Flush(error);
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
			// No other connection is ever accepted now, so stop listening: the
			// system refuses further connections without any work here.
			close(listener);
			listener = -1;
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
		case Protocol::Type::COMMAND:
		{
			Protocol::Input input;
			if(!Protocol::ParseCommand(body, ServerInput::VALID_BITS, input, error))
				return Status::PROTOCOL_ERROR;
			ServerInput::Set(input.held, input.hasAim, Point(input.aimX, input.aimY), ServerInput::Clock::now());
			return Status::OK;
		}
		case Protocol::Type::PLOT:
		{
			Protocol::Plot plot;
			if(!Protocol::ParsePlot(body, plot, error))
				return Status::PROTOCOL_ERROR;
			plots.push_back(std::move(plot));
			return Status::OK;
		}
		case Protocol::Type::DEPART:
		{
			Protocol::Depart depart;
			if(!Protocol::ParseDepart(body, depart, error))
				return Status::PROTOCOL_ERROR;
			departs.push_back(std::move(depart));
			return Status::OK;
		}
		case Protocol::Type::TRADE:
		{
			Protocol::Trade trade;
			if(!Protocol::ParseTrade(body, trade, error))
				return Status::PROTOCOL_ERROR;
			trades.push_back(trade);
			return Status::OK;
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
	state.Observe(player, engine);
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
		// Deliver it within one overall deadline, however the peer behaves.
		const auto deadline = chrono::steady_clock::now() + FAIL_DEADLINE;
		auto remaining = [&deadline]() {
			return static_cast<int>(max<int64_t>(0, chrono::duration_cast<chrono::milliseconds>(
				deadline - chrono::steady_clock::now()).count()));
		};
		while(!outgoing.empty() && remaining() > 0 && Flush(ignored) == Status::OK && !outgoing.empty())
		{
			pollfd writable{controller, POLLOUT, 0};
			poll(&writable, 1, remaining());
		}
		// Closing with unread input would reset the connection and could drop
		// the ERROR: end our side, then drain until the peer closes or time runs out.
		shutdown(controller, SHUT_WR);
		char buffer[4096];
		while(remaining() > 0)
		{
			pollfd readable{controller, POLLIN, 0};
			if(poll(&readable, 1, remaining()) <= 0)
				break;
			const ssize_t count = recv(controller, buffer, sizeof(buffer), 0);
			if(count == 0 || (count < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK))
				break;
		}
	}
	Close();
}



void ServerLink::SetDebug(bool enabled)
{
	debug = enabled;
}



ServerLink::Status ServerLink::Send(const string &frame, string &error)
{
#ifdef ES_SERVER_PROTOCOL_DEBUG
	if(frame.size() >= 5)
		LogFrame(debug, "->", static_cast<uint8_t>(frame[4]), frame.substr(5));
#endif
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
		const ssize_t count = ::send(controller, outgoing.data() + sent, outgoing.size() - sent, SEND_FLAGS);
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



void ServerLink::Close()
{
	if(controller >= 0)
		close(controller);
	controller = -1;
	outgoing.clear();
}
#endif



// These touch no socket: a reply waits in the outgoing buffer for the next flush.
vector<Protocol::Plot> ServerLink::TakePlots()
{
	vector<Protocol::Plot> taken;
	taken.swap(plots);
	return taken;
}



vector<Protocol::Depart> ServerLink::TakeDeparts()
{
	vector<Protocol::Depart> taken;
	taken.swap(departs);
	return taken;
}



vector<Protocol::Trade> ServerLink::TakeTrades()
{
	vector<Protocol::Trade> taken;
	taken.swap(trades);
	return taken;
}



const System *ServerLink::GalaxySystem(uint16_t index) const
{
	return state.GalaxySystem(index);
}



void ServerLink::SendDeparture(uint32_t request, Protocol::DepartureStatus status, const string &text)
{
	if(controller < 0)
		return;
	const string frame = Protocol::Writer(Protocol::Type::DEPARTURE).U32(request)
		.U8(static_cast<uint8_t>(status)).Str(text).Finish();
#ifdef ES_SERVER_PROTOCOL_DEBUG
	LogFrame(debug, "->", static_cast<uint8_t>(frame[4]), frame.substr(5));
#endif
	outgoing += frame;
}



void ServerLink::SendTraded(const Protocol::Traded &traded)
{
	if(controller < 0)
		return;
	const string frame = Protocol::Writer(Protocol::Type::TRADED).U32(traded.request)
		.U8(static_cast<uint8_t>(traded.status)).U32(static_cast<uint32_t>(traded.amount)).Str(traded.text).Finish();
#ifdef ES_SERVER_PROTOCOL_DEBUG
	LogFrame(debug, "->", static_cast<uint8_t>(frame[4]), frame.substr(5));
#endif
	outgoing += frame;
}



void ServerLink::SendPlanet(const string &payload)
{
	if(controller < 0)
		return;
	const string frame = Protocol::Writer(Protocol::Type::PLANET).Raw(payload).Finish();
#ifdef ES_SERVER_PROTOCOL_DEBUG
	LogFrame(debug, "->", static_cast<uint8_t>(frame[4]), frame.substr(5));
#endif
	outgoing += frame;
}
