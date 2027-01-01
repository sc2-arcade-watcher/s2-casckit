// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <whiteout/storages/casc/raw_store_writer.h>

#include "folder_lock.h"
#include "install.h"
#include "made_up_build.h"
#include "overlay.h"
#include "update.h"
#include "verify.h"

TEST_CASE("parseInstallArgs") {
    const auto options = parseInstallArgs({"folder", "--client-files-only", "--text-locale",
                                           "deDE", "--build", "300", "--cdn-region", "eu"});
    REQUIRE(options);
    CHECK(options->folder == "folder");
    CHECK(options->clientFilesOnly);
    CHECK(options->locales.text == "deDE");
    CHECK(options->locales.assets == "enUS");
    CHECK(options->build.build == 300u);
    CHECK(options->build.cdnRegion == "eu");
    CHECK(options->textLocaleGiven);
    CHECK_FALSE(options->assetLocaleGiven);
    CHECK(parseInstallArgs({"--dry-run", "--product", "s2"})->build.product == "s2");
    CHECK_FALSE(parseInstallArgs({"--dry-run", "--product", "wow"}));
    CHECK(parseInstallArgs({"--dry-run"}));
    CHECK(parseInstallArgs({"folder"})->verify);
    CHECK_FALSE(parseInstallArgs({"folder", "--no-verify"})->verify);
    CHECK(parseInstallArgs({"--help"})->help);
    CHECK(parseInstallArgs({"folder", "--mirror", "a", "--mirror", "b"})->mirrors ==
          std::vector<fs::path>{"a", "b"});

    const std::vector<Args> bad = {{},
                                   {"--client-files-only"},
                                   {"a", "b", "--dry-run"},
                                   {"a", "--dry-run", "--client-files-only"},
                                   {"--dry-run", "--text-locale"},
                                   {"--dry-run", "--text-locale", "enGB"},
                                   {"--dry-run", "--asset-locale", "enus"},
                                   {"--dry-run", "--build"},
                                   {"--dry-run", "--build", "x"},
                                   {"--dry-run", "--json"},
                                   {"--dry-run", "--no-verify"},
                                   {"--dry-run", "--servers", "offline"},
                                   {"a", "--mirror"},
                                   {"a", "--mirror", ""},
                                   {"a", "--servers"},
                                   {"a", "--servers", "eu"},
                                   {"a", "--client-files-only", "--no-verify"},
                                   {"--dry-run", ""}};
    for (std::size_t i = 0; i < bad.size(); ++i) {
        INFO("case " << i);
        CHECK_FALSE(parseInstallArgs(bad[i]));
    }
}

TEST_CASE("install --dry-run shows what is needed") {
    World w;
    REQUIRE(w.run({"--dry-run"}) == ExitOk);
    const std::string text = w.out.str();
    INFO(text);
    CHECK(contains(text, "5.0.0.300 (pinned)"));
    CHECK(contains(text, "2 files of 2 packages"));
    CHECK(contains(text, "4 files, "));

    REQUIRE(w.run({"--dry-run", "--text-locale", "deDE"}) == ExitOk);
    CHECK(contains(w.out.str(), "3 files of 3 packages"));
}

TEST_CASE("install --client-files-only writes the program files") {
    World w;
    const TempFolder folder;
    const std::string target = (folder.path / "new").string();
    REQUIRE(w.run({target, "--client-files-only"}) == ExitOk);
    CHECK(textOf(readFile(fs::path(target) / kExePath)) == "the program");
    CHECK(textOf(readFile(fs::path(target) / "Support64/a.dll")) == "library a");
    CHECK(textOf(readFile(fs::path(target) / "Support64/b.dll")) == "library b");
    CHECK(textOf(readFile(fs::path(target) / "Support/BlizzardBrowser/c.exe")) == "browser");
    CHECK_FALSE(fs::exists(fs::path(target) / "Support/other.dll"));

    SECTION("and a second run fetches only what is missing or damaged") {
        std::ofstream(fs::path(target) / "Support64/b.dll", std::ios::binary) << "library x";
        w.fake.requests.clear();
        REQUIRE(w.run({target, "--client-files-only"}) == ExitOk);
        CHECK(contains(w.out.str(), "4 files, 3 there already"));
        CHECK(textOf(readFile(fs::path(target) / "Support64/b.dll")) == "library b");
        const std::string exe = World::url("data", toHex(w.eKeyOf["the program"]));
        CHECK(std::ranges::find(w.fake.requests, exe) == w.fake.requests.end());
    }
}

