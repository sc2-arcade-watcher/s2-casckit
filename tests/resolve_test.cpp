// SPDX-License-Identifier: BSD-3-Clause
//
// All keys, builds and hosts here are made up.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "fake_http.h"
#include "md5.h"
#include "resolve.h"

using namespace casckit;
using Args = std::vector<std::string_view>;

namespace {

const std::string kVersions = "https://us.version.battle.net/v2/products/s2/versions";
const std::string kCdns = "https://us.version.battle.net/v2/products/s2/cdns";

std::string key(char c) {
    return std::string(32, c);
}

std::string md5(const std::string& text) {
    return md5Hex(std::vector<std::uint8_t>(text.begin(), text.end()));
}

struct Build {
    std::string buildText;
    std::string cdnText;
    std::string buildKey = md5(buildText);
    std::string cdnKey = md5(cdnText);
};

Build makeBuild(const std::string& name, const std::string& archives) {
    return {"# Build Configuration\n\nroot = " + key('1') + "\ninstall = " + key('2') + " " +
                key('3') + "\nencoding = " + key('4') + " " + key('5') + "\nbuild-name = " + name +
                "\n",
            "archives = " + archives + "\n"};
}

/// A version server with build 300 live, and hosts that have builds 300, 200 and 100. The list has
/// 200 and 100, with the CDN config of 200.
struct World {
    Build live = makeBuild("B300", key('a') + " " + key('b') + " " + key('c'));
    Build pin200 = makeBuild("B200", key('a') + " " + key('b'));
    Build pin100 = makeBuild("B100", key('a'));
    FakeHttp fake;
    HttpClient http{fake, fastOptions()};
    std::vector<PinList> pins;
    std::ostringstream out;
    std::ostringstream err;

    World() {
        fake.answers[kVersions] = {FakeHttp::ok(versions(live.buildKey, live.cdnKey))};
        fake.answers[kCdns] = {FakeHttp::ok(
            "Name!STRING:0|Path!STRING:0|Hosts!STRING:0|Servers!STRING:0|ConfigPath!STRING:0\n"
            "us|tpr/x|plain.test two.test|http://plain.test/?maxhosts=4 "
            "https://one.test/?maxhosts=4&fallback=1 https://two.test/?maxhosts=4|tpr/configs\n"
            "cn|tpr/x|cn.test|https://cn.test/|tpr/configs\n"
            "eu|tpr/x|eu.test||tpr/configs\n")};
        for (const Build* b : {&live, &pin200, &pin100})
            for (const std::string host : {"one.test", "two.test", "cn.test", "eu.test"}) {
                put(host, "config", b->buildKey, "", b->buildText);
                put(host, "config", b->cdnKey, "", b->cdnText);
            }
        for (const std::string host : {"one.test", "two.test"}) {
            for (const char c : {'a', 'b', 'c'})
                put(host, "data", key(c), ".index", "index");
        }
        const Cdn us{"tpr/x", {"https://one.test", "https://two.test"}};
        pins = {{"s2",
                 pin200.cdnKey,
                 {{200, "5.0.0.200", pin200.buildKey}, {100, "5.0.0.100", pin100.buildKey}},
                 {{"us", us}}}};
    }

    void setLive(const std::string& build, int number) {
        fake.answers[kVersions] = {FakeHttp::ok(versions(build, live.cdnKey, number))};
    }
    static std::string versions(const std::string& build, const std::string& cdn,
                                int number = 300) {
        return "Region!STRING:0|BuildConfig!HEX:16|CDNConfig!HEX:16|KeyRing!HEX:16|BuildId!DEC:4|"
               "VersionsName!String:0|ProductConfig!HEX:16\n## seqn = 1\nus|" +
               build + "|" + cdn + "||" + std::to_string(number) + "|5.0.0." +
               std::to_string(number) + "|" + key('9') + "\n";
    }

