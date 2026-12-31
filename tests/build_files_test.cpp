// SPDX-License-Identifier: BSD-3-Clause
//
// A small made-up build: indexes, an encoding table and the files the build config names.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

#include "build_files.h"
#include "fake_http.h"
#include "fixtures.h"

using namespace casckit;

namespace {

const std::string kHost = "https://one.test";

struct World {
    FakeHttp fake;
    HttpClient http{fake, fastOptions()};
    ResolvedBuild build;
    std::vector<EncodingRow> encoding;
    Bytes archiveIndex;
    Bytes fileIndex;
    std::string archiveKey;
    std::string fileKey;

    static std::string url(const std::string& kind, const std::string& key,
                           const std::string& suffix = "") {
        return kHost + "/tpr/x/" + kind + "/" + key.substr(0, 2) + "/" + key.substr(2, 2) + "/" +
               key + suffix;
    }

    void serve(const std::string& address, const Bytes& bytes) {
        fake.answers[address] = {FakeHttp::ok(textOf(bytes))};
    }

    /// Offer an index under @p kind and return its key.
    std::string addIndex(const std::string& kind, const IndexFile& index) {
        const std::string key = toHex(index.name);
        serve(url(kind, key, ".index"), index.bytes);
        return key;
    }

    World() {
        build.cdn = {"tpr/x", {kHost}};
        const Blob table = [&] {
            encoding.push_back({keyNumber(1), keyNumber(11), 100, 50}); // root
            encoding.push_back({keyNumber(2), keyNumber(12), 200, 60}); // install
            encoding.push_back({keyNumber(3), keyNumber(13), 300, 70}); // download
            return makeBlob({textOf(makeEncoding(encoding))});
        }();
        serve(url("data", toHex(table.eKey)), table.bytes);

        const IndexFile archive = makeIndex({{keyNumber(20), 5, 0}});
        const IndexFile loose = makeIndex({{keyNumber(21), 6, 0}}, 0);
        archiveIndex = archive.bytes;
        fileIndex = loose.bytes;
        archiveKey = addIndex("data", archive);
        fileKey = addIndex("data", loose);
        build.cdnText = ConfigText::parse("archives = " + archiveKey + "\nfile-index = " +
                                          fileKey + "\n");
        build.buildText = ConfigText::parse(
            "encoding = " + toHex(md5(makeEncoding(encoding))) + " " + toHex(table.eKey) +
            "\nencoding-size = 1 " + std::to_string(table.bytes.size()) + "\n");
    }

    BuildFiles open() {
        auto files = BuildFiles::open(http, build);
        REQUIRE(files);
        return std::move(*files);
    }
};

std::string hex(std::uint8_t n) {
    return toHex(keyNumber(n));
}

/// A build config with the given lines.
ConfigText config(const std::string& text) {
    return ConfigText::parse(text);
}

/// The three fields every build config has.
std::string required() {
    return "encoding = " + hex(4) + " " + hex(14) + "\nencoding-size = 900 800\nroot = " + hex(1) +
           "\ninstall = " + hex(2) + " " + hex(12) + "\n";
}

bool contains(const std::string& text, std::string_view part) {
    return text.find(part) != std::string::npos;
}

} // namespace

TEST_CASE("indexFiles has each index as downloaded, and each is asked for once") {
    World w;
    const BuildFiles files = w.open();
    const std::vector<RawFile>& indexes = files.indexFiles();
    REQUIRE(indexes.size() == 2u);
    CHECK(indexes[0].key == w.archiveKey);
    CHECK(indexes[0].bytes == w.archiveIndex);
    CHECK(indexes[1].key == w.fileKey);
    CHECK(indexes[1].bytes == w.fileIndex);
    for (const std::string& key : {w.archiveKey, w.fileKey})
        CHECK(std::ranges::count(w.fake.requests, World::url("data", key, ".index")) == 1);
}

TEST_CASE("patch indexes are downloaded from the patch folder in config order") {
    World w;
    BuildFiles files = w.open();
    const IndexFile first = makeIndex({{keyNumber(30), 1, 0}});
    const IndexFile second = makeIndex({{keyNumber(31), 2, 0}});
    const IndexFile loose = makeIndex({{keyNumber(32), 3, 0}}, 0);
    const std::string a = w.addIndex("patch", first);
    const std::string b = w.addIndex("patch", second);
    const std::string c = w.addIndex("patch", loose);
    w.fake.requests.clear();

    const auto indexes = files.fetchPatchIndexes(
        config("patch-file-index = " + c + "\npatch-archives = " + a + " " + b +
               "\narchive-group = " + hex(40) + "\npatch-archive-group = " + hex(41) + "\n"));
    REQUIRE(indexes);
    REQUIRE(indexes->size() == 3u);
    CHECK((*indexes)[0].key == a);
    CHECK((*indexes)[0].bytes == first.bytes);
    CHECK((*indexes)[1].key == b);
    CHECK((*indexes)[1].bytes == second.bytes);
    CHECK((*indexes)[2].key == c);
    CHECK((*indexes)[2].bytes == loose.bytes);
    CHECK(w.fake.requests.size() == 3u);
}