TEST_CASE("install refuses a folder with other files before it asks a server") {
    World w;
    const TempFolder folder;
    SECTION("such as another install") {
        fs::create_directories(folder.path / "Versions");
        std::ofstream(folder.path / ".build.info") << "x";
        CHECK(w.run({folder.path.string(), "--client-files-only"}) == ExitFolder);
        CHECK(contains(w.err.str(), ".build.info"));
    }
    SECTION("or a file") {
        std::ofstream(folder.path / "file") << "x";
        CHECK(w.run({(folder.path / "file").string(), "--client-files-only"}) == ExitFolder);
    }
    CHECK(w.fake.requests.empty());
}

TEST_CASE("install reports files that cannot be had") {
    World w;
    const TempFolder folder;
    const std::string exe = World::url("data", toHex(w.eKeyOf["the program"]));
    const auto run = [&] { return w.run({folder.path.string(), "--client-files-only"}); };
    SECTION("because the server lacks them") {
        w.fake.answers.erase(exe);
        CHECK(run() == ExitBuildNotUsable);
        CHECK(contains(w.err.str(), "program files"));
    }
    SECTION("because they are damaged") {
        w.fake.answers[exe].front().body.back() ^= 1;
        CHECK(run() == ExitBuildNotUsable);
        CHECK(contains(w.err.str(), "does not match its key"));
    }
    SECTION("because the server is down") {
        w.fake.downHosts = {"one.test"};
        CHECK(run() == ExitNetwork);
    }
    CHECK_FALSE(fs::exists(folder.path / kExePath));
}

TEST_CASE("install reports damaged indexes and manifests") {
    World w;
    int damaged = 0;
    for (auto& [url, answers] : w.fake.answers) {
        if (url.find("/config/") != std::string::npos || answers.front().body.size() < 30)
            continue;
        // The blobs of game files are not downloaded in a dry run, so only some of these matter.
        const auto intact = answers;
        answers.front().body[answers.front().body.size() / 2] ^= 1;
        const int code = w.run({"--dry-run"});
        if (code != ExitOk) {
            CHECK(code == ExitBuildNotUsable);
            ++damaged;
        }
        answers = intact;
    }
    // Two indexes, the encoding table and the root. The install manifest is in the archive.
    CHECK(damaged >= 4);
    CHECK(w.run({"--dry-run"}) == ExitOk);
}

TEST_CASE("install writes a whole store") {
    World w(kEnough);
    const TempFolder folder;
    const fs::path target = folder.path / "new";
    const int code = w.run({target.string()});
    INFO(w.out.str() << w.err.str());
    REQUIRE(code == ExitOk);
    CHECK(contains(w.out.str(), "result        ok"));
    // Two configs, the archive index, the file index and the two patch indexes.
    CHECK(contains(w.out.str(), "2 configs, 4 indexes"));
    CHECK(contains(w.out.str(), "1 patch manifests"));
    CHECK_FALSE(contains(w.err.str(), "damaged"));
    CHECK(textOf(readFile(target / kExePath)) == "the program");
    const std::string info = textOf(readFile(target / ".build.info"));
    CHECK(contains(info, "|" + w.pins[0].builds[0].buildConfig + "|"));
    CHECK(contains(info, "|0.0.0.0|http://0.0.0.0:9/|"));
    CHECK(contains(info, "|5.0.0.300|"));

    std::size_t blobs = 0;
    const auto store = casc::RawStoreWriter::append(target.string());
    REQUIRE(store);
    for (const auto& [content, eKey] : w.eKeyOf) {
        const bool other = content == "german, which is longer.txt" || content == "not needed" ||
                           content == "the program" || content == "browser" ||
                           content.starts_with("library");
        INFO(content.substr(0, 40));
        CHECK(store->hasBlob(eKey) == !other);
        blobs += !other;
    }
    CHECK(blobs == kEnough + 5u); // Three game files, the root and the install manifest.

    SECTION("which is not installed into again") {
        w.fake.requests.clear();
        CHECK(w.run({target.string()}) == ExitFolder);
        CHECK(contains(w.err.str(), "finished install"));
        CHECK(w.fake.requests.empty());
    }
}

TEST_CASE("install --product takes the builds of that product, and goes on with it") {
    World w(kEnough);
    w.moveTo("s2c");
    w.setLive(300, "s2c");
    CHECK(w.run({"--dry-run"}) != ExitOk); // The global product has none here.
    REQUIRE(w.run({"--dry-run", "--product", "s2c"}) == ExitOk);
    CHECK(contains(w.out.str(), "product       s2c (China)\n"));
    CHECK(contains(w.out.str(), "5.0.0.300 (live)"));

    const TempFolder folder;
    const std::string target = folder.path.string();
    const std::string exe = World::blobUrl(w.eKeyOf["the program"]);
    const auto answer = w.loseLater(exe);
    CHECK(w.run({target, "--product", "s2c"}) != ExitOk);
    w.fake.answers[exe] = answer;
    SECTION("which its marker names") {}
    SECTION("which the marker of an early install does not name") {
        forgetProduct(folder.path);
    }
    const int code = w.run({target});
    INFO(w.out.str() << w.err.str());
    REQUIRE(code == ExitOk);
    CHECK(contains(w.out.str(), "product       s2c (China)\n"));
    CHECK(readMarker(folder.path)->product == "s2c");
}