    static std::string url(const std::string& host, const std::string& kind, const std::string& k,
                           const std::string& suffix) {
        return "https://" + host + "/tpr/x/" + kind + "/" + k.substr(0, 2) + "/" + k.substr(2, 2) +
               "/" + k + suffix;
    }
    void put(const std::string& host, const std::string& kind, const std::string& k,
             const std::string& suffix, const std::string& body) {
        fake.answers[url(host, kind, k, suffix)] = {FakeHttp::ok(body)};
    }
    /// Remove a file from every host.
    void drop(const std::string& k) {
        std::erase_if(fake.answers,
                      [&](const auto& a) { return a.first.find(k) != std::string::npos; });
    }

    std::expected<ResolvedBuild, ResolveError> resolve(ResolveOptions options = {}) {
        return resolveBuild(http, options, pins);
    }
    int run(const Args& args) {
        return runResolve(args, http, pins, out, err);
    }
};

ResolveOptions forBuild(std::uint32_t build) {
    ResolveOptions options;
    options.build = build;
    return options;
}

bool contains(const std::string& text, std::string_view part) {
    return text.find(part) != std::string::npos;
}

/// The keys of a build that is neither live nor pinned in World.
BuildKeys keysOf(const Build& b) {
    return {100, "5.0.0.100", b.buildKey, b.cdnKey};
}

} // namespace

TEST_CASE("parseResolveArgs") {
    const auto none = parseResolveArgs({});
    REQUIRE(none);
    CHECK(none->product == "s2");
    CHECK(none->versionRegion == "us");
    CHECK(none->cdnRegion == "us");
    CHECK_FALSE(none->build);
    CHECK_FALSE(none->productGiven);

    // Each product is listed for its own region.
    const auto china = parseResolveArgs({"--product", "s2c"});
    REQUIRE(china);
    CHECK(china->productGiven);
    CHECK(china->versionRegion == "cn");
    CHECK(parseResolveArgs({"--product", "s2"})->productGiven);
    CHECK(parseResolveArgs({"--version-region", "eu", "--product", "s2"})->versionRegion == "eu");
    const auto unknown = parseResolveArgs({"--product", "wow"});
    REQUIRE_FALSE(unknown);
    CHECK(contains(unknown.error(), "s2, s2t, s2c"));

    const auto all = parseResolveArgs({"--product", "s2", "--version-region", "eu", "--cdn-region",
                                       "kr", "--build", "98370", "--json", "--check-pin"});
    REQUIRE(all);
    CHECK(all->product == "s2");
    CHECK(all->versionRegion == "eu");
    CHECK(all->cdnRegion == "kr");
    CHECK(all->build == 98370u);
    CHECK(all->json);
    CHECK(all->checkPin);

    CHECK_FALSE(parseResolveArgs({"--build"}));
    CHECK_FALSE(parseResolveArgs({"--build", "12x"}));
    CHECK_FALSE(parseResolveArgs({"--build", "-1"}));
    CHECK_FALSE(parseResolveArgs({"--build", "99999999999"}));
    CHECK_FALSE(parseResolveArgs({"--product", "../s2"}));
    CHECK_FALSE(parseResolveArgs({"--cdn-region", ""}));
    CHECK_FALSE(parseResolveArgs({"--nope"}));
    CHECK_FALSE(parseResolveArgs({"extra"}));
}

TEST_CASE("cdnUrls") {
    const Cdn cdn{"tpr/x", {"https://one.test", "https://two.test"}};
    CHECK(cdnUrls(cdn, "data", "abcdef", ".index") ==
          std::vector<std::string>{"https://one.test/tpr/x/data/ab/cd/abcdef.index",
                                   "https://two.test/tpr/x/data/ab/cd/abcdef.index"});
}

TEST_CASE("cdnUrls has the plain-http servers last") {
    Cdn cdn{"tpr/x", {"https://one.test"}};
    cdn.plainServers = {"http://three.test"};
    CHECK(cdnUrls(cdn, "data", "abcdef") ==
          std::vector<std::string>{"https://one.test/tpr/x/data/ab/cd/abcdef",
                                   "http://three.test/tpr/x/data/ab/cd/abcdef"});
}