TEST_CASE("patch indexes that are absent give no files") {
    World w;
    BuildFiles files = w.open();
    w.fake.requests.clear();
    const auto indexes = files.fetchPatchIndexes(w.build.cdnText);
    REQUIRE(indexes);
    CHECK(indexes->empty());
    CHECK(w.fake.requests.empty());
}

TEST_CASE("patch indexes that are damaged, missing or badly named are errors") {
    World w;
    BuildFiles files = w.open();
    const std::string key = w.addIndex("patch", makeIndex({{keyNumber(30), 1, 0}}));
    const std::string address = World::url("patch", key, ".index");
    const auto run = [&](const std::string& text) {
        const auto indexes = files.fetchPatchIndexes(config(text));
        REQUIRE_FALSE(indexes);
        CHECK(indexes.error().code == ExitBuildNotUsable);
        return indexes.error().message;
    };
    SECTION("damaged") {
        w.fake.answers[address].front().body.front() ^= 1;
        CHECK(contains(run("patch-archives = " + key), "patch index"));
    }
    SECTION("missing") {
        w.fake.answers.erase(address);
        CHECK(contains(run("patch-file-index = " + key), "patch index"));
    }
    SECTION("a word that is not a key") {
        CHECK(contains(run("patch-archives = " + key + " ../x"), "'patch-archives'"));
        CHECK(contains(run("patch-file-index = x"), "'patch-file-index'"));
    }
}

TEST_CASE("configBlobs has the blobs of all manifests the build config names") {
    World w;
    const BuildFiles files = w.open();
    const auto blobs = files.configBlobs(config(
        required() + "download = " + hex(3) + " " + hex(13) + "\ndownload-size = 300 70\nsize = " +
        hex(5) + " " + hex(15) + "\nsize-size = 10 x\npatch-index = " + hex(6) + " " + hex(16) +
        "\n"));
    REQUIRE(blobs);
    CHECK(*blobs == WantedBlobs{{keyNumber(11), 50},
                                {keyNumber(12), 0},
                                {keyNumber(13), 70},
                                {keyNumber(14), 800},
                                {keyNumber(15), 0},
                                {keyNumber(16), 0}});
}

TEST_CASE("configBlobs skips absent fields and looks up a field without an EKey") {
    World w;
    const BuildFiles files = w.open();
    const auto blobs = files.configBlobs(config(required()));
    REQUIRE(blobs);
    CHECK(*blobs == WantedBlobs{{keyNumber(11), 50}, {keyNumber(12), 0}, {keyNumber(14), 800}});

    const auto lookedUp = files.configBlobs(config(required() + "download = " + hex(3) + "\n"));
    REQUIRE(lookedUp);
    CHECK(lookedUp->at(keyNumber(13)) == 70u);
}

TEST_CASE("configBlobs reports fields that are missing, not keys or not in the table") {
    World w;
    const BuildFiles files = w.open();
    const auto run = [&](const std::string& text) {
        const auto blobs = files.configBlobs(config(text));
        REQUIRE_FALSE(blobs);
        CHECK(blobs.error().code == ExitBuildNotUsable);
        return blobs.error().message;
    };
    const std::string encoding = "encoding = " + hex(4) + " " + hex(14) + "\n";
    const std::string root = "root = " + hex(1) + "\n";
    const std::string install = "install = " + hex(2) + " " + hex(12) + "\n";
    CHECK(contains(run(root + install), "'encoding'"));
    CHECK(contains(run(encoding + install), "'root'"));
    CHECK(contains(run(encoding + root), "'install'"));
    CHECK(contains(run(required() + "size = x " + hex(5)), "'size'"));
    CHECK(contains(run(required() + "size = " + hex(5) + " x"), "'size'"));
    CHECK(contains(run(encoding + install + "root = " + hex(9)), "lacks the root manifest"));
    CHECK(contains(run(required() + "download = " + hex(9)), "lacks the download manifest"));
}

