// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

#include <whiteout/storages/casc/raw_store_writer.h>

#include "folder_lock.h"
#include "made_up_build.h"
#include "ngdp_text.h"
#include "update.h"
#include "verify.h"

namespace {

/// An install of build 300 with German texts, and a server that has build 301 as well.
struct Install : World {
    TempFolder temp;
    std::string folder = (temp.path / "game").string();
    std::string newFile = "new.xml";
    std::string newExe = "Versions/Base301/SC2_x64.exe";

    Install() : World(kEnough) {
        REQUIRE(run({folder, "--text-locale", "deDE", "--no-verify"}) == ExitOk);
        std::erase_if(programs, [](const InstallFile& file) { return file.path == kExePath; });
        addProgram(newExe, "the program of 301", Place::Unlisted);
        addProgram("Support64/a.dll", "library a, newer", Place::Loose);
        addGameFile("mods/a.sc2mod/base.sc2data", newFile, Place::Loose);
        publish(301);
        setLive(301);
        fake.requests.clear();
    }

    int update(const Args& more = {}) {
        Args args{folder};
        args.insert(args.end(), more.begin(), more.end());
        return run(args, runUpdate);
    }

    std::string read(const std::string& path) const {
        return textOf(readFile(fs::path(folder) / path));
    }
    void write(const std::string& path, const std::string& content) const {
        std::ofstream(fs::path(folder) / path, std::ios::binary) << content;
    }
    void replaceInfo(const std::string& from, const std::string& to) const {
        std::string info = read(".build.info");
        REQUIRE(contains(info, from));
        write(".build.info", info.replace(info.find(from), from.size(), to));
    }

    bool has(std::uint32_t number) const {
        const Pin& pin = *pins[0].find(number);
        return contains(read(".build.info"), "|" + pin.buildConfig + "|") &&
               contains(read("casckit-install.txt"), "build = " + std::to_string(number) + "\n");
    }

    /// Whether build 300 is still there, complete, and with its own programs.
    void checkOld() const {
        CHECK(has(300));
        CHECK(read(kExePath) == "the program");
        CHECK(read("Support64/a.dll") == "library a");
        std::ostringstream report;
        const int code = runVerify({folder}, false, report, report);
        INFO(report.str());
        CHECK(code == ExitOk);
    }

    /// Change a byte of the install manifest of build 300 in the store.
    void damageManifest() const {
        const Pin& pin = *pins[0].find(300);
        const auto config = ConfigText::parse(
            textOf(readFile(fs::path(folder) / "SC2Data" / "config" / pin.buildConfig.substr(0, 2) /
                            pin.buildConfig.substr(2, 2) / pin.buildConfig)));
        const Key eKey = *keyFromHex(config.words("install")[1]);
        // In a data file the header of a blob begins with its reversed key, and takes 30 bytes.
        const std::string reversed(eKey.rbegin(), eKey.rend());
        std::string data = read("SC2Data/data/data.000");
        const std::size_t at = data.find(reversed);
        REQUIRE(at != std::string::npos);
        data[at + 30 + 20] ^= 1;
        write("SC2Data/data/data.000", data);
    }

    /// Whether anything was asked for that is not an index or a config.
    bool askedForData() const {
        return std::ranges::any_of(fake.requests, [](const std::string& address) {
            return contains(address, "/data/") && !address.ends_with(".index");
        });
    }
};

} // namespace

TEST_CASE("parseUpdateArgs") {
    const auto options =
        parseUpdateArgs({"folder", "--build", "300", "--cdn-region", "eu", "--no-verify"});
    REQUIRE(options);
    CHECK(options->folder == "folder");
    CHECK(options->build.build == 300u);
    CHECK(options->build.cdnRegion == "eu");
    CHECK_FALSE(options->verify);
    CHECK(parseUpdateArgs({"folder"})->verify);
    CHECK(parseUpdateArgs({"folder", "--product", "s2"})->build.product == "s2");
    CHECK(parseUpdateArgs({"folder", "--mirror", "a"})->mirrors == std::vector<fs::path>{"a"});
    CHECK_FALSE(parseUpdateArgs({"folder", "--mirror"}));
    CHECK(parseUpdateArgs({"--help"})->help);
    const std::vector<Args> bad = {{}, {"a", "b"}, {"a", "--build"}, {"a", "--build", "x"},
                                   {"a", "--text-locale", "enUS"}, {"a", ""}};
    for (std::size_t i = 0; i < bad.size(); ++i) {
        INFO("case " << i);
        CHECK_FALSE(parseUpdateArgs(bad[i]));
    }
}