TEST_CASE("resolve takes the live build and the https servers of the region") {
    World w;
    const auto r = w.resolve();
    REQUIRE(r);
    CHECK(r->live);
    CHECK(r->reason.empty());
    CHECK(r->build == 300);
    CHECK(r->version == "5.0.0.300");
    CHECK(r->buildConfig == w.live.buildKey);
    CHECK(r->cdnConfig == w.live.cdnKey);
    CHECK(r->cdn.path == "tpr/x");
    CHECK(r->cdn.servers == std::vector<std::string>{"https://one.test", "https://two.test"});
    CHECK(r->cdn.plainServers == std::vector<std::string>{"http://plain.test"});
    CHECK(r->archives == 3);
}

TEST_CASE("the server in Korea that has no certificate of its own is asked without https") {
    World w;
    const std::string host = "blizzard.gcdn.cloudn.co.kr";
    w.fake.answers[kCdns] = {FakeHttp::ok(
        "Name!STRING:0|Path!STRING:0|Hosts!STRING:0|Servers!STRING:0|ConfigPath!STRING:0\n"
        "kr|tpr/x|" + host + "|http://" + host + "/?maxhosts=4 https://" + host +
        "/?maxhosts=4&fallback=1 https://one.test/?maxhosts=4|tpr/configs\n")};
    ResolveOptions options;
    options.cdnRegion = "kr";
    const auto r = w.resolve(options);
    REQUIRE(r);
    CHECK(r->cdn.servers == std::vector<std::string>{"https://one.test"});
    CHECK(r->cdn.plainServers == std::vector<std::string>{"http://" + host});
}

TEST_CASE("a region without a server list uses its host names") {
    World w;
    ResolveOptions options;
    options.cdnRegion = "eu";
    const auto r = w.resolve(options);
    REQUIRE(r);
    CHECK(r->cdn.servers == std::vector<std::string>{"https://eu.test"});
}

TEST_CASE("resolve falls back to the newest pin and says why") {
    World w;
    std::string expected;
    std::string cdnConfig = w.pin200.cdnKey;
    SECTION("version server down") {
        w.fake.downHosts = {"us.version.battle.net"};
        expected = "connection refused";
    }
    SECTION("no row for the region") {
        w.fake.answers[kVersions] = {FakeHttp::ok("Region!STRING:0|BuildConfig!HEX:16\ncn|x\n")};
        expected = "region us";
    }
    SECTION("answer is not a table") {
        w.fake.answers[kVersions] = {FakeHttp::ok("<html></html>")};
        expected = "version";
    }
    SECTION("malformed key") {
        w.fake.answers[kVersions] = {FakeHttp::ok(World::versions("../x", w.live.cdnKey))};
        expected = "BuildConfig";
    }
    SECTION("live build config missing") {
        w.drop(w.live.buildKey);
        expected = w.live.buildKey;
        cdnConfig = w.live.cdnKey; // That one is good.
    }
    SECTION("live CDN config damaged on every host") {
        for (const std::string host : {"one.test", "two.test"})
            w.put(host, "config", w.live.cdnKey, "", "archives = " + key('f') + "\n");
        expected = w.live.cdnKey;
    }
    const auto r = w.resolve();
    REQUIRE(r);
    CHECK_FALSE(r->live);
    CHECK(r->build == 200);
    CHECK(r->buildConfig == w.pin200.buildKey);
    CHECK(r->cdnConfig == cdnConfig);
    INFO(r->reason);
    CHECK(contains(r->reason, expected));
}

TEST_CASE("a config with the right key but without the needed fields is not usable") {
    World w;
    const std::string empty = "# nothing here\n";
    w.fake.answers[kVersions] = {FakeHttp::ok(World::versions(md5(empty), w.live.cdnKey))};
    w.put("one.test", "config", md5(empty), "", empty);
    const auto r = w.resolve();
    REQUIRE(r);
    CHECK_FALSE(r->live);
    CHECK(contains(r->reason, "root"));
}

