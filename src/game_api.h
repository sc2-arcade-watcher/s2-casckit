// SPDX-License-Identifier: BSD-3-Clause
//
// The few messages of the client's interface for programs that starting a map needs. Blizzard has
// published it: https://github.com/Blizzard/s2client-proto (s2clientprotocol/sc2api.proto). Its
// messages are protobuf: https://protobuf.dev/programming-guides/encoding/
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace casckit {

/// A match of one player against the computer.
struct Match {
    std::string map;         ///< Absolute path of a .SC2Map file, in UTF-8.
    std::uint32_t race = 4;  ///< Of the player: 1 Terran, 2 Zerg, 3 Protoss, 4 random.
    std::uint32_t level = 3; ///< Of the computer, 1 to 10. The last three cheat.
};

std::string createGameRequest(const Match& match);
std::string joinGameRequest(const Match& match);
std::string quitRequest();

/// Why the client did not do what createGameRequest() asked for, from its answer. Empty if it did.
std::string createGameProblem(std::string_view answer);

/// The same for joinGameRequest().
std::string joinGameProblem(std::string_view answer);

} // namespace casckit