TEST_CASE("Heroes of the Storm has its own data folder and program") {
    World w(kEnough);
    w.publishHeroes(300);
    const TempFolder folder;
    const std::string target = (folder.path / "Heroes").string();
    const std::string exe = World::blobUrl(w.eKeyOf["the program of Heroes"]);
    const auto answer = w.loseLater(exe);
    CHECK(w.run({target, "--product", "hero"}) != ExitOk);
    w.fake.answers[exe] = answer;
    const int code = w.run({target}); // Goes on.
    INFO(w.out.str() << w.err.str());
    REQUIRE(code == ExitOk);
    CHECK(contains(w.out.str(), "hero (Heroes of the Storm)"));
    CHECK(contains(w.out.str(), "result        ok"));
    CHECK(fs::exists(fs::path(target) / "HeroesData/data/data.000"));
    CHECK_FALSE(fs::exists(fs::path(target) / "SC2Data"));
    CHECK(w.asked(World::blobUrl(w.eKeyOf["hero.xml"])));
    CHECK_FALSE(w.asked(World::blobUrl(w.eKeyOf["a German hero.txt"])));

    SECTION("which verify finds") {
        CHECK(runVerify({target}, false, w.out, w.err) == ExitOk);
    }
    SECTION("update repairs its programs") {
        fs::remove(fs::path(target) / "Versions/Base300/HeroesOfTheStorm_x64.exe");
        CHECK(w.run({target}, runUpdate) == ExitOk);
        CHECK(fs::exists(fs::path(target) / "Versions/Base300/HeroesOfTheStorm_x64.exe"));
    }
    SECTION("update does not make another game of it") {
        CHECK(w.run({target, "--product", "s2c"}, runUpdate) == ExitFolder);
        CHECK(contains(w.err.str(), "Heroes of the Storm"));
    }
    SECTION("overlay does not know it") {
        fs::create_directory(folder.path / "files");
        CHECK(runOverlay({target, (folder.path / "files").string()}, w.out, w.err,
                         w.environment) == ExitFolder);
        CHECK(contains(w.err.str(), "only for StarCraft II"));
    }
    SECTION("a second install is refused") {
        CHECK(w.run({target, "--product", "hero"}) == ExitFolder);
        CHECK(contains(w.err.str(), "finished install"));
    }
}

TEST_CASE("install without the check at the end") {
    World w(kEnough);
    const TempFolder folder;
    REQUIRE(w.run({folder.path.string(), "--no-verify"}) == ExitOk);
    CHECK_FALSE(contains(w.out.str(), "result"));
    CHECK(fs::exists(folder.path / ".build.info"));
}

TEST_CASE("install --servers blizzard names the region's servers for the client") {
    World w(kEnough);
    const TempFolder folder;
    const std::string target = folder.path.string();
    const Args args{target, "--servers", "blizzard", "--no-verify"};
    SECTION("as the version server lists them") {
        w.fake.answers["https://us.version.battle.net/v2/products/s2/cdns"] = {FakeHttp::ok(
            "Name!STRING:0|Path!STRING:0|Hosts!STRING:0|Servers!STRING:0\n"
            "us|tpr/x|one.test two.test|http://one.test/?maxhosts=4 http://two.test/?maxhosts=4 "
            "https://one.test/?maxhosts=4&fallback=1\n")};
        const int code = w.run(args);
        INFO(w.out.str() << w.err.str());
        REQUIRE(code == ExitOk);
        CHECK(contains(textOf(readFile(folder.path / ".build.info")),
                       "|tpr/x|one.test two.test|http://one.test/?maxhosts=4 "
                       "http://two.test/?maxhosts=4|Windows"));
    }
    SECTION("but not without that list") {
        CHECK(w.run(args) == ExitNetwork);
        CHECK(contains(w.err.str(), "--servers blizzard"));
        CHECK(fs::is_empty(folder.path));
    }
}

