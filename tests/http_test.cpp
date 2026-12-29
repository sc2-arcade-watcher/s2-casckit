// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <string>
#include <vector>

#include "fake_http.h"

using casckit::Body;
using casckit::FetchFailure;
using casckit::HttpClient;
using Urls = std::vector<std::string>;

static const std::string A = "https://a.test/f";
static const std::string B = "https://b.test/f";

static std::string text(const Body& body) {
    return {body.begin(), body.end()};
}

TEST_CASE("urlHost") {
    CHECK(casckit::urlHost("https://a.test/x/y") == "a.test");
    CHECK(casckit::urlHost("https://a.test") == "a.test");
}

TEST_CASE("get returns the body from the first host") {
    FakeHttp fake;
    fake.answers[A] = {FakeHttp::ok("hello")};
    fake.answers[B] = {FakeHttp::ok("hello")};
    HttpClient http(fake, fastOptions());
    const auto body = http.get({A, B});
    REQUIRE(body);
    CHECK(text(*body) == "hello");
    CHECK(fake.requests == Urls{A});
}

TEST_CASE("get moves on to the next host without waiting") {
    std::vector<int> waits;
    FakeHttp fake;
    fake.answers[B] = {FakeHttp::ok("b")};
    HttpClient http(fake, fastOptions(&waits));

    SECTION("when the first is down") {
        fake.downHosts = {"a.test"};
    }
    SECTION("when the first lacks the file") {}
    SECTION("when the first has a server error") {
        fake.answers[A] = {FakeHttp::status(503)};
    }
    const auto body = http.get({A, B});
    REQUIRE(body);
    CHECK(text(*body) == "b");
    CHECK(waits.empty());
}

TEST_CASE("get retries a failing host with growing waits") {
    std::vector<int> waits;
    FakeHttp fake;
    fake.answers[A] = {FakeHttp::down(), FakeHttp::status(500), FakeHttp::ok("late")};
    HttpClient http(fake, fastOptions(&waits));
    const auto body = http.get({A});
    REQUIRE(body);
    CHECK(text(*body) == "late");
    CHECK(waits == std::vector{500, 1000});
}

TEST_CASE("get gives up after three rounds") {
    FakeHttp fake;
    fake.downHosts = {"a.test", "b.test"};
    HttpClient http(fake, fastOptions());
    const auto body = http.get({A, B});
    REQUIRE_FALSE(body);
    CHECK(body.error().failure == FetchFailure::Network);
    CHECK(body.error().detail.find("connection refused") != std::string::npos);
    CHECK(fake.requests == Urls{A, B, A, B, A, B});
}

TEST_CASE("a file missing on every host is not asked for again") {
    std::vector<int> waits;
    FakeHttp fake;
    HttpClient http(fake, fastOptions(&waits));
    const auto body = http.get({A, B});
    REQUIRE_FALSE(body);
    CHECK(body.error().failure == FetchFailure::Missing);
    CHECK(fake.requests == Urls{A, B});
    CHECK(waits.empty());
}

TEST_CASE("a refused file is missing only if another host says so") {
    FakeHttp fake;
    HttpClient http(fake, fastOptions());
    const std::string refusing = "https://one.test/a";
    const std::string other = "https://two.test/a";
    fake.answers[refusing] = {FakeHttp::status(403)};
    SECTION("the other does") {
        for (const auto& urls : {std::vector{refusing, other}, std::vector{other, refusing}}) {
            fake.requests.clear();
            const auto body = http.get(urls);
            REQUIRE_FALSE(body);
            CHECK(body.error().failure == FetchFailure::Missing);
            CHECK(fake.requests.size() == 2);
        }
    }
    SECTION("the other has the file") {
        fake.answers[other] = {FakeHttp::ok("x")};
        CHECK(http.get({refusing, other}));
    }
    SECTION("the other is down") {
        fake.downHosts = {"two.test"};
        const auto body = http.get({refusing, other});
        REQUIRE_FALSE(body);
        CHECK(body.error().failure == FetchFailure::Network);
    }
    SECTION("there is no other") {
        const auto body = http.get({refusing});
        REQUIRE_FALSE(body);
        CHECK(body.error().failure == FetchFailure::Network);
    }
}

TEST_CASE("a file is not called missing while a host cannot be asked") {
    FakeHttp fake;
    fake.downHosts = {"b.test"};
    HttpClient http(fake, fastOptions());
    const auto body = http.get({A, B});
    REQUIRE_FALSE(body);
    CHECK(body.error().failure == FetchFailure::Network);
    CHECK(fake.requests == Urls{A, B, B, B});
}