TEST_CASE("update downloads only what is new, there and back") {
    Install w;
    const int code = w.update();
    INFO(w.out.str() << w.err.str());
    REQUIRE(code == ExitOk);
    CHECK(contains(w.out.str(), "installed     5.0.0.300"));
    CHECK(contains(w.out.str(), "5.0.0.301 (live)"));
    CHECK(contains(w.out.str(), "deDE texts, enUS voices"));
    CHECK(contains(w.out.str(), "result        ok"));
    CHECK(w.has(301));
    CHECK(w.read(w.newExe) == "the program of 301");
    CHECK(w.read("Support64/a.dll") == "library a, newer");
    CHECK(w.read("Support64/b.dll") == "library b");
    CHECK(w.read(kExePath) == "the program"); // The old folder stays.
    CHECK(w.asked(World::blobUrl(w.eKeyOf[w.newFile])));
    CHECK_FALSE(w.asked(World::blobUrl(w.eKeyOf["file0"])));
    CHECK_FALSE(w.asked(World::blobUrl(w.eKeyOf["library b"])));
    {
        const auto store = casc::RawStoreWriter::append(w.folder);
        REQUIRE(store);
        CHECK(store->hasBlob(w.eKeyOf[w.newFile]));
        CHECK(store->hasBlob(w.eKeyOf["german, which is longer.txt"]));
    }

    w.fake.requests.clear();
    REQUIRE(w.update({"--build", "300"}) == ExitOk);
    CHECK(contains(w.out.str(), "files there, 0.0 MB to download"));
    CHECK(contains(w.out.str(), "result        ok"));
    CHECK_FALSE(w.asked(World::blobUrl(w.eKeyOf["file0"])));
    w.checkOld();

    REQUIRE(w.update() == ExitOk);
    CHECK(contains(w.out.str(), "result        ok"));
    CHECK(w.has(301));
}

TEST_CASE("update changes the product only if it is named, and then keeps it") {
    Install w;
    w.moveTo("s2c"); // 301. The global product still has 300.
    w.setLive(301, "s2c");
    w.setLive(300);
    const auto product = [&] { return readMarker(w.folder)->product; };
    REQUIRE(w.update() == ExitOk);
    CHECK(contains(w.out.str(), "already installed"));
    CHECK(product() == "s2");

    REQUIRE(w.update({"--product", "s2c", "--no-verify"}) == ExitOk);
    CHECK(contains(w.out.str(), "installed     5.0.0.300 of s2 (global)\n"));
    CHECK(contains(w.out.str(), "product       s2c (China)\n"));
    CHECK(contains(w.read(".build.info"), "|5.0.0.301|"));
    CHECK(product() == "s2c");
    REQUIRE(w.update() == ExitOk);
    CHECK(contains(w.out.str(), "already installed"));
    CHECK(product() == "s2c");

    // Its live build is older, but the user has asked for that product.
    REQUIRE(w.update({"--product", "s2", "--no-verify"}) == ExitOk);
    CHECK(product() == "s2");
    CHECK(contains(w.read(".build.info"), "|5.0.0.300|"));
}

TEST_CASE("a stopped change of the product goes on with the same command") {
    Install w;
    w.moveTo("s2c");
    w.setLive(301, "s2c");
    w.setLive(300);
    const std::string exe = World::blobUrl(w.eKeyOf["the program of 301"]);
    const auto answer = w.loseLater(exe);
    CHECK(w.update({"--product", "s2c"}) != ExitOk);
    CHECK(readMarker(w.folder)->product == "s2");
    CHECK(contains(w.read(".build.info"), "|5.0.0.300|"));

    w.fake.answers[exe] = answer;
    REQUIRE(w.update({"--product", "s2c"}) == ExitOk);
    CHECK(contains(w.out.str(), "files there, 0.0 MB to download"));
    CHECK(readMarker(w.folder)->product == "s2c");
}

TEST_CASE("update of an early install, which names no product, stays with China") {
    Install w;
    w.moveTo("s2c"); // 301. The global product still has 300.
    w.setLive(301, "s2c");
    w.setLive(300);
    forgetProduct(w.folder);
    REQUIRE(w.update({"--no-verify"}) == ExitOk);
    CHECK(contains(w.out.str(), "installed     5.0.0.300 of s2c (China)\n"));
    CHECK(readMarker(w.folder)->product == "s2c");
    CHECK(contains(w.read(".build.info"), "|5.0.0.301|"));
}

