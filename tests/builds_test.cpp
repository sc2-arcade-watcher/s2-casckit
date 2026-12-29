// SPDX-License-Identifier: BSD-3-Clause
//
// All keys and builds here are made up.
#include <catch2/catch_test_macros.hpp>

#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "builds.h"
#include "fake_http.h"
#include "resolve.h"

using namespace casckit;

namespace {

/// Lists for s2 and s2c. Of s2, listed build 300 is live; of s2c, one that is not listed.
struct World {
    FakeHttp fake;
    HttpClient http{fake, fastOptions()};
    std::vector<PinList> pins{
        {"s2",
         std::string(32, 'c'),
         {{300, "5.0.0.300", std::string(32, 'a')}, {200, "5.0.0.200", std::string(32, 'b')}},
         {}},
        {"s2c", std::string(32, 'c'), {{250, "5.0.0.250", std::string(32, 'd')}}, {}}};
    std::ostringstream out;
    std::ostringstream err;

    World() {
        setLive("s2", "us", "300");
        setLive("s2c", "cn", "310");
    }
    void setLive(const std::string& product, const std::string& region, const std::string& build) {
        fake.answers["https://us.version.battle.net/v2/products/" + product + "/versions"] = {
            FakeHttp::ok("Region!STRING:0|BuildConfig!HEX:16|CDNConfig!HEX:16|BuildId!DEC:4|"
                         "VersionsName!String:0\n" +
                         region + "|" + std::string(32, 'e') + "|" + std::string(32, 'f') + "|" +
                         build + "|5.0.0." + build + "\n")};
    }
    int run(const std::vector<std::string_view>& args) {
        out.str("");
        err.str("");
        return runBuilds(args, http, pins, out, err);
    }
};

} // namespace

TEST_CASE("builds lists every product, newest first, with the live builds") {
    World w;
    CHECK(w.run({}) == ExitOk);
    CHECK(w.out.str() == "s2 (global)\n"
                         "  5.0.0.300  live\n"
                         "  5.0.0.200\n"
                         "s2c (China)\n"
                         "  5.0.0.310  live\n"
                         "  5.0.0.250\n");
    CHECK(w.err.str().empty());
}

TEST_CASE("builds --product lists one product") {
    World w;
    CHECK(w.run({"--product", "s2"}) == ExitOk);
    CHECK(w.out.str() == "s2 (global)\n  5.0.0.300  live\n  5.0.0.200\n");
    CHECK(w.fake.requests.size() == 1);
}

TEST_CASE("builds without the version server has its own list") {
    World w;
    w.fake.downHosts = {"us.version.battle.net"};
    CHECK(w.run({"--product", "s2"}) == ExitOk);
    CHECK(w.out.str() == "s2 (global)\n  5.0.0.300\n  5.0.0.200\n");
    CHECK(w.err.str().find("live build of s2 is not known") != std::string::npos);
}

TEST_CASE("builds --json") {
    World w;
    CHECK(w.run({"--json"}) == ExitOk);
    CHECK(w.out.str() ==
          "[{\"product\":\"s2\",\"build\":300,\"version\":\"5.0.0.300\",\"live\":true},"
          "{\"product\":\"s2\",\"build\":200,\"version\":\"5.0.0.200\",\"live\":false},"
          "{\"product\":\"s2c\",\"build\":310,\"version\":\"5.0.0.310\",\"live\":true},"
          "{\"product\":\"s2c\",\"build\":250,\"version\":\"5.0.0.250\",\"live\":false}]\n");
}

TEST_CASE("builds arguments") {
    World w;
    CHECK(w.run({"--help"}) == ExitOk);
    CHECK(w.run({"--product"}) == ExitUsage);
    CHECK(w.run({"--product", "wow"}) == ExitUsage);
    CHECK(w.run({"--build", "300"}) == ExitUsage);
    CHECK(w.run({"extra"}) == ExitUsage);
    CHECK(w.fake.requests.empty());
}
