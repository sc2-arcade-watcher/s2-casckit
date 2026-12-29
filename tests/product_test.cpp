// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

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
}

TEST_CASE("every product has a list of builds, and every list a product") {
    CHECK(casckit::products().size() == casckit::builtInPins().size());
    for (const casckit::PinList& list : casckit::builtInPins())
        CHECK(casckit::findProduct(list.product));
}