TEST_CASE("update has nothing to do for the installed build") {
    Install w;
    w.setLive(300);
    const std::string info = w.read(".build.info");
    REQUIRE(w.update() == ExitOk);
    CHECK(contains(w.out.str(), "already installed"));
    CHECK_FALSE(w.askedForData());
    CHECK(w.read(".build.info") == info);
}

TEST_CASE("update brings back the program files of the installed build") {
    Install w;
    w.setLive(300);
    const std::string info = w.read(".build.info");
    const auto dataTime = fs::last_write_time(fs::path(w.folder) / "SC2Data/data/data.000");
    fs::remove(fs::path(w.folder) / kExePath);
    w.write("Support64/a.dll", "library A"); // The size is right.
    w.write("Support64/mine.txt", "a file of the user");
    const int code = w.update();
    INFO(w.out.str() << w.err.str());
    REQUIRE(code == ExitOk);
    CHECK(contains(w.out.str(), "4 program files, 2 missing or damaged"));
    CHECK(contains(w.out.str(), "\ndone\n"));
    CHECK_FALSE(contains(w.out.str(), "already installed"));
    CHECK_FALSE(contains(w.out.str(), "reading all game data"));
    CHECK(w.asked(World::blobUrl(w.eKeyOf["the program"])));
    CHECK_FALSE(w.asked(World::blobUrl(w.eKeyOf["library b"])));
    CHECK_FALSE(w.asked(World::blobUrl(w.eKeyOf["file0"])));
    CHECK(w.read("Support64/mine.txt") == "a file of the user");
    CHECK(w.read(".build.info") == info);
    CHECK(fs::last_write_time(fs::path(w.folder) / "SC2Data/data/data.000") == dataTime);
    w.checkOld();

    w.fake.requests.clear();
    REQUIRE(w.update() == ExitOk);
    CHECK(contains(w.out.str(), "already installed"));
    CHECK_FALSE(w.askedForData());
}

TEST_CASE("update brings back whole folders of program files") {
    Install w;
    w.setLive(300);
    for (const std::string folder : {"Versions", "Support64", "Support"})
        fs::remove_all(fs::path(w.folder) / folder);
    REQUIRE(w.update() == ExitOk);
    CHECK(w.read("Support/BlizzardBrowser/c.exe") == "browser");
    w.checkOld();
}

TEST_CASE("update that cannot bring back a program file replaces none") {
    Install w;
    w.setLive(300);
    fs::remove(fs::path(w.folder) / kExePath);
    w.write("Support64/a.dll", "library A");
    const auto checkUntouched = [&] {
        CHECK_FALSE(fs::exists(fs::path(w.folder) / kExePath));
        CHECK(w.read("Support64/a.dll") == "library A");
        CHECK(w.read("Support64/b.dll") == "library b");
        CHECK(w.has(300));
    };
    SECTION("because the server does not have it") {
        const std::string address = World::blobUrl(w.eKeyOf["the program"]);
        const auto kept = w.fake.answers.at(address);
        w.fake.answers.erase(address);
        CHECK(w.update() == ExitBuildNotUsable);
        CHECK_FALSE(contains(w.out.str(), "done"));
        checkUntouched();
        w.fake.answers[address] = kept;
    }
    SECTION("because there is not enough space") {
        w.environment.space = [](const fs::path&) -> std::expected<std::uint64_t, std::string> {
            return std::uint64_t{1} << 30;
        };
        CHECK(w.update() == ExitFolder);
        CHECK(contains(w.err.str(), "not enough free space"));
        CHECK_FALSE(w.askedForData());
        checkUntouched();
        w.environment.space = freeSpace;
    }
    REQUIRE(w.update() == ExitOk);
    w.checkOld();
}