TEST_CASE("dropLost takes out the lists that no server has") {
    World w;
    BuildFiles files = w.open();
    const ConfigText text =
        config(required() + "download = " + hex(3) + " " + hex(13) + "\nsize = " + hex(5) + " " +
               hex(15) + "\npatch-index = " + hex(6) + " " + hex(16) + "\n");
    WantedBlobs wanted = *files.configBlobs(text);
    const std::string size = World::url("data", hex(15));
    const std::string patchIndex = World::url("data", hex(16));
    const std::string download = World::url("data", hex(13));
    w.fake.requests.clear();

    SECTION("all are gone, and nothing else is asked for") {
        const std::size_t before = wanted.size();
        REQUIRE(files.dropLost(text, wanted));
        CHECK_FALSE(wanted.contains(keyNumber(13)));
        CHECK_FALSE(wanted.contains(keyNumber(15)));
        CHECK_FALSE(wanted.contains(keyNumber(16)));
        CHECK(wanted.size() == before - 3);
        CHECK(files.lost() == std::vector<std::string>{"size", "patch-index", "download"});
        // One wrong answer is not enough.
        CHECK(w.fake.requests == std::vector<std::string>{size, size, patchIndex, patchIndex,
                                                          download, download});
    }
    SECTION("they are there") {
        w.serve(size, bytesOf("x"));
        w.serve(download, bytesOf("x"));
        w.fake.answers[patchIndex] = {FakeHttp::status(404), FakeHttp::ok("x")};
        const WantedBlobs before = wanted;
        REQUIRE(files.dropLost(text, wanted));
        CHECK(wanted == before);
        CHECK(files.lost().empty());
    }
    SECTION("the server cannot be asked") {
        w.fake.downHosts = {"one.test"};
        const auto done = files.dropLost(text, wanted);
        REQUIRE_FALSE(done);
        CHECK(done.error().code == ExitNetwork);
        CHECK(files.lost().empty());
    }
}

TEST_CASE("the patch manifest is downloaded as it is") {
    World w;
    BuildFiles files = w.open();
    const Bytes manifest = bytesOf("PA made up");
    const std::string address = World::url("patch", hex(50));
    w.serve(address, manifest);
    const std::string field = "patch = " + hex(50) + "\n";

    for (const std::string& text : {field, field + "patch-size = 10\n"}) {
        const auto file = files.fetchPatchManifest(config(text));
        REQUIRE(file);
        REQUIRE(file->has_value());
        CHECK((*file)->key == hex(50));
        CHECK((*file)->bytes == manifest);
    }
}

TEST_CASE("a build without a patch manifest has none") {
    World w;
    BuildFiles files = w.open();
    w.fake.requests.clear();
    const auto file = files.fetchPatchManifest(w.build.buildText);
    REQUIRE(file);
    CHECK_FALSE(file->has_value());
    CHECK(w.fake.requests.empty());
}

TEST_CASE("a patch manifest that no server has is left out") {
    World w;
    w.build.cdn.plainServers = {"http://plain.test"};
    BuildFiles files = w.open();
    const std::string address = World::url("patch", hex(50));
    // It has no checksum, so it is not taken from a server without https.
    w.serve("http://plain.test" + address.substr(kHost.size()), bytesOf("PA made up"));
    w.fake.requests.clear();
    const auto file = files.fetchPatchManifest(config("patch = " + hex(50) + "\n"));
    REQUIRE(file);
    CHECK_FALSE(file->has_value());
    CHECK(files.lost() == std::vector<std::string>{"patch"});
    CHECK(w.fake.requests == std::vector<std::string>{address, address});
}

TEST_CASE("a wrong patch manifest is an error") {
    World w;
    BuildFiles files = w.open();
    const std::string address = World::url("patch", hex(50));
    w.serve(address, bytesOf("PA made up"));
    std::string text = "patch = " + hex(50) + "\n";
    ExitCode code = ExitBuildNotUsable;
    SECTION("wrong start") {
        w.serve(address, bytesOf("PX made up"));
    }
    SECTION("too short") {
        w.serve(address, bytesOf("P"));
    }
    SECTION("wrong size") {
        text += "patch-size = 11\n";
    }
    SECTION("a size that is not a number") {
        text += "patch-size = 10x\n";
    }
    SECTION("a word that is not a key") {
        text = "patch = x\n";
    }
    SECTION("the server is down") {
        w.fake.downHosts = {"one.test"};
        code = ExitNetwork;
    }
    const auto file = files.fetchPatchManifest(config(text));
    REQUIRE_FALSE(file);
    CHECK(file.error().code == code);
    CHECK(contains(file.error().message, "patch"));
}
