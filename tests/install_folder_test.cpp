// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include <whiteout/storages/casc/raw_store_writer.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "fixtures.h"
#include "install_folder.h"
#include "ngdp_text.h"

namespace fs = std::filesystem;
using casckit::FolderKind;
using casckit::InstallMarker;

namespace {

const InstallMarker marker{12345,
                           "5.0.1.12345",
                           "0123456789abcdef0123456789abcdef",
                           "fedcba9876543210fedcba9876543210",
                           "plPL",
                           "enUS"};

void put(const fs::path& path, const std::string& content = "x") {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << content;
}

std::string contentOf(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

void createStore(const fs::path& folder) {
    const std::u8string text = folder.u8string();
    REQUIRE(whiteout::storages::casc::RawStoreWriter::create(
        std::string(text.begin(), text.end())));
}

void checkNew(const fs::path& folder) {
    const auto kind = casckit::inspectFolder(folder);
    REQUIRE(kind);
    CHECK(*kind == FolderKind::New);
}

void checkRefused(const fs::path& folder, const std::string& why) {
    const auto kind = casckit::inspectFolder(folder);
    REQUIRE_FALSE(kind);
    INFO(kind.error());
    CHECK(kind.error().find(why) != std::string::npos);
    // What inspectFolder() refuses is not touched.
    CHECK_FALSE(casckit::clearLeftovers(folder).empty());
}

/// False where the user may not make links, as on Windows by default.
bool link(const fs::path& target, const fs::path& name) {
    std::error_code error;
    fs::create_directory_symlink(target, name, error);
    return !error;
}

} // namespace

TEST_CASE("a missing or empty folder is new") {
    const TempFolder folder;
    checkNew(folder.path);
    checkNew(folder.path / "a" / "b");
    CHECK(casckit::clearLeftovers(folder.path / "a") == "");
    CHECK_FALSE(fs::exists(folder.path / "a"));
    CHECK(fs::exists(folder.path));
}

TEST_CASE("what RawStoreWriter::create() leaves is new and can be cleared") {
    const TempFolder folder;
    createStore(folder.path);
    REQUIRE(fs::exists(folder.path / "SC2Data"));
    checkNew(folder.path);
    CHECK(casckit::clearLeftovers(folder.path) == "");
    CHECK(fs::is_empty(folder.path));
    createStore(folder.path);
}

TEST_CASE("the empty data folder of Heroes of the Storm is a leftover too") {
    const TempFolder folder;
    fs::create_directories(folder.path / "HeroesData" / "data");
    REQUIRE(casckit::inspectFolder(folder.path) == casckit::FolderKind::New);
    CHECK(casckit::clearLeftovers(folder.path) == "");
    CHECK(fs::is_empty(folder.path));
}

TEST_CASE("nested empty folders and a temporary marker are leftovers") {
    const TempFolder folder;
    fs::create_directories(folder.path / "SC2Data" / "a" / "b" / "c");
    fs::create_directories(folder.path / "SC2Data" / "d");
    put(folder.path / "casckit-install.txt.tmp");
    checkNew(folder.path);
    CHECK(fs::exists(folder.path / "SC2Data" / "a" / "b" / "c"));
    CHECK(casckit::clearLeftovers(folder.path) == "");
    CHECK(fs::is_empty(folder.path));
}

TEST_CASE("a file deep inside SC2Data without a marker is refused and kept") {
    const TempFolder folder;
    fs::create_directories(folder.path / "SC2Data" / "empty");
    put(folder.path / "SC2Data" / "data" / "a" / "data.000");
    put(folder.path / "casckit-install.txt.tmp");
    checkRefused(folder.path, "'SC2Data/data/a/data.000'; choose a new or empty folder");
    CHECK(fs::exists(folder.path / "SC2Data" / "data" / "a" / "data.000"));
    CHECK(fs::exists(folder.path / "SC2Data" / "empty"));
    CHECK(fs::exists(folder.path / "casckit-install.txt.tmp"));
}

TEST_CASE("a folder with a marker and no .build.info is unfinished") {
    const TempFolder folder;
    createStore(folder.path);
    REQUIRE(casckit::writeMarker(folder.path, marker) == "");
    put(folder.path / "SC2Data" / "data" / "data.000");
    const auto kind = casckit::inspectFolder(folder.path);
    REQUIRE(kind);
    CHECK(*kind == FolderKind::Unfinished);
    CHECK(casckit::clearLeftovers(folder.path) == "it holds an unfinished install");
    CHECK(fs::exists(folder.path / "casckit-install.txt"));
}

TEST_CASE("a folder with a finished install is refused") {
    const TempFolder folder;
    put(folder.path / ".build.info");
    checkRefused(folder.path, "it holds a finished install");
    REQUIRE(casckit::writeMarker(folder.path, marker) == "");
    checkRefused(folder.path, "it holds a finished install");
}

TEST_CASE("a folder with only program files is refused") {
    for (const char* name : {"Versions", "Support64", "Support"}) {
        const TempFolder folder;
        put(folder.path / name / "a.dll");
        checkRefused(folder.path, "only program files, from --client-files-only");
        fs::create_directory(folder.path / "SC2Data");
        checkRefused(folder.path, std::string("such as '") + name + "'");
    }
}

TEST_CASE("a folder with other files is refused and names one") {
    for (const char* name : {"readme.txt", ".build.info.tmp", "Versions"}) {
        const TempFolder folder;
        put(folder.path / name);
        checkRefused(folder.path, std::string("such as '") + name + "'");
        CHECK(fs::exists(folder.path / name));
    }
    // Names of leftovers on things of the wrong type.
    for (const char* name : {"casckit-install.txt", "casckit-install.txt.tmp"}) {
        const TempFolder folder;
        fs::create_directory(folder.path / name);
        checkRefused(folder.path, std::string("such as '") + name + "'");
    }
    const TempFolder folder;
    put(folder.path / "SC2Data");
    checkRefused(folder.path, "such as 'SC2Data'");
}

TEST_CASE("symbolic links inside the folder are not followed") {
    const TempFolder folder;
    const TempFolder elsewhere;
    fs::create_directory(elsewhere.path / "empty");
    if (!link(elsewhere.path, folder.path / "SC2Data"))
        SKIP("cannot make symbolic links");
    checkRefused(folder.path, "such as 'SC2Data'");
    fs::remove(folder.path / "SC2Data");
    fs::create_directory(folder.path / "SC2Data");
    REQUIRE(link(elsewhere.path, folder.path / "SC2Data" / "link"));
    checkRefused(folder.path, "such as 'SC2Data/link'");
    CHECK(fs::exists(elsewhere.path / "empty"));
}

TEST_CASE("what is not a folder is refused") {
    const TempFolder folder;
    put(folder.path / "file");
    checkRefused(folder.path / "file", "it is not a folder");
    if (link(folder.path / "nothing", folder.path / "dangling"))
        checkRefused(folder.path / "dangling", "it is not a folder");
}

#ifndef _WIN32
TEST_CASE("a folder that cannot be read is refused") {
    const TempFolder folder;
    checkRefused(folder.path / std::string(5000, 'a'), "cannot read the folder");
    fs::create_directories(folder.path / "SC2Data" / "closed");
    fs::permissions(folder.path / "SC2Data" / "closed", fs::perms::none);
    std::error_code error;
    const fs::directory_iterator probe(folder.path / "SC2Data" / "closed", error);
    if (error) // Not for root.
        checkRefused(folder.path, "cannot read the folder");
    fs::permissions(folder.path / "SC2Data" / "closed", fs::perms::owner_all);
}

TEST_CASE("clearLeftovers says what it cannot remove") {
    const TempFolder folder;
    fs::create_directories(folder.path / "SC2Data" / "data");
    fs::permissions(folder.path / "SC2Data", fs::perms::owner_read | fs::perms::owner_exec);
    const std::string problem = casckit::clearLeftovers(folder.path);
    std::error_code gone; // Root removes it all the same.
    fs::permissions(folder.path / "SC2Data", fs::perms::owner_all, gone);
    if (problem.empty())
        SKIP("permissions do not stop this user");
    CHECK(problem.find("cannot remove 'SC2Data/data'") != std::string::npos);
}
#endif

TEST_CASE("a marker is read back as it was written") {
    const TempFolder folder;
    put(folder.path / "casckit-install.txt.tmp", "left by a killed run");
    REQUIRE(casckit::writeMarker(folder.path, marker) == "");
    CHECK_FALSE(fs::exists(folder.path / "casckit-install.txt.tmp"));
    CHECK(contentOf(folder.path / "casckit-install.txt").starts_with("# casckit"));
    const auto read = casckit::readMarker(folder.path);
    REQUIRE(read);
    CHECK(*read == marker);
}

TEST_CASE("a marker names the product, and one of an early install means China") {
    const TempFolder folder;
    InstallMarker global = marker;
    global.product = "s2";
    REQUIRE(casckit::writeMarker(folder.path, global) == "");
    CHECK(casckit::readMarker(folder.path)->product == "s2");

    std::string text = contentOf(folder.path / "casckit-install.txt");
    const std::string line = "product = s2\n";
    REQUIRE(text.find(line) != std::string::npos);
    put(folder.path / "casckit-install.txt", text + line);
    CHECK_FALSE(casckit::readMarker(folder.path));
    text.erase(text.find(line), line.size());
    put(folder.path / "casckit-install.txt", text + "product = wow\n");
    CHECK_FALSE(casckit::readMarker(folder.path));
    put(folder.path / "casckit-install.txt", text);
    REQUIRE(casckit::readMarker(folder.path));
    CHECK(casckit::readMarker(folder.path)->product == "s2c");
}

TEST_CASE("a marker can say what the install was left without") {
    const TempFolder folder;
    InstallMarker less = marker;
    less.leftOut = "size patch-index patch";
    REQUIRE(casckit::writeMarker(folder.path, less) == "");
    CHECK(casckit::readMarker(folder.path)->leftOut == "size patch-index patch");
    less.leftOut = "size Support64/SC2Editor_x64.exe";
    REQUIRE(casckit::writeMarker(folder.path, less) == "");
    less.leftOut = "size patch-index download patch-config patch";
    less.ownBuildConfig = "00112233445566778899aabbccddeeff";
    REQUIRE(casckit::writeMarker(folder.path, less) == "");
    CHECK(casckit::readMarker(folder.path) == less);
    CHECK(casckit::clientConfigOf(less) == less.ownBuildConfig);
    CHECK(casckit::clientConfigOf(marker) == marker.buildConfig);
    CHECK(casckit::buildInfoText(less, "x", {}).contains("|1|" + less.ownBuildConfig + "|"));
    less.ownBuildConfig = "../x";
    CHECK_FALSE(casckit::writeMarker(folder.path, less).empty());
    less.ownBuildConfig.clear();
    less.leftOut = "Support64/../../x";
    CHECK_FALSE(casckit::writeMarker(folder.path, less).empty());
    less.leftOut = "size root";
    CHECK_FALSE(casckit::writeMarker(folder.path, less).empty());
}

TEST_CASE("writeMarker refuses what could not be read back") {
    const TempFolder folder;
    InstallMarker bad = marker;
    bad.version = "1.0\nbuild = 2";
    CHECK_FALSE(casckit::writeMarker(folder.path, bad).empty());
    CHECK(fs::is_empty(folder.path));
}

TEST_CASE("writeMarker says when it cannot write") {
    const TempFolder folder;
    CHECK(casckit::writeMarker(folder.path / "missing", marker) ==
          "cannot write casckit-install.txt.tmp");
    fs::create_directories(folder.path / "casckit-install.txt" / "a");
    CHECK(casckit::writeMarker(folder.path, marker).starts_with(
        "cannot write casckit-install.txt: "));
}

TEST_CASE("readMarker refuses missing, repeated and bad fields") {
    const TempFolder folder;
    const auto missing = casckit::readMarker(folder.path);
    REQUIRE_FALSE(missing);
    CHECK(missing.error().find("there is no such file") != std::string::npos);

    REQUIRE(casckit::writeMarker(folder.path, marker) == "");
    const std::string good = contentOf(folder.path / "casckit-install.txt");
    const auto check = [&](const std::string& text, const std::string& why) {
        put(folder.path / "casckit-install.txt", text);
        const auto read = casckit::readMarker(folder.path);
        INFO(text);
        REQUIRE_FALSE(read);
        CHECK(read.error().find(why) != std::string::npos);
    };
    const auto lineStart = [&](const std::string& key) { return good.find("\n" + key + " =") + 1; };
    for (const std::string key :
         {"version", "build", "build-config", "cdn-config", "text-locale", "asset-locale"}) {
        std::string text = good;
        const std::size_t at = lineStart(key);
        const std::string line = text.substr(at, text.find('\n', at) + 1 - at);
        check(good + line, "more than one '" + key + "' line");
        text.erase(at, line.size());
        check(text, "no '" + key + "' line");
    }
    const std::pair<std::string, std::string> bad[] = {
        {"version", ""},
        {"version", "1.0/../x"},
        {"build", ""},
        {"build", "-1"},
        {"build", "+1"},
        {"build", "12a"},
        {"build", "4294967296"},
        {"build-config", "0123456789ABCDEF0123456789ABCDEF"},
        {"cdn-config", "../etc"},
        {"text-locale", "en"},
        {"asset-locale", "en/S"},
    };
    for (const auto& [key, value] : bad) {
        std::string text = good;
        const std::size_t at = lineStart(key);
        text.replace(at, text.find('\n', at) - at, key + " = " + value);
        check(text, "its '" + key + "' is not valid");
    }
}

TEST_CASE("spaceProblem compares the free space with what is needed") {
    const auto free = [](std::uint64_t bytes) {
        return [bytes](const fs::path&) -> std::expected<std::uint64_t, std::string> {
            return bytes;
        };
    };
    CHECK(casckit::spaceProblem("x", 2'000'000, free(2'000'000)) == "");
    CHECK(casckit::spaceProblem("x", 2'000'000, free(1'500'000)) ==
          "not enough free space: 2.0 MB needed, 1.5 MB free");
    const auto fails = [](const fs::path&) -> std::expected<std::uint64_t, std::string> {
        return std::unexpected("no disk");
    };
    CHECK(casckit::spaceProblem("x", 2'000'000, fails) ==
          "cannot tell if there is room for 2.0 MB: no disk");
}

TEST_CASE("freeSpace asks the nearest existing parent of a missing folder") {
    const TempFolder folder;
    const auto there = casckit::freeSpace(folder.path);
    REQUIRE(there);
    CHECK(*there > 0u);
    const auto missing = casckit::freeSpace(folder.path / "a" / "b");
    REQUIRE(missing);
    CHECK(*missing > 0u);
    CHECK_FALSE(fs::exists(folder.path / "a"));
#ifndef _WIN32
    CHECK_FALSE(casckit::freeSpace(folder.path / std::string(5000, 'a')));
#endif
}

TEST_CASE("buildInfoText is one row for the build") {
    const std::string text =
        casckit::buildInfoText(marker, "tpr/sc2", casckit::offlineServers());
    CHECK(text.ends_with("\n"));
    const auto table = casckit::VersionTable::parse(text);
    REQUIRE(table);
    REQUIRE(table->rowCount() == 1u);
    const std::pair<const char*, std::string> cells[] = {
        {"Branch", "us"},
        {"Active", "1"},
        {"Build Key", marker.buildConfig},
        {"CDN Key", marker.cdnConfig},
        {"Install Key", ""},
        {"IM Size", ""},
        {"CDN Path", "tpr/sc2"},
        {"CDN Hosts", "0.0.0.0"},
        {"CDN Servers", "http://0.0.0.0:9/"},
        {"Tags", "Windows US? enUS speech?:Windows US? plPL text?"},
        {"Armadillo", ""},
        {"Last Activated", ""},
        {"Version", "5.0.1.12345"},
        {"KeyRing", ""},
        {"Product", ""},
    };
    for (const auto& [column, value] : cells) {
        INFO(column);
        CHECK(table->cell(0, column) == value);
    }
}
