// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "client_files.h"
#include "fixtures.h"

namespace fs = std::filesystem;
using casckit::ClientFile;
using casckit::selectClientFiles;
using whiteout::storages::casc::InstallManifest;

TEST_CASE("selectClientFiles takes the Windows programs and the login browser") {
    const auto manifest = InstallManifest::open(
        makeInstallManifest({{"Versions/Base1/SC2_x64.exe", keyNumber(1), 10, true},
                             {"Support64\\sub\\a.dll", keyNumber(2), 20, true},
                             {"Support/b.dll", keyNumber(3), 30, true},
                             {"Support\\BlizzardBrowser\\c.exe", keyNumber(6), 60, true},
                             {"Support/BlizzardBrowser2/d.exe", keyNumber(7), 70, true},
                             {"Versions/Base1/SC2.app", keyNumber(4), 40, false},
                             {"readme.txt", keyNumber(5), 50, true}}));
    REQUIRE(manifest);
    const auto files = selectClientFiles(*manifest);
    REQUIRE(files);
    REQUIRE(files->size() == 3);
    CHECK((*files)[0].path == "Versions/Base1/SC2_x64.exe");
    CHECK((*files)[0].cKey == keyNumber(1));
    CHECK((*files)[0].size == 10);
    CHECK((*files)[1].path == "Support64/sub/a.dll");
    CHECK((*files)[2].path == "Support/BlizzardBrowser/c.exe");
}

TEST_CASE("selectClientFiles knows the program of Heroes of the Storm") {
    const auto manifest = InstallManifest::open(makeInstallManifest(
        {{"Versions/Base1/HeroesOfTheStorm_x64.exe", keyNumber(1), 10, true}}));
    REQUIRE(manifest);
    REQUIRE(selectClientFiles(*manifest));
    CHECK(casckit::isClientProgram(selectClientFiles(*manifest)->front()));
}

TEST_CASE("selectClientFiles needs the 64-bit client") {
    const auto manifest = InstallManifest::open(
        makeInstallManifest({{"Versions/Base1/SC2.exe", keyNumber(1), 10, true},
                             {"Versions/Base1/SC2_x64.exe", keyNumber(1), 10, false}}));
    REQUIRE(manifest);
    CHECK_FALSE(selectClientFiles(*manifest));
}

TEST_CASE("selectClientFiles refuses paths that are not plain") {
    for (const char* path :
         {"Support64/../../a.dll", "Support64/./a.dll", "Support64//a.dll", "Support64/",
          "Support64/a.dll:x", "Support64/.. /a.dll", "Support64\\..\\a.dll", "Support64/a\n"}) {
        INFO(path);
        const auto manifest = InstallManifest::open(
            makeInstallManifest({{"Versions/Base1/SC2_x64.exe", keyNumber(1), 10, true},
                                 {path, keyNumber(2), 20, true}}));
        REQUIRE(manifest);
        const auto files = selectClientFiles(*manifest);
        REQUIRE_FALSE(files);
        CHECK(files.error().find("unsafe path") != std::string::npos);
    }
}

TEST_CASE("a client file is staged and then placed") {
    const TempFolder folder;
    const Bytes content = bytesOf("program");
    const ClientFile file{"Support64/sub/a.dll", casckit::md5(content), 7};
    const fs::path path = folder.path / "Support64" / "sub" / "a.dll";
    CHECK_FALSE(casckit::hasClientFile(folder.path, file));
    CHECK_FALSE(casckit::hasStagedFile(folder.path, file));
    CHECK(casckit::placeClientFile(folder.path, file) != "");

    CHECK(casckit::stageClientFile(folder.path, file, bytesOf("garbage")) != "");
    CHECK(fs::is_empty(folder.path));

    // A damaged file of the same size is noticed, and stays until the new one is placed.
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << "pr0gram";
    REQUIRE(casckit::stageClientFile(folder.path, file, content) == "");
    CHECK(casckit::hasStagedFile(folder.path, file));
    CHECK_FALSE(casckit::hasClientFile(folder.path, file));
    REQUIRE(casckit::placeClientFile(folder.path, file) == "");
    CHECK(casckit::hasClientFile(folder.path, file));
    CHECK_FALSE(casckit::hasStagedFile(folder.path, file));
    CHECK_FALSE(fs::exists(folder.path / "Support64" / "sub" / "a.dll.part"));
}

TEST_CASE("stageClientFile reports a folder it cannot create") {
    const TempFolder folder;
    std::ofstream(folder.path / "Support64") << "a file";
    const Bytes content = bytesOf("program");
    const ClientFile file{"Support64/a.dll", casckit::md5(content), 7};
    CHECK(casckit::stageClientFile(folder.path, file, content) != "");
}