TEST_CASE("install goes on where it stopped") {
    World w(kEnough);
    const TempFolder folder;
    const std::string target = folder.path.string();
    const auto stopAt = [&](const std::string& url) {
        const auto kept = w.loseLater(url);
        CHECK(w.run({target, "--text-locale", "deDE"}) == ExitBuildNotUsable);
        CHECK(contains(w.err.str(), "Run the same command again"));
        CHECK_FALSE(fs::exists(folder.path / ".build.info"));
        CHECK(fs::exists(folder.path / "casckit-install.txt"));
        w.fake.answers[url] = kept;
        w.fake.requests.clear();
        w.fake.rangeRequests.clear();
    };
    const auto finish = [&](const Args& args) {
        const int code = w.run(args);
        INFO(w.out.str() << w.err.str());
        REQUIRE(code == ExitOk);
        CHECK(contains(w.out.str(), "of the unfinished install"));
        CHECK(contains(w.out.str(), "deDE texts, enUS voices"));
        CHECK(contains(w.out.str(), "result        ok"));
    };
    const std::string exe = World::url("data", toHex(w.eKeyOf["the program"]));
    const std::string loose = World::url("data", toHex(w.eKeyOf["file0"]));

    SECTION("in the game data") {
        stopAt(loose);
        finish({target, "--text-locale", "deDE"});
        CHECK(w.asked(loose));
    }
    SECTION("in the program files, with the game data complete") {
        stopAt(exe);
        finish({target});
        CHECK(w.asked(exe));
        CHECK_FALSE(w.asked(loose));
        CHECK(contains(w.out.str(), ", 0.0 MB to download"));
    }
    SECTION("although the build is not offered as live or pinned any more") {
        stopAt(exe);
        w.pins.front().builds.clear();
        finish({target, "--build", "300"});
    }
    SECTION("with the end of the game data cut off, as by a crash") {
        stopAt(exe);
        const fs::path data = folder.path / "SC2Data" / "data" / "data.000";
        fs::resize_file(data, fs::file_size(data) - 10);
        finish({target});
        CHECK_FALSE(contains(w.out.str(), ", 0.0 MB to download, "));
    }
    SECTION("just before the last step") {
        stopAt(exe);
        finish({target});
        fs::rename(folder.path / ".build.info", folder.path / ".build.info.tmp");
        w.fake.requests.clear();
        finish({target});
        CHECK_FALSE(w.asked(exe));
        CHECK_FALSE(w.asked(loose));
    }
    SECTION("but not with other options") {
        stopAt(exe);
        for (const Args& args : {Args{target, "--text-locale", "enUS"},
                                 Args{target, "--asset-locale", "deDE"},
                                 Args{target, "--build", "299"},
                                 Args{target, "--product", "s2c"}}) {
            CHECK(w.run(args) == ExitFolder);
            CHECK(contains(w.err.str(),
                           "build 300 of s2 (global) with deDE texts and enUS voices"));
        }
        CHECK(w.fake.requests.empty());
    }
    SECTION("but not while another run is at it") {
        stopAt(exe);
        {
            const auto lock = lockFolder(folder.path);
            CHECK(w.run({target}) == ExitFolder);
            CHECK(contains(w.err.str(), "another casckit"));
            // Asked whether it is there, but not downloaded.
            CHECK(std::ranges::count(w.fake.requests, exe) ==
                  std::ranges::count(w.fake.rangeRequests, exe));
        }
        finish({target});
    }
    SECTION("but not with damaged game data") {
        stopAt(exe);
        finish({target});
        // All data was complete before this file was written, so a stop cannot explain damage.
        fs::rename(folder.path / ".build.info", folder.path / ".build.info.tmp");
        const fs::path data = folder.path / "SC2Data" / "data" / "data.000";
        const auto size = fs::file_size(data);
        std::fstream file(data, std::ios::binary | std::ios::in | std::ios::out);
        // In the content of a blob: one whose first bytes are damaged is only found at the end.
        const std::size_t at = textOf(readFile(data)).find("units.xml");
        REQUIRE(at != std::string::npos);
        file.seekp(static_cast<std::streamoff>(at));
        file.write("damage", 6);
        file.close();
        CHECK(w.run({target}) == ExitDamaged);
        CHECK(contains(w.err.str(), "nothing was deleted"));
        CHECK(fs::file_size(data) == size);
        CHECK_FALSE(fs::exists(folder.path / ".build.info"));
    }
    SECTION("but not without its game data folder") {
        stopAt(exe);
        fs::remove_all(folder.path / "SC2Data");
        CHECK(w.run({target}) == ExitFolder);
        CHECK(contains(w.err.str(), "SC2Data"));
    }
}

TEST_CASE("install needs enough space") {
    World w(kEnough);
    const TempFolder folder;
    const fs::path target = folder.path / "new";
    std::uint64_t free = 1 << 30; // What is to be left, so any byte is too much.
    w.environment.space = [&](const fs::path&) -> std::expected<std::uint64_t, std::string> {
        return free;
    };
    CHECK(w.run({target.string()}) == ExitFolder);
    CHECK(contains(w.err.str(), "not enough free space"));
    CHECK_FALSE(fs::exists(target));

    free = std::uint64_t{1} << 40;
    const std::string exe = World::url("data", toHex(w.eKeyOf["the program"]));
    const auto kept = w.loseLater(exe);
    REQUIRE(w.run({target.string()}) == ExitBuildNotUsable);
    w.fake.answers[exe] = kept;
    free = 1 << 30;
    CHECK(w.run({target.string()}) == ExitFolder);
    CHECK(contains(w.err.str(), "not enough free space"));
    // The game data is there now, and it does not count twice.
    free += 1 << 20;
    CHECK(w.run({target.string()}) == ExitOk);
}