TEST_CASE("resolve --build picks the live build or a pin") {
    World w;
    const auto live = w.resolve(forBuild(300));
    REQUIRE(live);
    CHECK(live->live);

    const auto pin = w.resolve(forBuild(100));
    REQUIRE(pin);
    CHECK_FALSE(pin->live);
    CHECK(pin->build == 100);
    CHECK(contains(pin->reason, "300"));

    // Blizzard changes the archives over time. Only the live CDN config names those that are there.
    CHECK(pin->cdnConfig == w.live.cdnKey);
    CHECK(pin->archives == 3);

    const auto unknown = w.resolve(forBuild(150));
    REQUIRE_FALSE(unknown);
    CHECK(unknown.error().code == ExitBuildNotUsable);
}

TEST_CASE(
    "resolve --build of an unknown build is a network error if the live build is unknown too") {
    World w;
    w.fake.downHosts = {"us.version.battle.net"};
    const auto r = w.resolve(forBuild(300));
    REQUIRE_FALSE(r);
    CHECK(r.error().code == ExitNetwork);
}

TEST_CASE("resolve fails when no configs can be checked") {
    World w;
    SECTION("nothing reachable") {
        w.fake.downHosts = {"us.version.battle.net", "one.test", "two.test"};
        const auto r = w.resolve();
        REQUIRE_FALSE(r);
        CHECK(r.error().code == ExitNetwork);
    }
    SECTION("live build and pin gone from the hosts") {
        w.drop(w.live.buildKey);
        w.drop(w.pin200.buildKey);
        const auto r = w.resolve();
        REQUIRE_FALSE(r);
        CHECK(r.error().code == ExitBuildNotUsable);
    }
    SECTION("no pins for the product") {
        w.pins.clear();
        w.drop(w.live.buildKey);
        const auto r = w.resolve();
        REQUIRE_FALSE(r);
        CHECK(r.error().code == ExitBuildNotUsable);
    }
}

TEST_CASE("an unknown CDN region is a usage error") {
    World w;
    ResolveOptions options;
    options.cdnRegion = "xx";
    const auto r = w.resolve(options);
    REQUIRE_FALSE(r);
    CHECK(r.error().code == ExitUsage);
}

TEST_CASE("resolve prints text") {
    World w;
    CHECK(w.run({}) == ExitOk);
    CHECK(contains(w.out.str(), "product       s2 (global)\n"));
    CHECK(contains(w.out.str(), "300"));
    CHECK(contains(w.out.str(), w.live.buildKey));
    CHECK(w.err.str().empty());

    w.fake.downHosts = {"us.version.battle.net"};
    CHECK(w.run({}) == ExitOk);
    CHECK(contains(w.out.str(), w.pin200.buildKey));
    CHECK(contains(w.err.str(), "connection refused"));
}

TEST_CASE("resolve --json prints one object") {
    World w;
    CHECK(w.run({"--json"}) == ExitOk);
    CHECK(w.out.str() == "{\"product\":\"s2\",\"source\":\"live\",\"reason\":null,\"build\":300,"
                         "\"version\":\"5.0.0.300\",\"build_config\":\"" +
                             w.live.buildKey + "\",\"cdn_config\":\"" + w.live.cdnKey +
                             "\",\"cdn\":{\"path\":\"tpr/x\",\"servers\":[\"https://one.test\","
                             "\"https://two.test\"]},\"archives\":3}\n");
}

TEST_CASE("resolve --json escapes the reason") {
    World w;
    w.fake.answers[kVersions] = {
        FakeHttp::ok("Region!STRING:0|BuildConfig!HEX:16\nus|a\"b\\c\x01\n")};
    CHECK(w.run({"--json"}) == ExitOk);
    CHECK(contains(w.out.str(), "a\\\"b\\\\c\\u0001"));
}

TEST_CASE("resolve exit codes and messages") {
    World w;
    CHECK(w.run({"--nope"}) == ExitUsage);
    CHECK(contains(w.err.str(), "--nope"));
    CHECK(w.out.str().empty());
    CHECK(w.run({"--help"}) == ExitOk);
    CHECK(contains(w.out.str(), "--check-pin"));
    CHECK(w.run({"--build", "150"}) == ExitBuildNotUsable);
    CHECK(contains(w.err.str(), "150"));
}

