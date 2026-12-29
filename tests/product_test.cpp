// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include <filesystem>

#include "fixtures.h"
#include "pins.h"
#include "product.h"

TEST_CASE("the products are known by their codes") {
    REQUIRE(casckit::findProduct("s2"));
    CHECK(casckit::findProduct("s2")->versionRegion == "us");
    REQUIRE(casckit::findProduct("s2c"));
    CHECK(casckit::findProduct("s2c")->versionRegion == "cn");
    CHECK(casckit::findProduct("s2t"));
    CHECK_FALSE(casckit::findProduct("S2"));
    CHECK_FALSE(casckit::findProduct("wow"));
    CHECK_FALSE(casckit::findProduct(""));
    CHECK(casckit::productText("s2c") == "s2c (China)");
    CHECK(casckit::productText("s2") == "s2 (global)");
    CHECK(casckit::productText("hero") == "hero (Heroes of the Storm)");
}

TEST_CASE("the products of a game share its names") {
    CHECK(casckit::findProduct("s2")->game == casckit::findProduct("s2c")->game);
    CHECK(casckit::findProduct("s2")->game->dataFolder == "SC2Data");
    REQUIRE(casckit::findProduct("hero"));
    REQUIRE(casckit::findProduct("herot"));
    const casckit::Game& heroes = *casckit::findProduct("hero")->game;
    CHECK(casckit::findProduct("herot")->game == &heroes);
    CHECK(heroes.dataFolder == "HeroesData");
    CHECK(heroes.program == "HeroesOfTheStorm_x64.exe");
}

TEST_CASE("the data folder that is there tells the game") {
    const TempFolder folder;
    CHECK(casckit::dataFolderIn(folder.path) == "SC2Data"); // Also if there is none yet.
    std::filesystem::create_directory(folder.path / "HeroesData");
    CHECK(casckit::dataFolderIn(folder.path) == "HeroesData");
}

TEST_CASE("every product has a list of builds, and every list a product") {
    CHECK(casckit::products().size() == casckit::builtInPins().size());
    for (const casckit::PinList& list : casckit::builtInPins())
        CHECK(casckit::findProduct(list.product));
}
