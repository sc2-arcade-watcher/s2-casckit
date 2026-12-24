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
#include <whiteout/storages/casc/raw_store_writer.h>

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
    InstallEnvironment environment;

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

    /// @p more game files are added. A store needs about 200 to have one in each .idx bucket.
    explicit World(int more = 0) {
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
        if (more > 0)
            addGameFile("mods/a.sc2mod/base.sc2data", "shaders/unchecked.bin", Place::Loose);
        for (int i = 0; i < more; ++i)
            addGameFile("mods/a.sc2mod/base.sc2data", "file" + std::to_string(i),
                        i % 4 == 0 ? Place::Loose : Place::Archive);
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
            "root = " + toHex(rootRow.cKey) + "\ninstall = " + toHex(install.cKey) + " " +
            toHex(install.eKey) + "\nencoding = " + toHex(md5(table)) + " " +
            toHex(tableBlob.eKey) + "\nencoding-size = " + std::to_string(table.size()) + " " +
            std::to_string(tableBlob.bytes.size()) + "\npatch = " + patchKey +
            "\npatch-size = 11\n";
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
        return runInstall(args, http, pins, out, err, environment);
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
    CHECK(options->textLocaleGiven);
    CHECK_FALSE(options->assetLocaleGiven);
    CHECK(parseInstallArgs({"--dry-run"}));
    CHECK(parseInstallArgs({"folder"})->verify);
    CHECK_FALSE(parseInstallArgs({"folder", "--no-verify"})->verify);
    CHECK(parseInstallArgs({"--help"})->help);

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

namespace {

constexpr int kEnough = 300;

/// What a second run must not download again.
bool asked(const World& w, const std::string& url) {
    return std::ranges::find(w.fake.requests, url) != w.fake.requests.end();
}

} // namespace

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
                           content == "the program" || content.starts_with("library");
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
        w.fake.answers["https://us.version.battle.net/v2/products/s2c/cdns"] = {FakeHttp::ok(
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
        const auto kept = w.fake.answers.at(url);
        w.fake.answers.erase(url);
        CHECK(w.run({target, "--text-locale", "deDE"}) == ExitBuildNotUsable);
        CHECK(contains(w.err.str(), "Run the same command again"));
        CHECK_FALSE(fs::exists(folder.path / ".build.info"));
        CHECK(fs::exists(folder.path / "casckit-install.txt"));
        w.fake.answers[url] = kept;
        w.fake.requests.clear();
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
        CHECK(asked(w, loose));
    }
    SECTION("in the program files, with the game data complete") {
        stopAt(exe);
        finish({target});
        CHECK(asked(w, exe));
        CHECK_FALSE(asked(w, loose));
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
        CHECK_FALSE(asked(w, exe));
        CHECK_FALSE(asked(w, loose));
    }
    SECTION("but not with other options") {
        stopAt(exe);
        for (const Args& args : {Args{target, "--text-locale", "enUS"},
                                 Args{target, "--asset-locale", "deDE"},
                                 Args{target, "--build", "299"}}) {
            CHECK(w.run(args) == ExitFolder);
            CHECK(contains(w.err.str(), "build 300 with deDE texts and enUS voices"));
        }
        CHECK(w.fake.requests.empty());
    }
    SECTION("but not with damaged game data") {
        stopAt(exe);
        finish({target});
        // All data was complete before this file was written, so a stop cannot explain damage.
        fs::rename(folder.path / ".build.info", folder.path / ".build.info.tmp");
        const fs::path data = folder.path / "SC2Data" / "data" / "data.000";
        const auto size = fs::file_size(data);
        std::fstream file(data, std::ios::binary | std::ios::in | std::ios::out);
        file.seekp(static_cast<std::streamoff>(size / 2));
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
    const auto kept = w.fake.answers.at(exe);
    w.fake.answers.erase(exe);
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

TEST_CASE("install reports a damaged patch file before it writes anything") {
    World w(kEnough);
    const TempFolder folder;
    w.fake.answers[World::url("patch", toHex(keyNumber(3)))] = {FakeHttp::ok("XX, made up")};
    CHECK(w.run({folder.path.string()}) == ExitBuildNotUsable);
    CHECK(contains(w.err.str(), "patch manifest"));
    CHECK(fs::is_empty(folder.path));
}
