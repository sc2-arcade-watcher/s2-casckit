// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <set>
#include <string>

#include "ngdp_text.h"
#include "pins.h"

using casckit::PinList;

TEST_CASE("the built-in lists have the three products of StarCraft II") {
    const auto& lists = casckit::builtInPins();
    REQUIRE(lists.size() == 3);
    const auto list = [&](std::string_view product) -> const PinList& {
        const auto it = std::ranges::find(lists, product, &PinList::product);
        REQUIRE(it != lists.end());
        return *it;
    };
    CHECK(list("s2").find(98745)->version == "5.0.17.98745");
    CHECK(list("s2").find(98745)->buildConfig == "7a5f5cc89bdea88ce578d43e6834dd26");
    CHECK(list("s2").find(81102));
    CHECK(list("s2t").find(98274));
    CHECK(list("s2c").find(98370)->buildConfig == "bb10ee62e9cf3678dfa74233d5657757");
    CHECK(list("s2c").find(98311));
    CHECK(list("s2c").find(98745) == nullptr);
}

TEST_CASE("every built-in list is well formed and newest first") {
    std::set<std::string> configs;
    for (const PinList& list : casckit::builtInPins()) {
        INFO(list.product);
        CHECK(casckit::isHexKey(list.cdnConfig));
        REQUIRE_FALSE(list.builds.empty());
        for (std::size_t i = 0; i < list.builds.size(); ++i) {
            const auto& pin = list.builds[i];
            INFO(pin.build);
            CHECK(casckit::isHexKey(pin.buildConfig));
            CHECK(configs.insert(pin.buildConfig).second); // In no other list either.
            CHECK(pin.version.ends_with("." + std::to_string(pin.build)));
            if (i > 0)
                CHECK(list.builds[i - 1].build > pin.build);
        }
        REQUIRE(list.findCdn("us"));
        CHECK(list.findCdn("us")->path == "tpr/sc2");
        CHECK(list.findCdn("us")->servers.size() == 2);
        CHECK(list.findCdn("nowhere") == nullptr);
    }
}
