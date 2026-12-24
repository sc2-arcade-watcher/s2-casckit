// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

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