TEST_CASE("update adds game files that the installed build lacks") {
    Install w;
    w.setLive(300);
    // As if the version that made the install had not known that they are needed.
    w.folder = (w.temp.path / "German").string();
    REQUIRE(w.run({w.folder, "--build", "300", "--text-locale", "deDE", "--asset-locale", "deDE"}) ==
            ExitOk);
    std::string marker = w.read("casckit-install.txt");
    const std::string german = "text-locale = deDE", english = "text-locale = enUS";
    REQUIRE(contains(marker, german));
    w.write("casckit-install.txt", marker.replace(marker.find(german), german.size(), english));

    const std::string lacking = World::blobUrl(w.eKeyOf["english.txt"]);
    const auto kept = w.fake.answers[lacking];
    w.fake.answers[lacking] = {FakeHttp::status(404)};
    CHECK(w.update() == ExitBuildNotUsable);
    CHECK(contains(w.err.str(), "The install still has its old build"));
    w.checkOld();
    w.fake.answers[lacking] = kept;
    w.fake.requests.clear();

    const int code = w.update();
    INFO(w.out.str() << w.err.str());
    REQUIRE(code == ExitOk);
    CHECK(contains(w.out.str(), "1 game file is missing"));
    CHECK(contains(w.out.str(), "reading all game data"));
    CHECK_FALSE(contains(w.out.str(), "already installed"));
    CHECK(w.asked(lacking));
    CHECK_FALSE(w.asked(World::blobUrl(w.eKeyOf["file0"])));
    CHECK(contains(w.read(".build.info"), w.pins[0].find(300)->buildConfig));
    w.checkOld();

    w.fake.requests.clear();
    REQUIRE(w.update() == ExitOk);
    CHECK(contains(w.out.str(), "already installed"));
    CHECK_FALSE(w.askedForData());
}

TEST_CASE("update cannot check the program files of a damaged install") {
    Install w;
    w.setLive(300);
    w.damageManifest();
    CHECK(w.update() == ExitDamaged);
    INFO(w.err.str());
    CHECK(contains(w.err.str(), "install manifest"));
    CHECK(contains(w.err.str(), "casckit verify"));
    CHECK_FALSE(w.askedForData());
}

TEST_CASE("update finishes one that was stopped before its last step") {
    Install w;
    const std::string marker = w.read("casckit-install.txt");
    REQUIRE(w.update({"--no-verify"}) == ExitOk);
    w.write("casckit-install.txt", marker);
    w.fake.requests.clear();
    SECTION("when the same build is wanted") {
        REQUIRE(w.update() == ExitOk);
        CHECK(contains(w.out.str(), "finished the update of an earlier run"));
        CHECK_FALSE(w.askedForData());
        CHECK(w.has(301));
    }
    SECTION("when a program file is missing as well") {
        fs::remove(fs::path(w.folder) / w.newExe);
        REQUIRE(w.update() == ExitOk);
        CHECK(contains(w.out.str(), "finished the update of an earlier run"));
        CHECK(w.read(w.newExe) == "the program of 301");
        CHECK(w.has(301));
    }
    SECTION("or another one") {
        REQUIRE(w.update({"--build", "300"}) == ExitOk);
        w.checkOld();
    }
}

TEST_CASE("update goes to an older or pinned build only if it is named") {
    Install w;
    SECTION("the live build is older") {
        REQUIRE(w.update({"--no-verify"}) == ExitOk);
        w.setLive(300);
        CHECK(w.update() == ExitBuildNotUsable);
        CHECK(contains(w.err.str(), "older"));
        CHECK(contains(w.err.str(), "--build 300"));
        CHECK(w.has(301));
        CHECK(w.update({"--build", "300"}) == ExitOk);
    }
    SECTION("the live build is not known") {
        w.fake.downHosts = {"us.version.battle.net"};
        CHECK(w.update() == ExitNetwork);
        CHECK(contains(w.err.str(), "--build 301"));
        CHECK(w.has(300));
        CHECK(w.update({"--build", "301"}) == ExitOk);
    }
}

TEST_CASE("update refuses folders without an install of casckit") {
    Install w;
    std::string why;
    SECTION("no folder") {
        fs::remove_all(w.folder);
        why = "no install";
    }
    SECTION("an unfinished install") {
        fs::remove(fs::path(w.folder) / ".build.info");
        why = "casckit install";
    }
    SECTION("an install by another program") {
        fs::remove(fs::path(w.folder) / "casckit-install.txt");
        why = "not made by casckit";
    }
    SECTION("a marker that cannot be read") {
        w.write("casckit-install.txt", "build = x\n");
        why = "casckit-install.txt";
    }
    SECTION("a .build.info of another program") {
        const std::string info = w.read(".build.info");
        w.write(".build.info", info + info.substr(info.find('\n') + 1));
        why = "not one that casckit wrote";
    }
    SECTION("a .build.info with a key that is none") {
        w.replaceInfo(w.pins[0].find(300)->buildConfig, "../x");
        why = "not one that casckit wrote";
    }
    CHECK(w.update() == ExitFolder);
    INFO(w.err.str());
    CHECK(contains(w.err.str(), why));
    CHECK(w.fake.requests.empty());
}