TEST_CASE("a body that fails the check is taken from another host") {
    FakeHttp fake;
    fake.answers[A] = {FakeHttp::ok("bad")};
    fake.answers[B] = {FakeHttp::ok("good")};
    HttpClient http(fake, fastOptions());
    const auto check = [](const Body& b) { return text(b) == "good"; };
    const auto body = http.get({A, B}, check);
    REQUIRE(body);
    CHECK(text(*body) == "good");

    const auto none = http.get({A}, check);
    REQUIRE_FALSE(none);
    CHECK(none.error().failure == FetchFailure::Damaged);
}

TEST_CASE("probe asks for one byte") {
    FakeHttp fake;
    fake.answers[A] = {FakeHttp::ok("a long file")};
    HttpClient http(fake, fastOptions());
    CHECK(http.probe({A}));
    CHECK(fake.rangeRequests == Urls{A});
    const auto missing = http.probe({B});
    REQUIRE_FALSE(missing);
    CHECK(missing.error().failure == FetchFailure::Missing);
}

TEST_CASE("probeAll keeps the order and at most two requests per host") {
    FakeHttp fake;
    fake.latency = std::chrono::milliseconds(2);
    std::vector<Urls> files;
    for (int i = 0; i < 40; ++i) {
        const std::string name = "/f" + std::to_string(i);
        files.push_back({"https://a.test" + name, "https://b.test" + name});
        if (i != 7) {
            fake.answers[files.back()[0]] = {FakeHttp::ok("x")};
            fake.answers[files.back()[1]] = {FakeHttp::ok("x")};
        }
    }
    HttpClient http(fake, fastOptions());
    const auto results = http.probeAll(files);
    REQUIRE(results.size() == 40);
    for (int i = 0; i < 40; ++i)
        CHECK(results[static_cast<std::size_t>(i)].has_value() == (i != 7));
    // Both hosts share the work.
    CHECK(fake.maxOpen["a.test"] == 2);
    CHECK(fake.maxOpen["b.test"] == 2);
}

TEST_CASE("probeAll of nothing") {
    FakeHttp fake;
    HttpClient http(fake, fastOptions());
    CHECK(http.probeAll({}).empty());
}

TEST_CASE("getRange returns the bytes asked for") {
    FakeHttp fake;
    fake.answers[A] = {FakeHttp::ok("0123456789")};
    HttpClient http(fake, fastOptions());
    const auto body = http.getRange({A}, {2, 5});
    REQUIRE(body);
    CHECK(text(*body) == "234");
}

TEST_CASE("getRange refuses other bytes than asked for") {
    FakeHttp fake;
    HttpClient http(fake, fastOptions());
    SECTION("when the server ignores the range") {
        fake.answers[A] = {FakeHttp::ok("0123456789")};
        fake.ignoreRanges = true;
    }
    SECTION("when the file is too short") {
        fake.answers[A] = {FakeHttp::ok("0123")};
    }
    const auto body = http.getRange({A}, {2, 5});
    REQUIRE_FALSE(body);
    CHECK(body.error().failure == FetchFailure::Damaged);
}

TEST_CASE("getRange fetches a long range in pieces") {
    FakeHttp fake;
    fake.answers[A] = {FakeHttp::ok("0123456789")};
    casckit::HttpOptions options = fastOptions();
    options.pieceSize = 3;
    HttpClient http(fake, options);

    SECTION("whose end is part of a piece") {
        const auto body = http.getRange({A}, {1, 9}, [](const Body& b) { return b.size() == 8; });
        REQUIRE(body);
        CHECK(text(*body) == "12345678");
        CHECK(fake.requests == Urls{A, A, A});
    }
    SECTION("and takes them all from another host if the whole is wrong") {
        fake.answers[B] = {FakeHttp::ok("abcdefghij")};
        const auto body =
            http.getRange({A, B}, {0, 6}, [](const Body& b) { return b.front() == 'a'; });
        REQUIRE(body);
        CHECK(text(*body) == "abcdef");
        CHECK(fake.requests == Urls{A, A, B, B});
    }
    SECTION("and gives up if the whole stays wrong") {
        const auto body = http.getRange({A}, {0, 6}, [](const Body&) { return false; });
        REQUIRE_FALSE(body);
        CHECK(body.error().failure == FetchFailure::Damaged);
        CHECK(fake.requests.size() == 6);
    }
    SECTION("and stops at a piece that cannot be had") {
        const auto body = http.getRange({A}, {5, 15});
        REQUIRE_FALSE(body);
        CHECK(body.error().failure == FetchFailure::Damaged);
    }
}

