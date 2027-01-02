/* Protocol.cpp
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

#include "Protocol.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

using namespace std;

namespace {
	template<class T>
	void Append(string &bytes, T value)
	{
		for(size_t i = 0; i < sizeof(T); ++i)
			bytes.push_back(static_cast<char>((value >> (8 * i)) & 0xFF));
	}
}



Protocol::Writer::Writer(Type type)
{
	// Room for the length, filled in by Finish().
	bytes.assign(4, '\0');
	bytes.push_back(static_cast<char>(type));
}



Protocol::Writer &Protocol::Writer::U8(uint8_t value)
{
	bytes.push_back(static_cast<char>(value));
	return *this;
}



Protocol::Writer &Protocol::Writer::U16(uint16_t value)
{
	Append(bytes, value);
	return *this;
}



Protocol::Writer &Protocol::Writer::U32(uint32_t value)
{
	Append(bytes, value);
	return *this;
}



Protocol::Writer &Protocol::Writer::U64(uint64_t value)
{
	Append(bytes, value);
	return *this;
}



Protocol::Writer &Protocol::Writer::F32(float value)
{
	static_assert(sizeof(float) == sizeof(uint32_t) && numeric_limits<float>::is_iec559);
	uint32_t bits = 0;
	memcpy(&bits, &value, sizeof(bits));
	return U32(bits);
}



Protocol::Writer &Protocol::Writer::Str(const string &value)
{
	size_t length = min<size_t>(value.size(), numeric_limits<uint16_t>::max());
	// Never cut a UTF-8 character in half: back up past continuation bytes.
	if(length < value.size())
		while(length && (static_cast<unsigned char>(value[length]) & 0xC0) == 0x80)
			--length;
	U16(static_cast<uint16_t>(length));
	bytes.append(value, 0, length);
	return *this;
}



Protocol::Writer &Protocol::Writer::Raw(const string &value)
{
	bytes += value;
	return *this;
}



string Protocol::Writer::Payload() const
{
	return bytes.substr(5);
}



string Protocol::Writer::Finish() const
{
	string frame = bytes;
	const uint32_t length = static_cast<uint32_t>(frame.size() - 4);
	for(size_t i = 0; i < 4; ++i)
		frame[i] = static_cast<char>((length >> (8 * i)) & 0xFF);
	return frame;
}



Protocol::Reader::Reader(const string &body)
	: body(body)
{
}



bool Protocol::Reader::Take(void *out, size_t count)
{
	if(body.size() - offset < count)
		return false;
	memcpy(out, body.data() + offset, count);
	offset += count;
	return true;
}



bool Protocol::Reader::U8(uint8_t &value)
{
	return Take(&value, 1);
}



bool Protocol::Reader::U16(uint16_t &value)
{
	unsigned char raw[2];
	if(!Take(raw, sizeof(raw)))
		return false;
	value = static_cast<uint16_t>(raw[0] | (raw[1] << 8));
	return true;
}



bool Protocol::Reader::U32(uint32_t &value)
{
	unsigned char raw[4];
	if(!Take(raw, sizeof(raw)))
		return false;
	value = 0;
	for(int i = 3; i >= 0; --i)
		value = (value << 8) | raw[i];
	return true;
}



bool Protocol::Reader::U64(uint64_t &value)
{
	unsigned char raw[8];
	if(!Take(raw, sizeof(raw)))
		return false;
	value = 0;
	for(int i = 7; i >= 0; --i)
		value = (value << 8) | raw[i];
	return true;
}



bool Protocol::Reader::F32(float &value)
{
	uint32_t bits = 0;
	if(!U32(bits))
		return false;
	memcpy(&value, &bits, sizeof(value));
	return true;
}



bool Protocol::Reader::Str(string &value, size_t maxLength)
{
	uint16_t length = 0;
	if(!U16(length) || length > maxLength || body.size() - offset < length)
		return false;
	value.assign(body, offset, length);
	offset += length;
	return true;
}



bool Protocol::Reader::AtEnd() const
{
	return offset == body.size();
}



Protocol::FrameDecoder::FrameDecoder(size_t maxFrame)
	: maxFrame(maxFrame)
{
}



void Protocol::FrameDecoder::Append(const char *data, size_t size)
{
	if(failed)
		return;
	// Drop what's been consumed before the buffer grows.
	if(offset)
	{
		buffer.erase(0, offset);
		offset = 0;
	}
	buffer.append(data, size);
}



Protocol::FrameDecoder::Result Protocol::FrameDecoder::Next(uint8_t &type, string &body, string &error)
{
	if(failed)
	{
		error = failure;
		return Result::ERROR;
	}
	if(buffer.size() - offset < 4)
		return Result::NONE;
	uint32_t length = 0;
	for(int i = 3; i >= 0; --i)
		length = (length << 8) | static_cast<unsigned char>(buffer[offset + i]);
	if(length < 1 || length > maxFrame - 4)
	{
		failed = true;
		failure = "bad frame length " + to_string(length);
		error = failure;
		return Result::ERROR;
	}
	if(buffer.size() - offset - 4 < length)
		return Result::NONE;
	type = static_cast<uint8_t>(buffer[offset + 4]);
	body.assign(buffer, offset + 5, length - 1);
	offset += 4 + length;
	return Result::FRAME;
}



size_t Protocol::FrameDecoder::Pending() const
{
	return buffer.size() - offset;
}



bool Protocol::ParseAuth(const string &body, Auth &auth, string &error)
{
	Reader reader(body);
	if(!reader.U16(auth.version) || !reader.Str(auth.token, MAX_TOKEN) || !reader.U8(auth.interval)
			|| !reader.AtEnd())
	{
		error = "malformed AUTH";
		return false;
	}
	if(auth.token.size() < MIN_TOKEN)
	{
		error = "AUTH token too short";
		return false;
	}
	if(auth.interval < 1 || auth.interval > 60)
	{
		error = "AUTH interval out of range";
		return false;
	}
	return true;
}



bool Protocol::ParsePing(const string &body, uint32_t &nonce, string &error)
{
	Reader reader(body);
	if(!reader.U32(nonce) || !reader.AtEnd())
	{
		error = "malformed PING";
		return false;
	}
	return true;
}



bool Protocol::ParsePlot(const string &body, Plot &plot, string &error)
{
	Reader reader(body);
	if(!reader.U16(plot.system) || !reader.Str(plot.planet, MAX_PLANET_NAME) || !reader.AtEnd())
	{
		error = "malformed PLOT";
		return false;
	}
	if(plot.system == NO_SYSTEM && !plot.planet.empty())
	{
		error = "PLOT names a planet with no system";
		return false;
	}
	return true;
}



bool Protocol::ParseDepart(const string &body, Depart &depart, string &error)
{
	Reader reader(body);
	uint8_t mode = 0;
	if(!reader.U32(depart.request) || !reader.U8(mode) || !reader.Str(depart.accepted, MAX_DEPART_TEXT)
			|| !reader.AtEnd())
	{
		error = "malformed DEPART";
		return false;
	}
	if(mode > static_cast<uint8_t>(DepartMode::TAKE_OFF))
	{
		error = "DEPART has an unknown mode";
		return false;
	}
	if(!depart.request)
	{
		error = "DEPART request 0 is reserved";
		return false;
	}
	depart.mode = static_cast<DepartMode>(mode);
	return true;
}



bool Protocol::ParseTrade(const string &body, Trade &trade, string &error)
{
	Reader reader(body);
	uint32_t amount = 0;
	if(!reader.U32(trade.request) || !reader.U8(trade.commodity) || !reader.U32(amount) || !reader.AtEnd())
	{
		error = "malformed TRADE";
		return false;
	}
	if(!trade.request)
	{
		error = "TRADE request 0 is reserved";
		return false;
	}
	trade.amount = static_cast<int32_t>(amount);
	return true;
}



bool Protocol::ParseCommand(const string &body, uint64_t validBits, Input &input, string &error)
{
	Reader reader(body);
	uint8_t flags = 0;
	if(!reader.U64(input.held) || !reader.U8(flags) || !reader.F32(input.aimX) || !reader.F32(input.aimY)
			|| !reader.AtEnd())
	{
		error = "malformed COMMAND";
		return false;
	}
	if(input.held & ~validBits)
	{
		error = "COMMAND holds reserved key bits";
		return false;
	}
	if(flags & ~1)
	{
		error = "COMMAND has reserved flags";
		return false;
	}
	input.hasAim = flags & 1;
	if(!isfinite(input.aimX) || !isfinite(input.aimY) || fabs(input.aimX) > 1e9f || fabs(input.aimY) > 1e9f)
	{
		error = "COMMAND aim point out of range";
		return false;
	}
	return true;
}



bool Protocol::TokensMatch(const string &a, const string &b)
{
	// Always walk the longer length, so timing doesn't reveal where they differ.
	const size_t length = max(a.size(), b.size());
	unsigned char difference = a.size() != b.size();
	for(size_t i = 0; i < length; ++i)
	{
		const unsigned char x = i < a.size() ? a[i] : 0;
		const unsigned char y = i < b.size() ? b[i] : 0;
		difference |= x ^ y;
	}
	return !difference;
}



#ifdef ES_SERVER_PROTOCOL_DEBUG
string Protocol::Describe(uint8_t type, const string &body)
{
	Reader reader(body);
	string text;
	auto field = [&text](const string &name, const string &value) {
		text += " " + name + "=" + value;
	};
	switch(static_cast<Type>(type))
	{
		case Type::HELLO:
		{
			uint32_t magic = 0;
			uint16_t version = 0;
			string build;
			if(reader.U32(magic) && reader.U16(version) && reader.Str(build, 65535))
			{
				field("version", to_string(version));
				field("build", build);
			}
			return "HELLO" + text;
		}
		case Type::AUTH:
		{
			Auth auth;
			string error;
			if(ParseAuth(body, auth, error))
			{
				field("version", to_string(auth.version));
				field("token", "<redacted>");
				field("interval", to_string(auth.interval));
			}
			else
				field("error", error);
			return "AUTH" + text;
		}
		case Type::READY:
		{
			uint64_t tick = 0;
			if(reader.U64(tick))
				field("tick", to_string(tick));
			return "READY" + text;
		}
		case Type::PING:
		case Type::PONG:
		{
			uint32_t nonce = 0;
			uint64_t tick = 0;
			if(reader.U32(nonce))
				field("nonce", to_string(nonce));
			if(reader.U64(tick))
				field("tick", to_string(tick));
			return (static_cast<Type>(type) == Type::PING ? "PING" : "PONG") + text;
		}
		case Type::COMMAND:
		{
			uint64_t held = 0;
			uint8_t flags = 0;
			float x = 0.f;
			float y = 0.f;
			if(reader.U64(held) && reader.U8(flags) && reader.F32(x) && reader.F32(y))
			{
				char buffer[96];
				snprintf(buffer, sizeof(buffer), "held=0x%llx aim=%s%g,%g", static_cast<unsigned long long>(held),
					flags & 1 ? "" : "none:", x, y);
				text += string(" ") + buffer;
			}
			return "COMMAND" + text;
		}
		case Type::PLOT:
		{
			Plot plot;
			string error;
			if(ParsePlot(body, plot, error))
			{
				field("system", to_string(plot.system));
				field("planet", plot.planet);
			}
			else
				field("error", error);
			return "PLOT" + text;
		}
		case Type::DEPART:
		{
			Depart depart;
			string error;
			if(ParseDepart(body, depart, error))
			{
				field("request", to_string(depart.request));
				field("mode", to_string(static_cast<int>(depart.mode)));
			}
			else
				field("error", error);
			return "DEPART" + text;
		}
		case Type::TRADE:
		{
			Trade trade;
			string error;
			if(ParseTrade(body, trade, error))
			{
				field("request", to_string(trade.request));
				field("commodity", to_string(trade.commodity));
				field("amount", to_string(trade.amount));
			}
			else
				field("error", error);
			return "TRADE" + text;
		}
		case Type::TRADED:
		{
			uint32_t request = 0;
			uint8_t status = 0;
			uint32_t amount = 0;
			string message;
			if(reader.U32(request) && reader.U8(status) && reader.U32(amount) && reader.Str(message, 65535))
			{
				field("request", to_string(request));
				field("status", to_string(status));
				field("amount", to_string(static_cast<int32_t>(amount)));
				field("text", message);
			}
			return "TRADED" + text;
		}
		case Type::PLANET:
		{
			string name;
			if(reader.Str(name, 65535))
				field("planet", name);
			return "PLANET" + text;
		}
		case Type::DEPARTURE:
		{
			uint32_t request = 0;
			uint8_t status = 0;
			string message;
			if(reader.U32(request) && reader.U8(status) && reader.Str(message, 65535))
			{
				field("request", to_string(request));
				field("status", to_string(status));
				field("text", message);
			}
			return "DEPARTURE" + text;
		}
		case Type::GALAXY:
		case Type::ROUTE:
		{
			uint16_t count = 0;
			if(reader.U16(count))
				field("count", to_string(count));
			return (static_cast<Type>(type) == Type::GALAXY ? "GALAXY" : "ROUTE") + text
				+ " bytes=" + to_string(body.size());
		}
		case Type::SPRITE:
		{
			uint32_t id = 0;
			string name;
			if(reader.U32(id) && reader.Str(name, 65535))
			{
				field("sprite", to_string(id));
				field("name", name);
			}
			return "SPRITE" + text;
		}
		case Type::SYSTEM:
		{
			string name;
			if(reader.Str(name, 65535))
				field("name", name);
			return "SYSTEM" + text;
		}
		case Type::SNAPSHOT:
		{
			uint64_t tick = 0;
			uint8_t flags = 0;
			uint8_t alerts = 0;
			string planet;
			if(reader.U64(tick) && reader.U8(flags) && reader.U8(alerts) && reader.Str(planet, 65535))
			{
				field("tick", to_string(tick));
				field("flags", to_string(flags));
				field("alerts", to_string(alerts));
				field("planet", planet);
			}
			return "SNAPSHOT" + text + " bytes=" + to_string(body.size());
		}
		case Type::ERROR:
		{
			string message;
			if(reader.Str(message, 65535))
				field("message", message);
			return "ERROR" + text;
		}
	}
	return "UNKNOWN type=" + to_string(type) + " bytes=" + to_string(body.size());
}
#endif
