// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include "ngdp_text.h"
#include "pins.h"

TEST_CASE("the built-in list has s2c with 98370 first") {
    const auto& lists = casckit::builtInPins();
    REQUIRE(lists.size() == 1);
    const auto& s2c = lists.front();
    CHECK(s2c.product == "s2c");
    REQUIRE(s2c.builds.size() >= 2);
    CHECK(s2c.builds.front().build == 98370);
    CHECK(s2c.builds.front().buildConfig == "bb10ee62e9cf3678dfa74233d5657757");
    CHECK(s2c.builds.front().cdnConfig == "de36748846d0782e2463277e452e8e1b");
    REQUIRE(s2c.find(98311));
    CHECK(s2c.find(98311)->version == "5.0.17.98311");
    CHECK(s2c.find(1) == nullptr);
}

TEST_CASE("every built-in pin is well formed and the list is newest first") {
    REQUIRE_FALSE(casckit::builtInPins().empty());
    for (const auto& list : casckit::builtInPins()) {
        for (std::size_t i = 0; i < list.builds.size(); ++i) {
            const auto& pin = list.builds[i];
            CHECK(casckit::isHexKey(pin.buildConfig));
            CHECK(casckit::isHexKey(pin.cdnConfig));
            CHECK(casckit::isHexKey(pin.exeEKey));
            if (i > 0)
                CHECK(list.builds[i - 1].build > pin.build);
        }
        REQUIRE(list.findCdn("us"));
        CHECK(list.findCdn("us")->path == "tpr/sc2");
        CHECK(list.findCdn("us")->servers.size() == 2);
        CHECK(list.findCdn("nowhere") == nullptr);
    }
}
