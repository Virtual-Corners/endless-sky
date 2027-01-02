/* Protocol.h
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

#include <cstddef>
#include <cstdint>
#include <string>



// The server-mode socket protocol: framing, encoding, and parsing of the
// messages exchanged with the controller. See docs/server-protocol.md. Nothing
// here touches a socket, so the parser can be tested and fuzzed on its own.
namespace Protocol {
	// Any change to a message's layout or meaning bumps this.
	constexpr uint16_t VERSION = 7;
	constexpr uint32_t MAGIC = 0x56535345;
	// The longest frame the controller may send, length field included.
	constexpr size_t MAX_CONTROLLER_FRAME = 4096;
	constexpr size_t MIN_TOKEN = 16;
	constexpr size_t MAX_TOKEN = 256;

	enum class Type : uint8_t {
		HELLO = 0x01,
		AUTH = 0x02,
		READY = 0x03,
		PING = 0x10,
		PONG = 0x11,
		SPRITE = 0x20,
		SNAPSHOT = 0x21,
		SYSTEM = 0x22,
		MODEL = 0x23,
		OUTFIT = 0x24,
		SWIZZLE = 0x25,
		SHIP_LOOK = 0x26,
		GALAXY = 0x27,
		ROUTE = 0x28,
		DEPARTURE = 0x29,
		PLANET = 0x2A,
		TRADED = 0x2B,
		COMMAND = 0x30,
		PLOT = 0x31,
		DEPART = 0x32,
		TRADE = 0x33,
		ERROR = 0x7F,
	};


	// Builds one frame. All integers are little-endian.
	class Writer {
	public:
		explicit Writer(Type type);

		Writer &U8(uint8_t value);
		Writer &U16(uint16_t value);
		Writer &U32(uint32_t value);
		Writer &U64(uint64_t value);
		Writer &F32(float value);
		// A u16 byte length, then the bytes. Longer strings are cut to at most
		// 65535 bytes, at a UTF-8 character boundary.
		Writer &Str(const std::string &value);
		// Bytes already encoded, such as another writer's Payload().
		Writer &Raw(const std::string &value);

		// The finished frame, length prefix included.
		std::string Finish() const;
		// The fields written so far, without the length and type.
		std::string Payload() const;


	private:
		std::string bytes;
	};


	// Reads the body of one frame, never past its end.
	class Reader {
	public:
		explicit Reader(const std::string &body);
		// The reader keeps a reference to the body, so it can't take a temporary.
		explicit Reader(const std::string &&body) = delete;

		bool U8(uint8_t &value);
		bool U16(uint16_t &value);
		bool U32(uint32_t &value);
		bool U64(uint64_t &value);
		bool F32(float &value);
		bool Str(std::string &value, size_t maxLength);
		bool AtEnd() const;


	private:
		bool Take(void *out, size_t count);


	private:
		const std::string &body;
		size_t offset = 0;
	};


	// Splits a byte stream into frames.
	class FrameDecoder {
	public:
		enum class Result { NONE, FRAME, ERROR };

		explicit FrameDecoder(size_t maxFrame);

		void Append(const char *data, size_t size);
		// Take the next complete frame, if any. After an error the stream is
		// unusable and every later call returns ERROR.
		Result Next(uint8_t &type, std::string &body, std::string &error);
		// Bytes received that don't yet make a whole frame.
		size_t Pending() const;


	private:
		std::string buffer;
		size_t offset = 0;
		size_t maxFrame;
		bool failed = false;
		std::string failure;
	};


	struct Auth {
		uint16_t version = 0;
		std::string token;
		uint8_t interval = 0;
	};

	// Parse a controller message's body, checking every field's range. On
	// failure, the error says why.
	bool ParseAuth(const std::string &body, Auth &auth, std::string &error);
	bool ParsePing(const std::string &body, uint32_t &nonce, std::string &error);

	struct Input {
		uint64_t held = 0;
		bool hasAim = false;
		float aimX = 0.f;
		float aimY = 0.f;
	};
	// Held bits outside validBits, unknown flags, and a non-finite aim point
	// are errors.
	bool ParseCommand(const std::string &body, uint64_t validBits, Input &input, std::string &error);

	// The longest planet name PLOT may carry, and the longest accepted warning
	// text DEPART may carry (the controller's frame limit bounds it too).
	constexpr size_t MAX_PLANET_NAME = 256;
	constexpr size_t MAX_DEPART_TEXT = 4000;
	// A PLOT system index that clears the travel plan.
	constexpr uint16_t NO_SYSTEM = 0xFFFF;

	struct Plot {
		uint16_t system = NO_SYSTEM;
		std::string planet;
	};
	bool ParsePlot(const std::string &body, Plot &plot, std::string &error);

	enum class DepartMode : uint8_t { CHECK = 0, TAKE_OFF = 1 };
	struct Depart {
		uint32_t request = 0;
		DepartMode mode = DepartMode::CHECK;
		std::string accepted;
	};
	bool ParseDepart(const std::string &body, Depart &depart, std::string &error);

	// DEPARTURE statuses.
	enum class DepartureStatus : uint8_t { READY = 0, WARN = 1, BLOCKED = 2, LAUNCHED = 3, CHANGED = 4 };

	// A commodity trade: a GameData::Commodities() index, in PLANET's order,
	// and tons to buy (positive) or sell (negative).
	struct Trade {
		uint32_t request = 0;
		uint8_t commodity = 0;
		int32_t amount = 0;
	};
	bool ParseTrade(const std::string &body, Trade &trade, std::string &error);

	// TRADED statuses, and the reply: the tons actually traded (as far as
	// credits, space, and cargo allowed), or why none were.
	enum class TradeStatus : uint8_t { DONE = 0, REFUSED = 1 };
	struct Traded {
		uint32_t request = 0;
		TradeStatus status = TradeStatus::REFUSED;
		int32_t amount = 0;
		std::string text;
	};

	// PLANET service flags: which planet screens the port has.
	constexpr uint8_t PLANET_TRADING = 1;
	constexpr uint8_t PLANET_JOBS = 2;
	constexpr uint8_t PLANET_BANK = 4;
	constexpr uint8_t PLANET_SPACEPORT = 8;
	constexpr uint8_t PLANET_SHIPYARD = 16;
	constexpr uint8_t PLANET_OUTFITTER = 32;
	constexpr uint8_t PLANET_HIRE_CREW = 64;

	// Compare two tokens in time that doesn't depend on where they differ.
	bool TokensMatch(const std::string &a, const std::string &b);

#ifdef ES_SERVER_PROTOCOL_DEBUG
	// Describe a frame's message as readable text, with secrets redacted.
	// Development builds only: release builds don't contain this code.
	std::string Describe(uint8_t type, const std::string &body);
#endif
}