TEST_CASE("update refuses an install that another casckit works on") {
    Install i;
    {
        const auto lock = lockFolder(i.folder);
        CHECK(i.update() == ExitFolder);
        CHECK(contains(i.err.str(), "another casckit"));
        CHECK(i.fake.requests.empty());
    }
    i.checkOld();
    CHECK(i.update() == ExitOk);
}

TEST_CASE("update refuses changed game data") {
    Install w;
    w.replaceInfo(w.pins[0].find(300)->buildConfig, "0123456789abcdef0123456789abcdef");
    const std::string info = w.read(".build.info");
    CHECK(w.update() == ExitFolder);
    CHECK(contains(w.err.str(), "would drop the changes"));
    CHECK(w.read(".build.info") == info);
    CHECK_FALSE(w.askedForData());
}

TEST_CASE("a stopped update leaves the old build, and the next run goes on") {
    Install w;
    const auto stopAt = [&](const std::string& address) {
        const auto kept = w.loseLater(address);
        CHECK(w.update() == ExitBuildNotUsable);
        CHECK(contains(w.err.str(), "still has its old build"));
        w.fake.answers[address] = kept;
        w.checkOld();
        w.fake.requests.clear();
    };
    SECTION("in the game data") {
        stopAt(World::blobUrl(w.eKeyOf[w.newFile]));
    }
    SECTION("in the program files") {
        stopAt(World::blobUrl(w.eKeyOf["the program of 301"]));
    }
    SECTION("while the program files are replaced") {
        const fs::path library = fs::path(w.folder) / "Support64" / "a.dll";
        fs::remove(library);
        fs::create_directories(library / "in the way");
        CHECK(w.update() == ExitFolder);
        CHECK(contains(w.err.str(), "Support64/a.dll"));
        fs::remove_all(library);
        w.write("Support64/a.dll", "library a");
        w.checkOld();
        w.fake.requests.clear();
        REQUIRE(w.update() == ExitOk);
        // It was downloaded before, and only had to be put in place.
        CHECK_FALSE(w.asked(World::blobUrl(w.eKeyOf["library a, newer"])));
    }
    const int code = w.update();
    INFO(w.out.str() << w.err.str());
    CHECK(code == ExitOk);
    CHECK(w.has(301));
    CHECK(w.read("Support64/a.dll") == "library a, newer");
    std::ostringstream report;
    CHECK(runVerify({w.folder}, false, report, report) == ExitOk);
}

TEST_CASE("update without enough space leaves the old build") {
    Install w;
    w.environment.space = [](const fs::path&) -> std::expected<std::uint64_t, std::string> {
        return std::uint64_t{1} << 30;
    };
    CHECK(w.update() == ExitFolder);
    CHECK(contains(w.err.str(), "not enough free space"));
    w.checkOld();
    w.environment.space = freeSpace;
    CHECK(w.update() == ExitOk);
}

TEST_CASE("update refuses a damaged index") {
    Install w;
    for (const auto& entry : fs::directory_iterator(fs::path(w.folder) / "SC2Data" / "data"))
        if (entry.path().extension() == ".idx") {
            fs::remove(entry.path());
            break;
        }
    CHECK(w.update() == ExitDamaged);
    CHECK(contains(w.err.str(), "casckit verify"));
    CHECK(w.has(300));
}

TEST_CASE("update keeps the servers the client may use") {
    Install w;
    SECTION("such as Blizzard's") {
        w.replaceInfo("|0.0.0.0|http://0.0.0.0:9/|", "|one.test|http://one.test/?maxhosts=4|");
        REQUIRE(w.update({"--no-verify"}) == ExitOk);
        CHECK(contains(w.read(".build.info"), "|one.test|http://one.test/?maxhosts=4|"));
    }
    SECTION("and brings a client that downloads the new CDN config of the same build") {
        w.setLive(300);
        CHECK_FALSE(contains(w.read(".build.info"), w.pins[0].cdnConfig));
        w.replaceInfo("|0.0.0.0|http://0.0.0.0:9/|", "|one.test|http://one.test/?maxhosts=4|");
        REQUIRE(w.update({"--no-verify"}) == ExitOk);
        CHECK(contains(w.read(".build.info"), "|" + w.pins[0].cdnConfig + "|"));
        CHECK(w.has(300));
    }
    SECTION("but not the address that made the client slow") {
        w.replaceInfo("|0.0.0.0|http://0.0.0.0:9/|", "|127.0.0.1|http://127.0.0.1:9/|");
        REQUIRE(w.update({"--no-verify"}) == ExitOk);
        CHECK(contains(w.read(".build.info"), "|0.0.0.0|http://0.0.0.0:9/|"));
    }
}