TEST_CASE("install refuses folders it cannot use before it asks a server") {
    World w;
    const TempFolder folder;
    SECTION("such as one with only program files") {
        fs::create_directories(folder.path / "Versions");
        CHECK(w.run({folder.path.string()}) == ExitFolder);
        CHECK(contains(w.err.str(), "--client-files-only"));
    }
    SECTION("or with a marker that cannot be read") {
        std::ofstream(folder.path / "casckit-install.txt") << "build = x\n";
        CHECK(w.run({folder.path.string()}) == ExitFolder);
        CHECK(contains(w.err.str(), "casckit-install.txt"));
    }
    CHECK(w.fake.requests.empty());
}

TEST_CASE("install writes nothing if no server answers") {
    World w(kEnough);
    const TempFolder folder;
    w.fake.downHosts = {"one.test"};
    CHECK(w.run({folder.path.string()}) == ExitNetwork);
    CHECK(fs::is_empty(folder.path));
}

TEST_CASE("install goes on without lists that no server has any more") {
    World w(kEnough);
    const auto change = [&](const std::string& content) {
        w.addGameFile("mods/a.sc2mod/base.sc2data", content, World::Place::Loose);
        w.addProgram("Support64/a.dll", "library of " + content, World::Place::Loose);
    };
    w.nameLostLists();
    change("build 400");
    w.publish(400);
    const std::string patch = World::url("patch", toHex(keyNumber(3)));
    w.fake.answers.erase(patch);
    const TempFolder folder;
    const std::string target = folder.path.string();

    const int dry = w.run({"--dry-run"});
    INFO(w.err.str());
    REQUIRE(dry == ExitOk);
    CHECK(contains(w.err.str(), "size, patch-index, patch"));

    REQUIRE(w.run({target}) == ExitOk);
    CHECK(contains(w.err.str(), "size, patch-index, patch"));
    CHECK(readMarker(folder.path)->leftOut == "size patch-index patch");

    SECTION("but not if a server could not be asked") {
        w.fake.answers[patch] = {FakeHttp::status(503)};
        const TempFolder other;
        CHECK(w.run({other.path.string()}) == ExitNetwork);
        CHECK(fs::is_empty(other.path));
    }
    SECTION("and update knows it as installed") {
        REQUIRE(w.run({target, "--build", "400"}, runUpdate) == ExitOk);
        CHECK(contains(w.out.str(), "already installed"));
        CHECK(readMarker(folder.path)->leftOut == "size patch-index patch");
    }
    SECTION("and an update to a whole build forgets it") {
        w.moreConfig.clear();
        change("build 500");
        w.fake.answers[patch] = {FakeHttp::ok("PA, made up")};
        w.publish(500);
        REQUIRE(w.run({target, "--build", "500"}, runUpdate) == ExitOk);
        CHECK(readMarker(folder.path)->leftOut.empty());
        CHECK(w.err.str().find("size, patch-index") == std::string::npos);
        REQUIRE(w.run({target, "--build", "400"}, runUpdate) == ExitOk);
        CHECK(contains(w.err.str(), "size, patch-index"));
        CHECK(readMarker(folder.path)->leftOut == "size patch-index");
    }
}

/// An install of build 400, whose patch config no server has, and with it its size list and patch
/// manifest.
struct WithOwnConfig : World {
    TempFolder temp;
    std::string target = (temp.path / "game").string();
    std::string original; ///< Blizzard's build config.
    std::string own;
    std::string ownText;
    std::string patch = url("patch", toHex(keyNumber(3)));

