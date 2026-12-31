// SPDX-License-Identifier: BSD-3-Clause
//
// A server with whole made-up builds: configs, indexes, an archive, loose files and all manifests.
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <whiteout/storages/casc/mndx_builder.h>

#include "fake_http.h"
#include "fixtures.h"
#include "install.h"

namespace fs = std::filesystem;
namespace casc = whiteout::storages::casc;
using namespace casckit;
using Args = std::vector<std::string_view>;

inline const std::string kHost = "https://one.test";
inline const std::string kExePath = "Versions/Base300/SC2_x64.exe";

inline Bytes readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

inline bool contains(const std::string& text, std::string_view part) {
    return text.find(part) != std::string::npos;
}

/// Take the product out of the marker in @p folder, as in one of an early install.
inline void forgetProduct(const fs::path& folder) {
    const fs::path file = folder / "casckit-install.txt";
    std::string text = textOf(readFile(file));
    const std::size_t line = text.find("product = ");
    REQUIRE(line != std::string::npos);
    text.erase(line, text.find('\n', line) + 1 - line);
    std::ofstream(file, std::ios::binary) << text;
}

/// Enough game files for a store, which needs one in each of 16 .idx buckets.
constexpr int kEnough = 300;

struct World {
    enum class Place { Archive, Loose, Unlisted };

    FakeHttp fake;
    HttpClient http{fake, fastOptions()};
    std::vector<PinList> pins;
    std::ostringstream out;
    std::ostringstream err;
    InstallEnvironment environment;

    std::vector<EncodingRow> encoding;
    std::vector<InstallFile> programs;
    std::map<std::string, Key> eKeyOf; ///< By content.
    Bytes archive = bytesOf("something at the start");
    std::vector<IndexEntry> archiveIndex;
    std::vector<IndexEntry> looseIndex;
    std::optional<casc::MndxBuilder> root;
    std::string moreConfig; ///< Further lines for the build config.
    bool installByContent = false; ///< The build config names it only so, as before 4.x.

    /// Two lists that no server has, for the next build.
    void nameLostLists() {
        moreConfig = "size = " + toHex(keyNumber(5)) + " " + toHex(keyNumber(15)) +
                     "\npatch-index = " + toHex(keyNumber(6)) + " " + toHex(keyNumber(16)) + "\n";
    }

    /// A patch config, for the next build. Returns its key.
    std::string namePatchConfig() {
        const std::string text = "patch-entry = made up\n";
        const std::string key = md5Hex(bytesOf(text));
        fake.answers[url("config", key)] = {FakeHttp::ok(text)};
        moreConfig = "patch-config = " + key + "\n";
        return key;
    }

    static std::string url(const std::string& kind, const std::string& key,
                           const std::string& suffix = "") {
        return kHost + "/tpr/x/" + kind + "/" + key.substr(0, 2) + "/" + key.substr(2, 2) + "/" +
               key + suffix;
    }

    /// Offer @p content on the server and list it in the encoding table.
    EncodingRow add(const std::string& content, Place place) {
        const Blob blob = makeBlob({content});
        const auto size = static_cast<std::uint32_t>(blob.bytes.size());
        if (place == Place::Archive) {
            append(archive, bytesOf("gap"));
            archiveIndex.push_back({blob.eKey, size, static_cast<std::uint32_t>(archive.size())});
            append(archive, blob.bytes);
        } else {
            fake.answers[url("data", toHex(blob.eKey))] = {FakeHttp::ok(textOf(blob.bytes))};
            if (place == Place::Loose)
                looseIndex.push_back({blob.eKey, size, 0});
        }
        eKeyOf[content] = blob.eKey;
        encoding.push_back({md5(bytesOf(content)), blob.eKey, content.size(), size, 0});
        return encoding.back();
    }

    /// Add a program file or replace it.
    void addProgram(const std::string& path, const std::string& content, Place place) {
        std::erase_if(programs, [&](const InstallFile& file) { return file.path == path; });
        const EncodingRow row = add(content, place);
        programs.push_back({path, row.cKey, static_cast<std::uint32_t>(row.size), true});
    }

    void addGameFile(const std::string& package, const std::string& content, Place place) {
        const EncodingRow row = add(content, place);
        REQUIRE(root->add({package, content, row.cKey, static_cast<std::uint32_t>(row.size)}));
    }

