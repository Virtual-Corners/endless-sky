/* test_protocol.cpp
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

#include "es-test.hpp"

// Include only the tested class's header.
#include "../../../../source/server/Protocol.h"

// ... and any system includes needed for the test file.
#include <cstdint>
#include <limits>
#include <random>
#include <string>

namespace { // test namespace

// #region mock data
using Protocol::FrameDecoder;
using Result = Protocol::FrameDecoder::Result;

std::string AuthFrame(uint16_t version, const std::string &token, uint8_t interval)
{
	return Protocol::Writer(Protocol::Type::AUTH).U16(version).Str(token).U8(interval).Finish();
}

std::string Body(const std::string &frame)
{
	return frame.substr(5);
}
// #endregion mock data



// #region unit tests
TEST_CASE( "Protocol frames round-trip", "[protocol]" ) {
	const std::string frame = Protocol::Writer(Protocol::Type::PONG).U32(0xDEADBEEF).U64(1234567890123ULL)
		.F32(-1.5f).Str("Earth").Finish();
	CHECK( frame.size() == 4 + 1 + 4 + 8 + 4 + 2 + 5 );
	// The length prefix is little-endian and counts the type and body.
	CHECK( static_cast<unsigned char>(frame[0]) == frame.size() - 4 );
	CHECK( frame[1] == 0 );

	FrameDecoder decoder(1 << 20);
	decoder.Append(frame.data(), frame.size());
	uint8_t type = 0;
	std::string body;
	std::string error;
	REQUIRE( decoder.Next(type, body, error) == Result::FRAME );
	CHECK( type == static_cast<uint8_t>(Protocol::Type::PONG) );
	Protocol::Reader reader(body);
	uint32_t nonce = 0;
	uint64_t tick = 0;
	float value = 0.f;
	std::string name;
	CHECK( reader.U32(nonce) );
	CHECK( reader.U64(tick) );
	CHECK( reader.F32(value) );
	CHECK( reader.Str(name, 100) );
	CHECK( reader.AtEnd() );
	CHECK( nonce == 0xDEADBEEF );
	CHECK( tick == 1234567890123ULL );
	CHECK( value == -1.5f );
	CHECK( name == "Earth" );
	CHECK( decoder.Next(type, body, error) == Result::NONE );
}

TEST_CASE( "The frame decoder reassembles frames split at any byte", "[protocol]" ) {
	const std::string stream = AuthFrame(1, "0123456789abcdef", 2)
		+ Protocol::Writer(Protocol::Type::PING).U32(7).Finish();
	for(size_t split = 0; split <= stream.size(); ++split)
	{
		FrameDecoder decoder(Protocol::MAX_CONTROLLER_FRAME);
		decoder.Append(stream.data(), split);
		uint8_t type = 0;
		std::string body;
		std::string error;
		int frames = 0;
		while(decoder.Next(type, body, error) == Result::FRAME)
			++frames;
		decoder.Append(stream.data() + split, stream.size() - split);
		while(decoder.Next(type, body, error) == Result::FRAME)
			++frames;
		CHECK( frames == 2 );
	}
}

TEST_CASE( "The frame decoder refuses bad lengths for good", "[protocol]" ) {
	uint8_t type = 0;
	std::string body;
	std::string error;
	SECTION( "zero length" ) {
		FrameDecoder decoder(Protocol::MAX_CONTROLLER_FRAME);
		const char zero[4] = {0, 0, 0, 0};
		decoder.Append(zero, 4);
		CHECK( decoder.Next(type, body, error) == Result::ERROR );
	}
	SECTION( "longer than the limit" ) {
		FrameDecoder decoder(Protocol::MAX_CONTROLLER_FRAME);
		const char huge[4] = {0, 0x10, 0, 0};
		decoder.Append(huge, 4);
		CHECK( decoder.Next(type, body, error) == Result::ERROR );
		// The stream stays broken, even if good frames follow.
		const std::string good = Protocol::Writer(Protocol::Type::PING).U32(1).Finish();
		decoder.Append(good.data(), good.size());
		CHECK( decoder.Next(type, body, error) == Result::ERROR );
	}
	SECTION( "the largest allowed frame is accepted" ) {
		FrameDecoder decoder(Protocol::MAX_CONTROLLER_FRAME);
		const std::string frame = Protocol::Writer(Protocol::Type::PING)
			.Raw(std::string(Protocol::MAX_CONTROLLER_FRAME - 5, 'x')).Finish();
		REQUIRE( frame.size() == Protocol::MAX_CONTROLLER_FRAME );
		decoder.Append(frame.data(), frame.size());
		CHECK( decoder.Next(type, body, error) == Result::FRAME );
	}
}

TEST_CASE( "AUTH fields are range-checked", "[protocol]" ) {
	Protocol::Auth auth;
	std::string error;
	CHECK( Protocol::ParseAuth(Body(AuthFrame(1, "0123456789abcdef", 1)), auth, error) );
	CHECK( auth.version == 1 );
	CHECK( auth.interval == 1 );
	CHECK_FALSE( Protocol::ParseAuth(Body(AuthFrame(1, "short", 1)), auth, error) );
	CHECK_FALSE( Protocol::ParseAuth(Body(AuthFrame(1, std::string(257, 't'), 1)), auth, error) );
	CHECK_FALSE( Protocol::ParseAuth(Body(AuthFrame(1, "0123456789abcdef", 0)), auth, error) );
	CHECK_FALSE( Protocol::ParseAuth(Body(AuthFrame(1, "0123456789abcdef", 61)), auth, error) );
	// Trailing bytes and cut-off bodies are malformed.
	CHECK_FALSE( Protocol::ParseAuth(Body(AuthFrame(1, "0123456789abcdef", 1)) + "x", auth, error) );
	const std::string full = Body(AuthFrame(1, "0123456789abcdef", 1));
	for(size_t length = 0; length < full.size(); ++length)
		CHECK_FALSE( Protocol::ParseAuth(full.substr(0, length), auth, error) );
}

TEST_CASE( "COMMAND fields are checked", "[protocol]" ) {
	// As ServerInput::VALID_BITS: bits 0 to 31, TURRET_TRACKING the last.
	const uint64_t valid = (uint64_t(1) << 32) - 1;
	auto body = [](uint64_t held, uint8_t flags, float x, float y) {
		return Body(Protocol::Writer(Protocol::Type::COMMAND).U64(held).U8(flags).F32(x).F32(y).Finish());
	};
	Protocol::Input input;
	std::string error;
	REQUIRE( Protocol::ParseCommand(body(0x5, 1, 12.5f, -3.f), valid, input, error) );
	CHECK( input.held == 0x5 );
	CHECK( input.hasAim );
	CHECK( input.aimX == 12.5f );
	CHECK( input.aimY == -3.f );
	REQUIRE( Protocol::ParseCommand(body(valid, 0, 0.f, 0.f), valid, input, error) );
	CHECK_FALSE( input.hasAim );
	// Reserved key bits and flags are refused, not ignored.
	CHECK_FALSE( Protocol::ParseCommand(body(valid + 1, 0, 0.f, 0.f), valid, input, error) );
	CHECK_FALSE( Protocol::ParseCommand(body(0, 2, 0.f, 0.f), valid, input, error) );
	CHECK_FALSE( Protocol::ParseCommand(body(0, 1, std::numeric_limits<float>::infinity(), 0.f), valid, input, error) );
	CHECK_FALSE( Protocol::ParseCommand(body(0, 1, 0.f, std::numeric_limits<float>::quiet_NaN()), valid, input, error) );
	CHECK_FALSE( Protocol::ParseCommand(body(0, 1, 2e9f, 0.f), valid, input, error) );
	const std::string full = body(1, 1, 1.f, 1.f);
	CHECK_FALSE( Protocol::ParseCommand(full + "x", valid, input, error) );
	for(size_t length = 0; length < full.size(); ++length)
		CHECK_FALSE( Protocol::ParseCommand(full.substr(0, length), valid, input, error) );
}

TEST_CASE( "PLOT and DEPART fields are checked", "[protocol]" ) {
	std::string error;
	auto plotBody = [](uint16_t system, const std::string &planet) {
		return Body(Protocol::Writer(Protocol::Type::PLOT).U16(system).Str(planet).Finish());
	};
	Protocol::Plot plot;
	REQUIRE( Protocol::ParsePlot(plotBody(3, "Earth"), plot, error) );
	CHECK( plot.system == 3 );
	CHECK( plot.planet == "Earth" );
	REQUIRE( Protocol::ParsePlot(plotBody(Protocol::NO_SYSTEM, ""), plot, error) );
	// A planet needs a system, and the planet name is bounded.
	CHECK_FALSE( Protocol::ParsePlot(plotBody(Protocol::NO_SYSTEM, "Earth"), plot, error) );
	const std::string longName(Protocol::MAX_PLANET_NAME + 1, 'p');
	CHECK_FALSE( Protocol::ParsePlot(plotBody(1, longName), plot, error) );
	CHECK_FALSE( Protocol::ParsePlot(plotBody(1, "") + "x", plot, error) );

	auto departBody = [](uint32_t request, uint8_t mode, const std::string &text) {
		return Body(Protocol::Writer(Protocol::Type::DEPART).U32(request).U8(mode).Str(text).Finish());
	};
	Protocol::Depart depart;
	REQUIRE( Protocol::ParseDepart(departBody(7, 1, "sell cargo"), depart, error) );
	CHECK( depart.request == 7 );
	CHECK( depart.mode == Protocol::DepartMode::TAKE_OFF );
	CHECK( depart.accepted == "sell cargo" );
	CHECK_FALSE( Protocol::ParseDepart(departBody(0, 0, ""), depart, error) );
	CHECK_FALSE( Protocol::ParseDepart(departBody(1, 2, ""), depart, error) );
	const std::string longText(Protocol::MAX_DEPART_TEXT + 1, 't');
	CHECK_FALSE( Protocol::ParseDepart(departBody(1, 0, longText), depart, error) );
	const std::string full = departBody(1, 0, "x");
	for(size_t length = 0; length < full.size(); ++length)
		CHECK_FALSE( Protocol::ParseDepart(full.substr(0, length), depart, error) );
}

TEST_CASE( "Long strings are cut at a UTF-8 character boundary", "[protocol]" ) {
	// 65534 ASCII bytes, then a two-byte character that would straddle the limit.
	const std::string text = std::string(65534, 'a') + "\xC3\xA9";
	const std::string frame = Protocol::Writer(Protocol::Type::SYSTEM).Str(text).Finish();
	const std::string body = frame.substr(5);
	Protocol::Reader reader(body);
	std::string read;
	REQUIRE( reader.Str(read, 65535) );
	CHECK( read == std::string(65534, 'a') );
}

TEST_CASE( "Tokens compare exactly", "[protocol]" ) {
	CHECK( Protocol::TokensMatch("0123456789abcdef", "0123456789abcdef") );
	CHECK_FALSE( Protocol::TokensMatch("0123456789abcdef", "0123456789abcdeF") );
	CHECK_FALSE( Protocol::TokensMatch("0123456789abcdef", "0123456789abcde") );
	CHECK_FALSE( Protocol::TokensMatch("", "x") );
}

TEST_CASE( "Random bytes never crash the parser", "[protocol][fuzz]" ) {
	// A cheap fuzz pass: random streams, random splits, and random bodies fed to
	// every parser. It must never read out of bounds (run under ASan in CI).
	std::mt19937_64 random(12345);
	for(int round = 0; round < 2000; ++round)
	{
		FrameDecoder decoder(Protocol::MAX_CONTROLLER_FRAME);
		std::string stream(random() % 300, '\0');
		for(char &byte : stream)
			byte = static_cast<char>(random());
		// Sometimes start with a plausible length, so bodies get parsed too.
		if(stream.size() > 8 && random() % 2)
		{
			const uint32_t length = static_cast<uint32_t>(stream.size() - 4 - random() % 4);
			for(int i = 0; i < 4; ++i)
				stream[i] = static_cast<char>((length >> (8 * i)) & 0xFF);
		}
		size_t offset = 0;
		uint8_t type = 0;
		std::string body;
		std::string error;
		while(offset < stream.size())
		{
			const size_t chunk = std::min<size_t>(stream.size() - offset, 1 + random() % 64);
			decoder.Append(stream.data() + offset, chunk);
			offset += chunk;
			Result result;
			while((result = decoder.Next(type, body, error)) == Result::FRAME)
			{
				Protocol::Auth auth;
				uint32_t nonce = 0;
				Protocol::ParseAuth(body, auth, error);
				Protocol::ParsePing(body, nonce, error);
				Protocol::Input input;
				Protocol::ParseCommand(body, (uint64_t(1) << 32) - 1, input, error);
				Protocol::Plot plot;
				Protocol::ParsePlot(body, plot, error);
				Protocol::Depart depart;
				Protocol::ParseDepart(body, depart, error);
				CHECK( body.size() < Protocol::MAX_CONTROLLER_FRAME );
			}
		}
	}
}
// #endregion unit tests



} // test namespace
