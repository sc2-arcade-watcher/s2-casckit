// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

#include "md5.h"

static std::string md5(std::string_view text) {
    const std::vector<std::uint8_t> bytes(text.begin(), text.end());
    return casckit::md5Hex(bytes);
}

TEST_CASE("md5Hex matches the RFC 1321 test suite") {
    CHECK(md5("") == "d41d8cd98f00b204e9800998ecf8427e");
    CHECK(md5("a") == "0cc175b9c0f1b6a831c399e269772661");
    CHECK(md5("abc") == "900150983cd24fb0d6963f7d28e17f72");
    CHECK(md5("message digest") == "f96b697d7cb7938d525a2f31aaf161d0");
    CHECK(md5("abcdefghijklmnopqrstuvwxyz") == "c3fcd3d76192e4007dfb496cca67e13b");
    CHECK(md5("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789") ==
          "d174ab98d277d9f5a5611c2c9f419d9f");
    CHECK(md5("1234567890123456789012345678901234567890123456789012345678901234567890"
              "1234567890") == "57edf4a22be3c955ac49da2e2107b67a");
}

TEST_CASE("md5Hex pads correctly around the block size") {
    // Reference values: `printf 'x%.0s' $(seq N) | md5sum`.
    CHECK(md5(std::string(55, 'x')) == "04364420e25c512fd958a70738aa8f72");
    CHECK(md5(std::string(56, 'x')) == "668a72d5ba17f08e62dabcafad6db14b");
    CHECK(md5(std::string(64, 'x')) == "c1bb4f81d892b2d57947682aeb252456");
}

TEST_CASE("keys and their hex form") {
    const std::string hex = "00112233445566778899aabbccddeeff";
    const auto key = casckit::keyFromHex(hex);
    REQUIRE(key);
    CHECK((*key)[1] == 0x11);
    CHECK((*key)[15] == 0xff);
    CHECK(casckit::toHex(*key) == hex);
    CHECK_FALSE(casckit::keyFromHex(""));
    CHECK_FALSE(casckit::keyFromHex(hex + "0"));
    CHECK_FALSE(casckit::keyFromHex("00112233445566778899AABBCCDDEEFF"));
    CHECK_FALSE(casckit::keyFromHex("0011223344556677 899aabbccddeeff"));
}