    /// Build 300, pinned, with @p more game files.
    explicit World(int more = 0) {
        addProgram(kExePath, "the program", Place::Unlisted);
        addProgram("Support64/a.dll", "library a", Place::Archive);
        addProgram("Support64/b.dll", "library b", Place::Loose);
        addProgram("Support/BlizzardBrowser/c.exe", "browser", Place::Archive);
        addProgram("Support/other.dll", "not needed", Place::Archive);

        const auto source = casc::MndxCatalog::open(readFile(CASCKIT_TEST_ROOT), {});
        REQUIRE(source);
        root = casc::MndxBuilder::from(*source);
        REQUIRE(root);
        addGameFile("mods/a.sc2mod/base.sc2data", "units.xml", Place::Archive);
        addGameFile("mods/a.sc2mod/enus.sc2data", "english.txt", Place::Loose);
        addGameFile("mods/a.sc2mod/dede.sc2data", "german, which is longer.txt", Place::Archive);
        if (more > 0)
            addGameFile("mods/a.sc2mod/base.sc2data", "shaders/unchecked.bin", Place::Loose);
        for (int i = 0; i < more; ++i) {
            addGameFile("mods/a.sc2mod/base.sc2data", "file" + std::to_string(i),
                        i % 4 == 0 ? Place::Loose : Place::Archive);
            // One of each of the other encodings: file1 and file2.
            encoding.back().spec = i < 3 ? static_cast<std::uint32_t>(i) : 0;
        }
        publish(300);
    }

    /// Put the manifests, indexes and configs on the server and pin the build. What was there of
    /// earlier builds stays.
    void publish(std::uint32_t number) {
        const EncodingRow rootRow = add(textOf(*root->build()), Place::Loose);
        const EncodingRow install = add(textOf(makeInstallManifest(programs)), Place::Archive);
        const Bytes table = makeEncoding(encoding);
        const Blob tableBlob = makeBlob({textOf(table)});
        fake.answers[url("data", toHex(tableBlob.eKey))] = {
            FakeHttp::ok(textOf(tableBlob.bytes))};

        const IndexFile index = makeIndex(archiveIndex);
        const IndexFile fileIndex = makeIndex(looseIndex, 0);
        // As on the real servers, an archive has the name of its index.
        fake.answers[url("data", toHex(index.name))] = {FakeHttp::ok(textOf(archive))};
        fake.answers[url("data", toHex(index.name), ".index")] = {
            FakeHttp::ok(textOf(index.bytes))};
        fake.answers[url("data", toHex(fileIndex.name), ".index")] = {
            FakeHttp::ok(textOf(fileIndex.bytes))};

        const IndexFile patchArchives = makeIndex({{keyNumber(1), 5, 0}});
        const IndexFile patchFiles = makeIndex({{keyNumber(2), 6, 0}}, 0);
        for (const IndexFile& patch : {patchArchives, patchFiles})
            fake.answers[url("patch", toHex(patch.name), ".index")] = {
                FakeHttp::ok(textOf(patch.bytes))};
        const std::string patchKey = toHex(keyNumber(3));
        fake.answers[url("patch", patchKey)] = {FakeHttp::ok("PA, made up")};

        const std::string cdn = "archives = " + toHex(index.name) +
                                "\nfile-index = " + toHex(fileIndex.name) +
                                "\narchive-group = " + toHex(keyNumber(4)) +
                                "\npatch-archives = " + toHex(patchArchives.name) +
                                "\npatch-file-index = " + toHex(patchFiles.name) + "\n";
        const std::string build =
            "root = " + toHex(rootRow.cKey) + "\ninstall = " + toHex(install.cKey) +
            (installByContent ? "" : " " + toHex(install.eKey)) + "\nencoding = " + toHex(md5(table)) + " " +
            toHex(tableBlob.eKey) + "\nencoding-size = " + std::to_string(table.size()) + " " +
            std::to_string(tableBlob.bytes.size()) + "\npatch = " + patchKey +
            "\npatch-size = 11\n" + moreConfig;
        const std::string cdnKey = md5Hex(bytesOf(cdn));
        const std::string buildKey = md5Hex(bytesOf(build));
        fake.answers[url("config", cdnKey)] = {FakeHttp::ok(cdn)};
        fake.answers[url("config", buildKey)] = {FakeHttp::ok(build)};
        if (pins.empty())
            pins = {{"s2", {}, {}, {{"us", {"tpr/x", {kHost}}}}}};
        pins[0].cdnConfig = cdnKey;
        pins[0].builds.insert(pins[0].builds.begin(),
                              {number, "5.0.0." + std::to_string(number), buildKey});
    }