TEST_CASE("resolve --check-pin asks for the configs and every archive index") {
    World w;
    w.setLive(w.pin200.buildKey, 200);
    CHECK(w.run({"--check-pin"}) == ExitOk);
    CHECK(contains(w.out.str(), "2 builds listed"));
    CHECK(w.fake.rangeRequests.size() == 2); // The indexes, as one-byte requests.
    for (const std::string& config : {w.pin200.buildKey, w.pin100.buildKey, w.pin200.cdnKey})
        CHECK(std::ranges::any_of(w.fake.requests,
                                  [&](const std::string& url) { return contains(url, config); }));
}

TEST_CASE("resolve --check-pin limits itself to --build") {
    World w;
    w.drop(w.pin200.buildKey);
    CHECK(w.run({"--check-pin", "--build", "100"}) == ExitOk);
    CHECK(w.run({"--check-pin", "--build", "200"}) == ExitBuildNotUsable);
    CHECK(w.run({"--check-pin", "--build", "150"}) == ExitBuildNotUsable);
}

TEST_CASE("resolve --check-pin names what is missing") {
    World w;
    w.setLive(w.pin200.buildKey, 200);
    std::string missing;
    SECTION("an archive index") {
        missing = key('b');
    }
    SECTION("a build config") {
        missing = w.pin100.buildKey;
    }
    SECTION("the CDN config") {
        missing = w.pin200.cdnKey;
    }
    w.drop(missing);
    CHECK(w.run({"--check-pin"}) == ExitBuildNotUsable);
    CHECK(contains(w.out.str(), "missing: "));
    CHECK(contains(w.out.str(), missing));
}

TEST_CASE("resolve --check-pin says when the list is out of date") {
    World w;
    CHECK(w.run({"--check-pin"}) == ExitBuildNotUsable);
    CHECK(contains(w.out.str(), "not listed: live build 300"));
}

TEST_CASE("resolve --check-pin reports unreachable hosts as a network error") {
    World w;
    w.setLive(w.pin200.buildKey, 200);
    w.fake.downHosts = {"one.test", "two.test"};
    CHECK(w.run({"--check-pin"}) == ExitNetwork);
}

TEST_CASE("resolve --check-pin works without the version server") {
    World w;
    w.fake.downHosts = {"us.version.battle.net"};
    CHECK(w.run({"--check-pin"}) == ExitOk);
}

TEST_CASE("resolve --check-pin --json") {
    World w;
    w.drop(key('b'));
    CHECK(w.run({"--check-pin", "--json", "--build", "200"}) == ExitBuildNotUsable);
    CHECK(w.out.str() == "{\"product\":\"s2\",\"builds\":1,\"checked\":4,\"missing\":[\"archive "
                         "index " +
                             key('b') + "\"],\"unreachable\":[],\"not_listed\":null}\n");
    w.out.str("");
    CHECK(w.run({"--check-pin", "--json"}) == ExitBuildNotUsable);
    CHECK(contains(w.out.str(), "\"not_listed\":300}"));
}

TEST_CASE("reopenBuild opens an unpinned build while another is live") {
    World w;
    w.pins.front().builds.clear();
    const auto r = reopenBuild(w.http, {}, keysOf(w.pin100), w.pins);
    REQUIRE(r);
    CHECK(r->product == "s2");
    CHECK_FALSE(r->live);
    CHECK(r->reason.empty());
    CHECK(r->build == 100);
    CHECK(r->version == "5.0.0.100");
    CHECK(r->buildConfig == w.pin100.buildKey);
    CHECK(r->cdnConfig == w.pin100.cdnKey);
    CHECK(r->cdn.servers == std::vector<std::string>{"https://one.test", "https://two.test"});
    CHECK(r->archives == 1);
    CHECK(r->buildText.words("root") == std::vector<std::string_view>{key('1')});
    CHECK(r->cdnText.words("archives") == std::vector<std::string_view>{key('a')});
    CHECK(std::ranges::find(w.fake.requests, kVersions) == w.fake.requests.end());
    CHECK(w.fake.requests.size() == 3); // `cdns` and the two configs.
}

