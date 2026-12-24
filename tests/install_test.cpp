// SPDX-License-Identifier: BSD-3-Clause
//
// A whole made-up build: configs, indexes, an archive, loose files and all manifests.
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

#include <whiteout/storages/casc/mndx_builder.h>

#include "fake_http.h"
#include "fixtures.h"
#include "install.h"

namespace fs = std::filesystem;
namespace casc = whiteout::storages::casc;
using namespace casckit;
using Args = std::vector<std::string_view>;

namespace {

const std::string kHost = "https://one.test";
const std::string kExePath = "Versions/Base300/SC2_x64.exe";

Bytes readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

bool contains(const std::string& text, std::string_view part) {
    return text.find(part) != std::string::npos;
}

struct World {
    enum class Place { Archive, Loose, Unlisted };

    FakeHttp fake;
    HttpClient http{fake, fastOptions()};
    std::vector<PinList> pins;
    std::ostringstream out;
    std::ostringstream err;

    std::vector<EncodingRow> encoding;
    std::vector<InstallFile> programs;
    std::map<std::string, Key> eKeyOf; ///< By content.
    Bytes archive = bytesOf("something at the start");
    std::vector<IndexEntry> archiveIndex;
    std::vector<IndexEntry> looseIndex;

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
        encoding.push_back({md5(bytesOf(content)), blob.eKey, content.size(), size});
        return encoding.back();
    }

    void addProgram(const std::string& path, const std::string& content, Place place) {
        const EncodingRow row = add(content, place);
        programs.push_back({path, row.cKey, static_cast<std::uint32_t>(row.size), true});
    }

    World() {
        addProgram(kExePath, "the program", Place::Unlisted);
        addProgram("Support64/a.dll", "library a", Place::Archive);
        addProgram("Support64/b.dll", "library b", Place::Loose);
        addProgram("Support/other.dll", "not needed", Place::Archive);

        const auto source = casc::MndxCatalog::open(readFile(CASCKIT_TEST_ROOT), {});
        REQUIRE(source);
        auto root = casc::MndxBuilder::from(*source);
        REQUIRE(root);
        const auto addGameFile = [&](const std::string& package, const std::string& content,
                                     Place place) {
            const EncodingRow row = add(content, place);
            REQUIRE(root->add({package, content, row.cKey, static_cast<std::uint32_t>(row.size)}));
        };
        addGameFile("mods/a.sc2mod/base.sc2data", "units.xml", Place::Archive);
        addGameFile("mods/a.sc2mod/enus.sc2data", "english.txt", Place::Loose);
        addGameFile("mods/a.sc2mod/dede.sc2data", "german, which is longer.txt", Place::Archive);
        publish(*root->build());
    }

    /// Put the manifests, indexes and configs on the server.
    void publish(const Bytes& root) {
        const EncodingRow rootRow = add(textOf(root), Place::Loose);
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

        const std::string cdn = "archives = " + toHex(index.name) +
                                "\nfile-index = " + toHex(fileIndex.name) + "\n";
        const std::string build =
            "root = " + toHex(rootRow.cKey) + "\ninstall = " + toHex(install.cKey) + " " +
            toHex(install.eKey) + "\nencoding = " + toHex(md5(table)) + " " +
            toHex(tableBlob.eKey) + "\nencoding-size = " + std::to_string(table.size()) + " " +
            std::to_string(tableBlob.bytes.size()) + "\n";
        const std::string cdnKey = md5Hex(bytesOf(cdn));
        const std::string buildKey = md5Hex(bytesOf(build));
        fake.answers[url("config", cdnKey)] = {FakeHttp::ok(cdn)};
        fake.answers[url("config", buildKey)] = {FakeHttp::ok(build)};
        pins = {{"s2c",
                 {{300, "5.0.0.300", buildKey, cdnKey, toHex(eKeyOf["the program"])}},
                 {{"us", {"tpr/x", {kHost}}}}}};
    }

    int run(const Args& args) {
        out.str("");
        err.str("");
        return runInstall(args, http, pins, out, err);
    }
};

} // namespace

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
    CHECK(parseInstallArgs({"--dry-run"}));
    CHECK(parseInstallArgs({"--help"})->help);

    const std::vector<Args> bad = {{},
                                   {"folder"},
                                   {"--client-files-only"},
                                   {"a", "b", "--dry-run"},
                                   {"a", "--dry-run", "--client-files-only"},
                                   {"--dry-run", "--text-locale"},
                                   {"--dry-run", "--text-locale", "enGB"},
                                   {"--dry-run", "--asset-locale", "enus"},
                                   {"--dry-run", "--build"},
                                   {"--dry-run", "--build", "x"},
                                   {"--dry-run", "--json"},
                                   {"--dry-run", ""}};
    for (std::size_t i = 0; i < bad.size(); ++i) {
        INFO("case " << i);
        CHECK_FALSE(parseInstallArgs(bad[i]));
    }
}

TEST_CASE("install without a mode says that the game data is not available yet") {
    World w;
    CHECK(w.run({"folder"}) == ExitUsage);
    CHECK(contains(w.err.str(), "not available yet"));
    CHECK(w.fake.requests.empty());
}

TEST_CASE("install --dry-run shows what is needed") {
    World w;
    REQUIRE(w.run({"--dry-run"}) == ExitOk);
    const std::string text = w.out.str();
    INFO(text);
    CHECK(contains(text, "5.0.0.300 (pinned)"));
    CHECK(contains(text, "2 files of 2 packages"));
    CHECK(contains(text, "3 files, "));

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
    CHECK_FALSE(fs::exists(fs::path(target) / "Support"));

    SECTION("and a second run fetches only what is missing or damaged") {
        std::ofstream(fs::path(target) / "Support64/b.dll", std::ios::binary) << "library x";
        w.fake.requests.clear();
        REQUIRE(w.run({target, "--client-files-only"}) == ExitOk);
        CHECK(contains(w.out.str(), "3 files, 2 there already"));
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
