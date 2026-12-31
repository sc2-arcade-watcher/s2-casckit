// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include <string>

#include "ngdp_text.h"

using casckit::ConfigText;
using casckit::VersionTable;

TEST_CASE("isHexKey takes 32 lower-case hex digits only") {
    CHECK(casckit::isHexKey("00112233445566778899aabbccddeeff"));
    CHECK_FALSE(casckit::isHexKey("00112233445566778899AABBCCDDEEFF"));
    CHECK_FALSE(casckit::isHexKey("00112233445566778899aabbccddeef"));
    CHECK_FALSE(casckit::isHexKey("../../../../../../../etc/passwd_"));
    CHECK_FALSE(casckit::isHexKey(""));
}

TEST_CASE("VersionTable reads cells by column name and skips comments") {
    const auto table = VersionTable::parse("Region!STRING:0|BuildId!DEC:4|KeyRing!HEX:16\n"
                                           "## seqn = 12\n"
                                           "us|100|\n"
                                           "\n"
                                           "cn|200|ab\n");
    REQUIRE(table);
    REQUIRE(table->rowCount() == 2);
    CHECK(table->cell(0, "KeyRing") == "");
    const auto row = table->findRow("Region", "cn");
    REQUIRE(row == 1u);
    CHECK(table->cell(*row, "BuildId") == "200");
    CHECK(table->cell(*row, "Nope") == std::nullopt);
    CHECK(table->findRow("Region", "eu") == std::nullopt);
    CHECK(table->findRow("Nope", "cn") == std::nullopt);
}

TEST_CASE("VersionTable accepts CRLF line ends") {
    const auto table = VersionTable::parse("Region!STRING:0|BuildId!DEC:4\r\ncn|200\r\n");
    REQUIRE(table);
    CHECK(table->cell(0, "BuildId") == "200");
}

TEST_CASE("VersionTable rejects text that is not a table") {
    CHECK_FALSE(VersionTable::parse(""));
    CHECK_FALSE(VersionTable::parse("<html>sign in to this network</html>\n"));
    CHECK_FALSE(VersionTable::parse("Region!STRING:0|BuildId!DEC:4\ncn\n"));
}

TEST_CASE("ConfigText returns values and words") {
    const auto config = ConfigText::parse("# Build Configuration\n"
                                          "\n"
                                          "root = aa\n"
                                          "encoding = bb  cc\n"
                                          "build-name = B1 = x\n"
                                          "empty = \n");
    CHECK(config.value("root") == "aa");
    CHECK(config.value("build-name") == "B1 = x");
    CHECK(config.value("empty") == "");
    CHECK(config.value("missing") == std::nullopt);
    CHECK(config.value("# Build Configuration") == std::nullopt);
    CHECK(config.words("encoding") == std::vector<std::string_view>{"bb", "cc"});
    CHECK(config.words("missing").empty());
}

TEST_CASE("ConfigText gives the input back byte for byte") {
    for (const std::string text :
         {"# c\n\nunknown-key = 1\nroot = aa\n", "root = aa", "a = b\r\n\n\n", "", "\n"})
        CHECK(ConfigText::parse(text).text() == text);
}

TEST_CASE("ConfigText::set changes one line and nothing else") {
    ConfigText config = ConfigText::parse("# root = no\n\nroot = a\nsize = 1 2\nsize = 3\nlast =");
    CHECK(config.set("root", "b c"));
    CHECK_FALSE(config.set("size", "4"));
    CHECK_FALSE(config.set("missing", "4"));
    CHECK(config.set("last", "x"));
    CHECK(config.text() == "# root = no\n\nroot = b c\nsize = 1 2\nsize = 3\nlast = x");
}

TEST_CASE("ConfigText::without leaves out fields with their sizes") {
    const ConfigText config = ConfigText::parse(
        "# size = no\n\nroot = a\nsize = 1 2\nsize-size = 3 4\nsizes = 5\npatch = 6\n"
        "patch-size = 7\npatch-config = 8\n");
    CHECK(config.without({"size", "patch", "missing"}).text() ==
          "# size = no\n\nroot = a\nsizes = 5\npatch-config = 8\n");
    CHECK(config.without({}).text() == config.text());
}
