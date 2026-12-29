// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <set>
#include <string>

#include "ngdp_text.h"
#include "pins.h"

using casckit::PinList;

TEST_CASE("the built-in lists have the products of both games") {
    const auto& lists = casckit::builtInPins();
    REQUIRE(lists.size() == 5);
    const auto list = [&](std::string_view product) -> const PinList& {
        const auto it = std::ranges::find(lists, product, &PinList::product);
        REQUIRE(it != lists.end());
        return *it;
    };
    CHECK(list("s2").find(98745)->version == "5.0.17.98745");
    CHECK(list("s2").find(98745)->buildConfig == "7a5f5cc89bdea88ce578d43e6834dd26");
    CHECK(list("s2").find(98725));
    CHECK(list("s2").find(81102));
    CHECK(list("s2t").find(98274));
    CHECK(list("s2t").find(80669));
    CHECK(list("s2c").find(98370)->buildConfig == "bb10ee62e9cf3678dfa74233d5657757");
    CHECK(list("s2c").find(98311));
    CHECK(list("s2c").find(98745) == nullptr);
    CHECK(list("hero").find(98858)->buildConfig == "6771afb0d195e1fc304d352fb00613c9");
    for (const unsigned build : {98785u, 98746u, 98348u})
        CHECK(list("hero").find(build));
    for (const unsigned build : {98674u, 98644u, 98217u})
        CHECK(list("herot").find(build));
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
        CHECK(list.findCdn("us")->path ==
              (list.product.starts_with("hero") ? "tpr/Hero-Live-a" : "tpr/sc2"));
        CHECK(list.findCdn("us")->servers.size() == 2);
        CHECK(list.findCdn("us")->plainServers.size() == 2);
        for (const auto& [region, cdn] : list.cdns) {
            INFO(region);
            for (const std::string& server : cdn.servers) {
                CHECK(server.starts_with("https://"));
                CHECK_FALSE(server.ends_with("gcdn.cloudn.co.kr")); // Has no certificate.
            }
            for (const std::string& server : cdn.plainServers)
                CHECK(server.starts_with("http://"));
        }
        CHECK(list.findCdn("nowhere") == nullptr);
    }
}
