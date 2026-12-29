// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "fake_http.h"
#include "fixtures.h"
#include "http.h"
#include "mirror.h"

namespace fs = std::filesystem;
using namespace casckit;

namespace {

const std::string kHost = "https://one.test/tpr/x/";

std::string hex(std::uint8_t n) {
    return toHex(keyNumber(n));
}

/// `<kind>/ab/cd/<name>`
std::string placeOf(const std::string& kind, const std::string& name) {
    return kind + "/" + name.substr(0, 2) + "/" + name.substr(2, 2) + "/" + name;
}

void put(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

std::string text(const std::optional<Body>& body) {
    return body ? std::string(body->begin(), body->end()) : "(none)";
}

} // namespace

TEST_CASE("a mirror finds files by the end of their address") {
    const TempFolder folder;
    put(folder.path / placeOf("data", hex(1)), "a blob");
    put(folder.path / placeOf("data", hex(2) + ".index"), "an index");
    put(folder.path / placeOf("data", hex(3) + ".part"), "half a file");
    put(folder.path / placeOf("config", hex(4)), "a config");
    put(folder.path / placeOf("patch", hex(5)), "a patch file");
    const auto mirror = Mirror::open({folder.path});
    REQUIRE(mirror);
    CHECK(mirror->fileCount() == 2u);

    CHECK(text(mirror->read(kHost + placeOf("data", hex(1)))) == "a blob");
    CHECK(text(mirror->read(kHost + placeOf("data", hex(1)), ByteRange{2, 4})) == "bl");
    CHECK(text(mirror->read(kHost + placeOf("data", hex(1)), ByteRange{2, 7})) == "(none)");
    CHECK(text(mirror->read(kHost + placeOf("data", hex(2) + ".index"))) == "an index");
    CHECK(text(mirror->read(kHost + placeOf("config", hex(4)))) == "a config");
    CHECK(text(mirror->read(kHost + placeOf("patch", hex(5)))) == "a patch file");
    CHECK(text(mirror->read(kHost + placeOf("data", hex(3)))) == "(none)");
    CHECK(text(mirror->read(kHost + placeOf("data", hex(4)))) == "(none)");
    CHECK(text(mirror->read("https://one.test/v2/products/s2/versions")) == "(none)");
    CHECK(mirror->has(kHost + placeOf("data", hex(1))));
    CHECK_FALSE(mirror->has(kHost + placeOf("data", hex(2))));
}

TEST_CASE("several mirrors are one, and a folder can have archives only") {
    const TempFolder folder;
    put(folder.path / "a" / placeOf("data", hex(1) + ".index"), "index");
    put(folder.path / "a" / placeOf("data", hex(2) + ".index"), "index without its archive");
    put(folder.path / "a" / placeOf("data", hex(3)), "no archive");
    put(folder.path / "b" / placeOf("data", hex(1)).substr(5), "archive");
    const auto mirror = Mirror::open({folder.path / "a", folder.path / "b"});
    REQUIRE(mirror);
    CHECK(mirror->archives() == std::vector<std::string>{hex(1)});
    CHECK(text(mirror->read(kHost + placeOf("data", hex(1)))) == "archive");
}

TEST_CASE("a folder that is no mirror is refused") {
    const TempFolder folder;
    fs::create_directories(folder.path / "SC2Data");
    CHECK_FALSE(Mirror::open({folder.path}));
    CHECK_FALSE(Mirror::open({folder.path / "missing"}));
    CHECK_FALSE(Mirror::open({fs::path()}));
}

TEST_CASE("downloads come from the mirror if it has them in good order") {
    const TempFolder folder;
    const std::string place = placeOf("data", hex(1));
    put(folder.path / place, "from the mirror");
    FakeHttp fake;
    HttpClient http(fake, fastOptions());
    http.useMirror(std::make_shared<Mirror>(*Mirror::open({folder.path})));
    const std::vector<std::string> urls{kHost + place};
    fake.answers[urls[0]] = {FakeHttp::ok("from the server")};

    CHECK(text(*http.get(urls)) == "from the mirror");
    CHECK(text(*http.getRange(urls, {5, 8})) == "the");
    CHECK(http.probe(urls));
    CHECK(fake.requests.empty());

    const auto isServers = [](const Body& body) { return text(body).ends_with("server"); };
    CHECK(text(*http.get(urls, isServers)) == "from the server");
    CHECK(text(*http.getRange(urls, {0, 15}, isServers)) == "from the server");
    CHECK(fake.requests.size() == 2u);

    http.useMirror(nullptr);
    CHECK(text(*http.get(urls)) == "from the server");
}

TEST_CASE("a download can have a copy in the mirror that is stored in another way") {
    const TempFolder folder;
    put(folder.path / placeOf("data", hex(1)), "blob");
    FakeHttp fake;
    HttpClient http(fake, fastOptions());
    http.useMirror(std::make_shared<Mirror>(*Mirror::open({folder.path})));
    const std::string archive = kHost + placeOf("data", hex(9));
    fake.answers[archive] = {FakeHttp::ok("xxBLOBxx")};
    const std::vector<Download> downloads{
        {{archive}, ByteRange{2, 6}, placeOf("data", hex(1))}};
    std::string got;
    const auto run = [&](const std::string& wanted) {
        REQUIRE(http.getAll(
            downloads, [&](std::size_t, const Body& body) { return text(body) == wanted; },
            [&](std::size_t, const Body& body) {
                got = text(body);
                return true;
            }));
    };
    run("blob");
    CHECK(got == "blob");
    CHECK(fake.requests.empty());
    run("BLOB"); // The copy is damaged.
    CHECK(got == "BLOB");
    CHECK(fake.requests.size() == 1u);
}