    WithOwnConfig() : World(kEnough) {
        const std::string patchConfig = namePatchConfig();
        fake.answers.erase(url("config", patchConfig));
        moreConfig += "build-name = B400\nsize = " + toHex(keyNumber(5)) + " " +
                      toHex(keyNumber(15)) + "\n";
        change("400");
        publish(400);
        fake.answers.erase(patch);
        original = pins[0].find(400)->buildConfig;
        const auto text = ConfigText::parse(textOf(fake.answers[url("config", original)][0].body));
        ownText = text.without({"patch-config", "size", "patch"}).text();
        own = md5Hex(bytesOf(ownText));
        REQUIRE(own != original);
        REQUIRE(contains(ownText, "build-name = B400\n"));
    }
    void change(const std::string& build) {
        addGameFile("mods/a.sc2mod/base.sc2data", "build " + build, Place::Loose);
        addProgram("Support64/a.dll", "library of " + build, Place::Loose);
    }
    std::string config(const std::string& key) const {
        return textOf(readFile(fs::path(target) / "SC2Data/config" / key.substr(0, 2) /
                               key.substr(2, 2) / key));
    }
    void checkGood() {
        const auto installed = readInstalled(target);
        REQUIRE(installed);
        CHECK(installed->buildConfig == own);
        CHECK(installed->marker.buildConfig == original);
        CHECK(installed->marker.ownBuildConfig == own);
        CHECK(installed->marker.leftOut == "size patch-config patch");
        CHECK_FALSE(hasOverlay(*installed));
        CHECK(config(own) == ownText);
        CHECK(md5Hex(bytesOf(config(original))) == original);
        std::ostringstream report;
        const int code = runVerify({target}, false, report, report);
        INFO(report.str());
        CHECK(code == ExitOk);
    }
};

TEST_CASE("a client gets a build config without the files it would miss, if no server has them") {
    WithOwnConfig w;
    const int dry = w.run({"--dry-run"});
    INFO(w.err.str());
    REQUIRE(dry == ExitOk);
    CHECK(contains(w.err.str(), "size, patch-config, patch"));
    CHECK(contains(w.err.str(), "a build config of its own"));

    REQUIRE(w.run({w.target}) == ExitOk);
    CHECK(contains(w.err.str(), "a build config of its own"));
    w.checkGood();

    SECTION("update knows it as installed, and brings back programs") {
        REQUIRE(w.run({w.target, "--build", "400"}, runUpdate) == ExitOk);
        CHECK(contains(w.out.str(), "already installed"));
        fs::remove(fs::path(w.target) / kExePath);
        REQUIRE(w.run({w.target, "--build", "400"}, runUpdate) == ExitOk);
        CHECK(textOf(readFile(fs::path(w.target) / kExePath)) == "the program");
        w.checkGood();
    }
    SECTION("an update to a whole build uses Blizzard's again, and one back does not") {
        w.moreConfig.clear();
        w.change("500");
        w.fake.answers[w.patch] = {FakeHttp::ok("PA, made up")};
        w.publish(500);
        REQUIRE(w.run({w.target, "--build", "500"}, runUpdate) == ExitOk);
        CHECK(readInstalled(w.target)->buildConfig == w.pins[0].find(500)->buildConfig);
        CHECK(readMarker(w.target)->ownBuildConfig.empty());

        const std::string marker = textOf(readFile(fs::path(w.target) / "casckit-install.txt"));
        w.fake.answers.erase(w.patch);
        REQUIRE(w.run({w.target, "--build", "400"}, runUpdate) == ExitOk);
        w.checkGood();

        // As if it had been stopped just before it wrote the marker.
        std::ofstream(fs::path(w.target) / "casckit-install.txt", std::ios::binary) << marker;
        REQUIRE(w.run({w.target, "--build", "400"}, runUpdate) == ExitOk);
        CHECK(contains(w.out.str(), "finished the update"));
        CHECK(readMarker(w.target)->ownBuildConfig == w.own);
        CHECK(readMarker(w.target)->buildConfig == w.original);
    }
    SECTION("an overlay starts from it and goes back to it") {
        const fs::path files = w.temp.path / "files";
        fs::create_directories(files / "mods/a.sc2mod/base.sc2data");
        std::ofstream(files / "mods/a.sc2mod/base.sc2data/units.xml") << "changed units";
        std::ostringstream out, err;
        const std::string name = files.string();
        REQUIRE(runOverlay({w.target, name}, out, err, w.environment) == ExitOk);
        const auto changed = readInstalled(w.target);
        CHECK(hasOverlay(*changed));
        CHECK_FALSE(contains(w.config(changed->buildConfig), "patch-config"));
        CHECK(w.run({w.target, "--build", "400"}, runUpdate) == ExitFolder);
        REQUIRE(runOverlay({w.target, "--remove"}, out, err, w.environment) == ExitOk);
        w.checkGood();
    }
}

TEST_CASE("a build whose download list no server has is not installed") {
    World w(kEnough);
    w.addGameFile("mods/a.sc2mod/base.sc2data", "build 400", World::Place::Loose);
    w.addProgram("Support64/a.dll", "library of 400", World::Place::Loose);
    w.moreConfig = "download = " + toHex(keyNumber(7)) + " " + toHex(keyNumber(17)) +
                   "\ndownload-size = 5 6\n";
    w.publish(400);
    const TempFolder folder;
    CHECK(w.run({folder.path.string()}) == ExitBuildNotUsable);
    INFO(w.err.str());
    CHECK(contains(w.err.str(), toHex(keyNumber(17))));
    CHECK(fs::is_empty(folder.path));
    CHECK(w.run({"--dry-run"}) == ExitBuildNotUsable);
}

