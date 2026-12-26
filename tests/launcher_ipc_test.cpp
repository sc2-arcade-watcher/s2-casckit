// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include <vector>

#include "launcher_ipc.h"

using casckit::LauncherMemory;

TEST_CASE("requestStart writes what the client reads and nothing else") {
    std::vector<std::uint32_t> block(LauncherMemory::extent);
    const LauncherMemory memory(block);
    casckit::requestStart(memory, 1234);
    CHECK(block[0x20 / 4] == 4);
    CHECK(block[0x28 / 4] == 1234);
    CHECK(block[0x2c / 4] == 1);
    CHECK(block[0x4c / 4] == 0xffffffff);
    CHECK(block[0x54 / 4] == 0xffffffff);
    for (const int offset : {0x20, 0x28, 0x2c, 0x4c, 0x54})
        block[static_cast<std::size_t>(offset) / 4] = 0;
    CHECK(block == std::vector<std::uint32_t>(LauncherMemory::extent));
}

TEST_CASE("the client's answer is seen and taken back") {
    std::vector<std::uint32_t> block(LauncherMemory::extent);
    const LauncherMemory memory(block);
    casckit::requestStart(memory, 1);
    CHECK_FALSE(casckit::clientHasAnswered(memory));
    CHECK_FALSE(casckit::handshakeIsOver(memory));
    block[0x24 / 4] = 1;
    block[0x20 / 4] = 5;
    CHECK(casckit::clientHasAnswered(memory));
    casckit::letClientGoOn(memory);
    CHECK(block[0x24 / 4] == 0);
    CHECK_FALSE(casckit::handshakeIsOver(memory));
    block[0x20 / 4] = 0;
    CHECK(casckit::handshakeIsOver(memory));
}