TEST_CASE("reopenBuild never takes another build for a missing config") {
    World w;
    std::string missing;
    SECTION("build config") {
        missing = w.live.buildKey;
    }
    SECTION("CDN config") {
        missing = w.live.cdnKey;
    }
    const BuildKeys keys = keysOf(w.live);
    w.drop(missing);
    const auto r = reopenBuild(w.http, {}, keys, w.pins);
    REQUIRE_FALSE(r);
    CHECK(r.error().code == ExitBuildNotUsable);
    CHECK(contains(r.error().message, missing));
    for (const std::string& url : w.fake.requests) {
        CHECK_FALSE(contains(url, w.pin200.buildKey));
        CHECK_FALSE(contains(url, w.pin100.buildKey));
    }
}

TEST_CASE("reopenBuild reports servers that are down as a network error") {
    World w;
    SECTION("content servers") {
        w.fake.downHosts = {"one.test", "two.test"};
    }
    SECTION("all servers") {
        w.fake.downHosts = {"us.version.battle.net", "one.test", "two.test"};
    }
    SECTION("version server, with no pinned servers") {
        w.fake.downHosts = {"us.version.battle.net"};
        w.pins.clear();
    }
    const auto r = reopenBuild(w.http, {}, keysOf(w.live), w.pins);
    REQUIRE_FALSE(r);
    CHECK(r.error().code == ExitNetwork);
}

TEST_CASE("reopenBuild uses the pinned servers without the cdns table") {
    World w;
    w.pins.front().cdns = {{"us", {"tpr/x", {"https://two.test"}}}};
    w.fake.downHosts = {"us.version.battle.net"};
    const auto r = reopenBuild(w.http, {}, keysOf(w.live), w.pins);
    REQUIRE(r);
    CHECK(r->cdn.servers == std::vector<std::string>{"https://two.test"});
}

TEST_CASE("reopenBuild refuses what is not a config key") {
    World w;
    BuildKeys keys = keysOf(w.live);
    SECTION("build config") {
        keys.buildConfig = "x";
    }
    SECTION("CDN config") {
        keys.cdnConfig = "";
    }
    const auto r = reopenBuild(w.http, {}, keys, w.pins);
    REQUIRE_FALSE(r);
    CHECK(r.error().code == ExitBuildNotUsable);
    CHECK(w.fake.requests.empty());
}

TEST_CASE("resolve --build takes a build that Blizzard no longer offers if its configs can be had") {
    World w;
    const Build old = makeBuild("B150", key('a'));
    const auto know = [&](KnownState state, std::vector<std::string> configs) {
        w.pins[0].known = {{150, "5.0.0.150", state, std::move(configs), "s2"}};
        return w.resolve(forBuild(150));
    };
    SECTION("one of two") {
        w.put("two.test", "config", old.buildKey, "", old.buildText);
        const auto r = know(KnownState::NeedsMirror, {key('7'), old.buildKey});
        REQUIRE(r);
        CHECK(r->build == 150u);
        CHECK(r->version == "5.0.0.150");
        CHECK(r->buildConfig == old.buildKey);
        CHECK(r->cdnConfig == w.live.cdnKey);
        CHECK_FALSE(r->live);
        CHECK(know(KnownState::Gone, {old.buildKey})); // The list can be out of date.
    }
    SECTION("or says why not") {
        const auto message = [&](KnownState state, std::vector<std::string> configs) {
            const auto r = know(state, std::move(configs));
            REQUIRE_FALSE(r);
            CHECK(r.error().code == ExitBuildNotUsable);
            return r.error().message;
        };
        CHECK(contains(message(KnownState::NeedsMirror, {old.buildKey}), "--mirror"));
        CHECK(contains(message(KnownState::Gone, {old.buildKey}), "no copy"));
        CHECK(contains(message(KnownState::Gone, {}), "no copy"));
        CHECK(contains(message(KnownState::Encrypted, {old.buildKey}), "encrypted"));
        CHECK(contains(message(KnownState::OldFormat, {}), "older format"));
    }
    SECTION("a server that is down is something else") {
        w.fake.downHosts = {"one.test", "two.test", "plain.test"};
        const auto r = know(KnownState::NeedsMirror, {old.buildKey});
        REQUIRE_FALSE(r);
        CHECK(r.error().code == ExitNetwork);
    }
}