TEST_CASE("an interrupted install with a build config of its own goes on") {
    WithOwnConfig w;
    const std::string address = World::blobUrl(w.eKeyOf["file0"]);
    const auto kept = w.loseLater(address);
    REQUIRE(w.run({w.target}) != ExitOk);
    w.fake.answers[address] = kept;
    REQUIRE(w.run({w.target}) == ExitOk);
    w.checkGood();
}

TEST_CASE("the patch config is part of an install, as the client does not start without it") {
    World w(kEnough);
    const std::string key = w.namePatchConfig();
    w.addGameFile("mods/a.sc2mod/base.sc2data", "build 400", World::Place::Loose);
    w.addProgram("Support64/a.dll", "library of 400", World::Place::Loose);
    w.publish(400);
    const TempFolder folder;
    const std::string target = folder.path.string();
    const fs::path file =
        folder.path / "SC2Data/config" / key.substr(0, 2) / key.substr(2, 2) / key;

    SECTION("a server that cannot be asked for it stops the install before anything is written") {
        w.fake.answers[World::url("config", key)] = {FakeHttp::status(503)};
        CHECK(w.run({target}) == ExitNetwork);
        CHECK(contains(w.err.str(), "patch config " + key));
        CHECK(fs::is_empty(folder.path));
        CHECK(w.run({"--dry-run"}) == ExitNetwork);
    }
    SECTION("verify misses it, and update brings it back") {
        REQUIRE(w.run({target}) == ExitOk);
        CHECK(textOf(readFile(file)) == "patch-entry = made up\n");
        std::ostringstream out;
        const Args verify{target};
        CHECK(runVerify(verify, false, out, out) == ExitOk);

        SECTION("as in an install of casckit 0.1.0") {
            fs::remove(file);
        }
        SECTION("also a damaged one") {
            std::ofstream(file, std::ios::binary) << "patch-entry = other\n";
        }
        out.str("");
        CHECK(runVerify(verify, false, out, out) == ExitDamaged);
        CHECK(contains(out.str(), key));
        REQUIRE(w.run({target, "--build", "400"}, runUpdate) == ExitOk);
        CHECK(contains(w.out.str(), "done"));
        CHECK(textOf(readFile(file)) == "patch-entry = made up\n");
        CHECK(runVerify(verify, false, out, out) == ExitOk);
        REQUIRE(w.run({target, "--build", "400"}, runUpdate) == ExitOk);
        CHECK(contains(w.out.str(), "already installed"));
    }
}

TEST_CASE("install and update take from a mirror what it has") {
    World w(kEnough);
    const TempFolder folder;
    const TempFolder mirror;
    const std::string target = folder.path.string();
    const std::string from = mirror.path.string();

    SECTION("all of it") {
        w.moveToMirror(mirror.path);
        REQUIRE(w.run({"--dry-run", "--mirror", from}) == ExitOk);
        CHECK(contains(w.out.str(), "from mirror"));
        CHECK(contains(w.out.str(), "to download   0.0 MB"));
        REQUIRE(w.run({target, "--mirror", from}) == ExitOk);
        CHECK(std::ranges::none_of(w.fake.requests, [](const std::string& address) {
            return address.starts_with(kHost + "/tpr/x/");
        }));
        CHECK(textOf(readFile(folder.path / kExePath)) == "the program");
        fs::remove(folder.path / kExePath);
        REQUIRE(w.run({target, "--build", "300", "--mirror", from}, runUpdate) == ExitOk);
        CHECK(textOf(readFile(folder.path / kExePath)) == "the program");
    }
    SECTION("a file that the server has in an archive, also if the copy is damaged") {
        const Blob blob = makeBlob({"units.xml"});
        const std::string key = toHex(blob.eKey);
        const fs::path copy = mirror.path / "data" / key.substr(0, 2) / key.substr(2, 2) / key;
        fs::create_directories(copy.parent_path());
        std::string bytes = textOf(blob.bytes);
        SECTION("good") {}
        SECTION("damaged") {
            bytes.back() ^= 1;
        }
        std::ofstream(copy, std::ios::binary) << bytes;
        CHECK(w.run({target, "--mirror", from}) == ExitOk);
    }
    SECTION("a folder that is no mirror") {
        CHECK(w.run({target, "--mirror", from}) == ExitUsage);
        CHECK(contains(w.err.str(), from));
        CHECK(w.fake.requests.empty());
    }
}