TEST_CASE("getAll hands over every body once, one at a time") {
    FakeHttp fake;
    fake.latency = std::chrono::milliseconds(2);
    std::vector<casckit::Download> downloads;
    for (std::size_t i = 0; i < 40; ++i) {
        const std::string name = "/f" + std::to_string(i);
        downloads.push_back({{"https://a.test" + name, "https://b.test" + name}, {}});
        for (const std::string& url : downloads.back().urls)
            fake.answers[url] = {FakeHttp::ok(std::to_string(i) + "-tail")};
        if (i % 2 == 1)
            downloads.back().range = {{0, std::to_string(i).size()}};
    }
    HttpClient http(fake, fastOptions());
    std::vector<std::string> bodies(40);
    std::atomic<int> inside = 0;
    int most = 0;
    int calls = 0;
    const auto result = http.getAll(
        downloads, [](std::size_t, const Body&) { return true; },
        [&](std::size_t i, Body body) {
            most = std::max(most, ++inside);
            bodies[i] = text(body);
            ++calls;
            --inside;
            return true;
        });
    CHECK(result);
    CHECK(calls == 40);
    CHECK(most == 1);
    for (std::size_t i = 0; i < 40; ++i)
        CHECK(bodies[i] == std::to_string(i) + (i % 2 == 1 ? "" : "-tail"));
    CHECK(fake.maxOpen["a.test"] == 2);
    CHECK(fake.maxOpen["b.test"] == 2);
}

TEST_CASE("getAll checks each body and tries another host") {
    FakeHttp fake;
    fake.answers[A] = {FakeHttp::ok("bad")};
    fake.answers[B] = {FakeHttp::ok("good")};
    HttpClient http(fake, fastOptions());
    std::string got;
    const auto result = http.getAll(
        {{{A, B}, {}}}, [](std::size_t, const Body& body) { return text(body) == "good"; },
        [&](std::size_t, Body body) {
            got = text(body);
            return true;
        });
    CHECK(result);
    CHECK(got == "good");
}

TEST_CASE("getAll ends early") {
    FakeHttp fake;
    std::vector<casckit::Download> downloads;
    for (int i = 0; i < 100; ++i) {
        downloads.push_back({{"https://a.test/f" + std::to_string(i)}, {}});
        fake.answers[downloads.back().urls[0]] = {FakeHttp::ok("x")};
    }
    HttpClient http(fake, fastOptions());
    int used = 0;
    bool goOn = true;
    const auto run = [&] {
        return http.getAll(
            downloads, [](std::size_t, const Body&) { return true; },
            [&](std::size_t, Body) {
                ++used;
                return goOn;
            });
    };
    SECTION("at the first file that cannot be had, with its error") {
        fake.answers.erase(downloads[0].urls[0]);
        const auto result = run();
        REQUIRE_FALSE(result);
        CHECK(result.error().failure == FetchFailure::Missing);
        CHECK(result.error().detail.find("/f0:") != std::string::npos);
        CHECK(used < 100);
    }
    SECTION("when told to, without an error") {
        goOn = false;
        CHECK(run());
        CHECK(used == 1);
    }
}

TEST_CASE("plain-http servers are asked only for what the others do not have") {
    FakeHttp fake;
    HttpClient http(fake, fastOptions());
    std::vector<casckit::Download> downloads;
    for (int i = 0; i < 9; ++i) {
        const std::string name = "/" + std::to_string(i);
        for (const std::string host : {"https://a.test", "https://b.test", "http://c.test"})
            if (i < 8 || host == "http://c.test")
                fake.answers[host + name] = {FakeHttp::ok("x")};
        downloads.push_back({{"https://a.test" + name, "https://b.test" + name,
                              "http://c.test" + name},
                             {}});
    }
    std::size_t got = 0;
    const auto done = http.getAll(
        downloads, [](std::size_t, const Body&) { return true; },
        [&](std::size_t, const Body&) { return ++got > 0; });
    CHECK(done);
    CHECK(got == 9u);
    CHECK(fake.maxOpen["c.test"] == 1);
    CHECK(std::ranges::count_if(fake.requests, [](const std::string& url) {
              return url.starts_with("http://");
          }) == 1);
}

TEST_CASE("getAll reports a file without a server") {
    FakeHttp fake;
    HttpClient http(fake, fastOptions());
    const auto accept = [](std::size_t, const Body&) { return true; };
    const auto use = [](std::size_t, Body) { return true; };
    CHECK_FALSE(http.getAll({{{}, {}}}, accept, use));
    CHECK(http.getAll({}, accept, use));
}
