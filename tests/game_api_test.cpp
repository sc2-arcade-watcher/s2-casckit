// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <string_view>

#include "game_api.h"

using namespace casckit;

namespace {

std::string hex(std::string_view bytes) {
    std::string text;
    for (const char byte : bytes)
        for (const int shift : {4, 0})
            text += "0123456789abcdef"[static_cast<std::uint8_t>(byte) >> shift & 15];
    return text;
}

std::string fromHex(std::string_view text) {
    std::string bytes;
    for (std::size_t i = 0; i < text.size(); i += 2)
        bytes += static_cast<char>(std::stoi(std::string(text.substr(i, 2)), nullptr, 16));
    return bytes;
}

} // namespace

// The bytes are from protoc --encode with Blizzard's sc2api.proto.

TEST_CASE("requests to the client") {
    const Match match{"C:\\M\\\xC5\x81.SC2Map", 2, 10};
    CHECK(hex(createGameRequest(match)) ==
          "0a200a100a0e433a5c4d5cc5812e5343324d61701a0208011a0608021004180a3001");
    CHECK(hex(joinGameRequest(match)) == "120808021a0408011001");
    CHECK(hex(quitRequest()) == "4200");

    // Sizes that need two bytes.
    const std::string longPath = createGameRequest({"C:/" + std::string(200, 'm'), 4, 1});
    CHECK(longPath.size() == 226);
    CHECK(hex(longPath).starts_with("0adf010ace010acb01433a2f"));
    CHECK(hex(longPath).ends_with("6d1a0208011a060802100418013001"));
}

TEST_CASE("answers of the client") {
    CHECK(createGameProblem(fromHex("0a00980602")).empty());
    CHECK(joinGameProblem(fromHex("12020801980603")).empty());
    CHECK(createGameProblem(fromHex("0a0b080212076e6f2066696c65980601")) == "no file");
    CHECK(joinGameProblem(fromHex("12021006980601")) == "error 6");
    const std::string refused =
        fromHex("92060a416c726561647920696e920607636c6f73696e67980602");
    CHECK(createGameProblem(refused) == "Already in; closing");
    // With an answer to the command they are warnings.
    CHECK(createGameProblem(fromHex("0a00") + refused).empty());
}

TEST_CASE("answers that make no sense are a problem") {
    CHECK_FALSE(createGameProblem("").empty());
    CHECK_FALSE(joinGameProblem(fromHex("0a00980602")).empty()); // To another request.
    CHECK_FALSE(createGameProblem(fromHex("0c")).empty());       // An unknown type.
    CHECK_FALSE(createGameProblem(fromHex("0affffffffffffffffff01")).empty());
    CHECK_FALSE(createGameProblem(std::string(20, '\xFF')).empty());
    const std::string whole = fromHex("0a0b080212076e6f2066696c65");
    for (std::size_t size = 0; size < whole.size(); ++size)
        CHECK_FALSE(createGameProblem(whole.substr(0, size)).empty());
    // Fields of a later version are skipped.
    CHECK(createGameProblem(fromHex("0a00" "0900000000000000000d00000000" "2a0161")).empty());
}