TEST_CASE("update finds the program files of a build that names its install manifest by content") {
    World w(kEnough);
    w.installByContent = true;
    w.addGameFile("mods/a.sc2mod/base.sc2data", "build 400", World::Place::Loose);
    w.addProgram("Support64/a.dll", "library of 400", World::Place::Loose);
    w.publish(400);
    const TempFolder folder;
    const std::string target = folder.path.string();
    REQUIRE(w.run({target}) == ExitOk);
    REQUIRE(w.run({target, "--build", "400"}, runUpdate) == ExitOk);
    CHECK(contains(w.out.str(), "already installed"));
    fs::remove(folder.path / kExePath);
    REQUIRE(w.run({target, "--build", "400"}, runUpdate) == ExitOk);
    CHECK(textOf(readFile(folder.path / kExePath)) == "the program");
}

TEST_CASE("install finds an archive of the mirror that today's CDN config does not name") {
    World w(kEnough);
    const TempFolder folder;
    const TempFolder mirror;
    // As if the archive had been dropped: only the mirror still has the file.
    const std::string content = "file0";
    const std::string address = World::blobUrl(w.eKeyOf[content]);
    const Blob blob = makeBlob({content});
    w.fake.answers.erase(address);
    const IndexFile index = makeIndex(
        {{blob.eKey, static_cast<std::uint32_t>(blob.bytes.size()), 3}});
    const std::string name = toHex(index.name);
    const fs::path path = mirror.path / "data" / name.substr(0, 2) / name.substr(2, 2);
    fs::create_directories(path);
    std::ofstream(path / name, std::ios::binary) << "gap" << textOf(blob.bytes);
    std::ofstream(path / (name + ".index"), std::ios::binary) << textOf(index.bytes);
    CHECK(w.run({folder.path.string()}) == ExitBuildNotUsable);
    const TempFolder other;
    CHECK(w.run({other.path.string(), "--mirror", mirror.path.string()}) == ExitOk);
}

TEST_CASE("install says what no server has before it writes anything") {
    World w(kEnough);
    const TempFolder folder;
    const std::string target = folder.path.string();
    const auto drop = [&](const std::string& content) {
        w.fake.answers.erase(World::blobUrl(w.eKeyOf[content]));
    };
    SECTION("a needed program") {
        drop("the program");
        for (const auto& args : {std::vector<std::string>{"--dry-run"}, {target}}) {
            CHECK(w.run(args) == ExitBuildNotUsable);
            CHECK(contains(w.err.str(), kExePath));
        }
        CHECK(fs::is_empty(folder.path));
    }
    SECTION("the editor, which the game does not need") {
        w.addProgram("Support64/SC2Editor_x64.exe", "the editor", World::Place::Unlisted);
        w.addGameFile("mods/a.sc2mod/base.sc2data", "build 400", World::Place::Loose);
        w.publish(400);
        drop("the editor");
        REQUIRE(w.run({"--dry-run"}) == ExitOk);
        CHECK(contains(w.err.str(), "Support64/SC2Editor_x64.exe"));
        REQUIRE(w.run({target}) == ExitOk);
        CHECK(contains(w.err.str(), "Support64/SC2Editor_x64.exe"));
        CHECK_FALSE(fs::exists(folder.path / "Support64/SC2Editor_x64.exe"));
        CHECK(readMarker(folder.path)->leftOut == "Support64/SC2Editor_x64.exe");
        // It is not looked for again.
        REQUIRE(w.run({target, "--build", "400"}, runUpdate) == ExitOk);
        CHECK(contains(w.out.str(), "already installed"));
    }
    SECTION("a file that the client reads without a check") {
        w.addGameFile("mods/a.sc2mod/base.sc2data", "shaders/cache.bin", World::Place::Unlisted);
        w.addProgram("Support64/a.dll", "library of 400", World::Place::Loose);
        w.publish(400);
        drop("shaders/cache.bin");
        REQUIRE(w.run({target}) == ExitOk);
        CHECK(contains(w.err.str(), "mods/a.sc2mod/base.sc2data/shaders/cache.bin"));
    }
    SECTION("a server that cannot be asked is something else") {
        w.fake.answers[World::blobUrl(w.eKeyOf["the program"])] = {FakeHttp::status(500)};
        CHECK(w.run({target}) == ExitNetwork);
        CHECK(fs::is_empty(folder.path));
    }
}

TEST_CASE("install reports a damaged patch file before it writes anything") {
    World w(kEnough);
    const TempFolder folder;
    w.fake.answers[World::url("patch", toHex(keyNumber(3)))] = {FakeHttp::ok("XX, made up")};
    CHECK(w.run({folder.path.string()}) == ExitBuildNotUsable);
    CHECK(contains(w.err.str(), "patch manifest"));
    CHECK(fs::is_empty(folder.path));
}