    /// Make the newest pinned build one of another product instead.
    void moveTo(const std::string& product) {
        pins.push_back({product, pins[0].cdnConfig, {pins[0].builds.front()}, pins[0].cdns});
        pins[0].builds.erase(pins[0].builds.begin());
    }

    /// Publish build @p number of Heroes of the Storm, which is then live.
    void publishHeroes(std::uint32_t number) {
        std::erase_if(programs, [](const InstallFile& file) { return file.path == kExePath; });
        addProgram("Versions/Base" + std::to_string(number) + "/HeroesOfTheStorm_x64.exe",
                   "the program of Heroes", Place::Loose);
        addGameFile("mods/h.stormmod/base.stormdata", "hero.xml", Place::Loose);
        addGameFile("mods/h.stormmod/dede.stormdata", "a German hero.txt", Place::Loose);
        publish(number);
        moveTo("hero");
        setLive(number, "hero");
    }

    /// Take a file off the server, but only once it has been asked whether files that no index lists
    /// are there, so that the download itself breaks off. Returns the answers to put back.
    std::deque<FakeHttp::Response> loseLater(const std::string& address) {
        const auto kept = fake.answers.at(address);
        const bool listed = std::ranges::any_of(looseIndex, [&](const IndexEntry& entry) {
            return address == blobUrl(entry.eKey);
        });
        fake.answers[address] = {FakeHttp::status(404)};
        if (!listed)
            fake.answers[address].push_front(kept.front());
        return kept;
    }

    /// Move a file from the server into the mirror in @p folder.
    void moveToMirror(const fs::path& folder, const std::string& address) {
        const auto at = fake.answers.find(address);
        REQUIRE(at != fake.answers.end());
        const fs::path path = folder / address.substr((kHost + "/tpr/x/").size());
        fs::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary) << textOf(at->second.front().body);
        fake.answers.erase(at);
    }

    /// Move all files there.
    void moveToMirror(const fs::path& folder) {
        std::vector<std::string> addresses;
        for (const auto& [address, answer] : fake.answers)
            if (address.starts_with(kHost + "/tpr/x/"))
                addresses.push_back(address);
        for (const std::string& address : addresses)
            moveToMirror(folder, address);
    }

    /// Let the version server name pinned build @p number as the live one.
    void setLive(std::uint32_t number, const std::string& product = "s2") {
        const Pin& pin = *std::ranges::find(pins, product, &PinList::product)->find(number);
        const std::string region = product == "s2c" ? "cn" : "us";
        const std::string address =
            "https://us.version.battle.net/v2/products/" + product + "/versions";
        fake.answers[address] = {FakeHttp::ok(
            "Region!STRING:0|BuildConfig!HEX:16|CDNConfig!HEX:16|BuildId!DEC:4|"
            "VersionsName!String:0\n" + region + "|" +
            pin.buildConfig + "|" + pins[0].cdnConfig + "|" + std::to_string(number) + "|" +
            pin.version + "\n")};
    }

    static std::string blobUrl(const Key& eKey) {
        return url("data", toHex(eKey));
    }

    bool asked(const std::string& address) const {
        return std::ranges::find(fake.requests, address) != fake.requests.end();
    }

    /// Run `install`, or another command.
    int run(const std::vector<std::string>& args, decltype(&runInstall) command = runInstall) {
        return run(Args(args.begin(), args.end()), command);
    }
    int run(std::initializer_list<std::string_view> args,
            decltype(&runInstall) command = runInstall) {
        return run(Args(args), command);
    }
    int run(const Args& args, decltype(&runInstall) command = runInstall) {
        out.str("");
        err.str("");
        return command(args, http, pins, out, err, environment);
    }
};
