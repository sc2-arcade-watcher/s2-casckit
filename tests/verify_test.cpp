// SPDX-License-Identifier: BSD-3-Clause
//
// A small made-up store, whole and damaged in several ways.
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <whiteout/storages/casc/raw_store_writer.h>

#include "fixtures.h"
#include "verify.h"

namespace fs = std::filesystem;
namespace casc = whiteout::storages::casc;
using namespace casckit;
using Kind = casc::StoreProblemKind;

namespace {

bool contains(const std::string& text, std::string_view part) {
    return text.find(part) != std::string::npos;
}

struct Store {
    TempFolder temp;
    fs::path root = temp.path / "game";
    std::string buildKey;
    std::string indexKey;
    std::ostringstream out;
    std::ostringstream err;

    Store() {
        const std::u8string name = root.u8string();
        auto writer = casc::RawStoreWriter::create(std::string(name.begin(), name.end()));
        REQUIRE(writer);
        // Enough for each of the 16 buckets to get some.
        std::vector<IndexEntry> entries;
        for (int i = 0; i < 200; ++i) {
            const std::string text = "file " + std::to_string(i);
            const Blob blob = makeBlob({text, "second chunk"});
            REQUIRE(writer->addBlob(blob.eKey, blob.bytes));
            entries.push_back({blob.eKey, static_cast<std::uint32_t>(blob.bytes.size()), 0});
        }
        REQUIRE(writer->addRawBlob(keyNumber(1), bytesOf("PA, a patch manifest")));

        const IndexFile index = makeIndex(entries);
        indexKey = toHex(index.name);
        REQUIRE(writer->addArchiveIndex(indexKey, index.bytes));
        const Bytes build = bytesOf("# Build Configuration\n\nroot = 00\n");
        const Bytes cdn = bytesOf("# CDN Configuration\n\narchives = " + indexKey + "\n");
        buildKey = md5Hex(build);
        REQUIRE(writer->addConfig(buildKey, build));
        REQUIRE(writer->addConfig(md5Hex(cdn), cdn));
        const Bytes info = bytesOf("Branch!STRING:0|Active!DEC:1|Build Key!HEX:16|CDN Key!HEX:16\n"
                                   "us|1|" +
                                   buildKey + "|" + md5Hex(cdn) + "\n");
        const bool finished = writer->finish(info);
        INFO(writer->detail());
        REQUIRE(finished);
    }

    int verify(bool json = false) {
        out.str("");
        err.str("");
        const std::string folder = root.string();
        std::vector<std::string_view> args = {folder};
        if (json)
            args.push_back("--json");
        return runVerify(args, false, out, err);
    }

    fs::path config(const std::string& key) const {
        return root / "SC2Data/config" / key.substr(0, 2) / key.substr(2, 2) / key;
    }

    /// Change a byte in the second chunk of the first blob.
    void damageBlob() const {
        const fs::path data = root / "SC2Data/data/data.000";
        std::ifstream in(data, std::ios::binary);
        std::string bytes{std::istreambuf_iterator<char>(in), {}};
        in.close();
        const std::size_t at = bytes.find("second chunk");
        REQUIRE(at != std::string::npos);
        bytes[at] = 'S';
        std::ofstream(data, std::ios::binary) << bytes;
    }
};

casc::StoreVerifyReport reportWith(std::vector<casc::StoreProblem> problems) {
    casc::StoreVerifyReport report;
    report.problems = std::move(problems);
    return report;
}

std::string printed(const casc::StoreVerifyReport& report, bool json = false) {
    std::ostringstream out;
    printReport(report, verdict(report), json, out);
    return out.str();
}

} // namespace

TEST_CASE("verify arguments") {
    CHECK(parseVerifyArgs({"game"})->folder == "game");
    CHECK_FALSE(parseVerifyArgs({"game"})->json);
    CHECK(parseVerifyArgs({"--json", "game"})->json);
    CHECK(parseVerifyArgs({"--help"})->help);
    CHECK(parseVerifyArgs({}).error() == "which folder?");
    CHECK(parseVerifyArgs({"a", "b"}).error() == "more than one folder given");
    CHECK(parseVerifyArgs({"a", "--fix"}).error() == "unknown argument '--fix'");
    CHECK(parseVerifyArgs({"a", ""}).error() == "unknown argument ''");
}

TEST_CASE("a whole store is ok") {
    Store store;
    CHECK(store.verify() == ExitOk);
    INFO(store.out.str());
    CHECK(contains(store.out.str(), "2 configs, 1 indexes, 200 files\n"));
    CHECK(contains(store.out.str(), "no checksum   1 patch manifests\n"));
    CHECK(contains(store.out.str(), "not checked   the program files"));
    CHECK(contains(store.out.str(), "result        ok\n"));
    CHECK(store.err.str().empty());

    CHECK(store.verify(true) == ExitOk);
    CHECK(store.out.str().starts_with("{\"result\":\"ok\",\"program_files_checked\":false,"));
    CHECK(contains(store.out.str(), "\"blobs\":200,\"raw_blobs\":1,\"partial_blobs\":0,"
                                    "\"problem_count\":0,\"problems\":[]}\n"));
}

TEST_CASE("a changed byte is found") {
    Store store;
    store.damageBlob();
    CHECK(store.verify() == ExitDamaged);
    INFO(store.out.str());
    CHECK(contains(store.out.str(), "damaged-blob: SC2Data/data/data.000: "));
    CHECK(contains(store.out.str(), "result        damaged, 1 problem\n"));

    CHECK(store.verify(true) == ExitDamaged);
    CHECK(store.out.str().starts_with("{\"result\":\"damaged\","));
    CHECK(contains(store.out.str(), "\"problem_count\":1,\"problems\":[{\"kind\":\"damaged-blob\","
                                    "\"file\":\"SC2Data/data/data.000\",\"text\":\""));
}

TEST_CASE("missing files make a store damaged") {
    Store store;
    SECTION(".build.info") {
        fs::remove(store.root / ".build.info");
        CHECK(store.verify() == ExitDamaged);
        CHECK(contains(store.out.str(), "build-info: .build.info: "));
    }
    SECTION("a config") {
        REQUIRE(fs::remove(store.config(store.buildKey)));
        CHECK(store.verify() == ExitDamaged);
        CHECK(contains(store.out.str(), "config-missing: SC2Data/config/"));
    }
    SECTION("an index") {
        REQUIRE(fs::remove(store.root / "SC2Data/indices" / (store.indexKey + ".index")));
        CHECK(store.verify() == ExitDamaged);
        CHECK(contains(store.out.str(), "index-missing: SC2Data/indices/" + store.indexKey));
    }
    SECTION("all data") {
        fs::remove_all(store.root / "SC2Data/data");
        CHECK(store.verify() == ExitDamaged);
        CHECK(contains(store.out.str(), "result        damaged"));
    }
}

TEST_CASE("a folder without a store is not usable") {
    const TempFolder temp;
    std::ostringstream out;
    std::ostringstream err;
    CHECK(runVerify({temp.path.string()}, false, out, err) == ExitFolder);
    CHECK(contains(err.str(), "there is no SC2Data folder in it"));
    CHECK(runVerify({(temp.path / "absent").string()}, false, out, err) == ExitFolder);
    CHECK(out.str().empty());
}

#ifndef _WIN32
TEST_CASE("a folder that cannot be reached is not usable") {
    const std::string path(5000, 'a');
    std::ostringstream out;
    std::ostringstream err;
    CHECK(runVerify({path}, false, out, err) == ExitFolder);
    CHECK_FALSE(contains(err.str(), "there is no SC2Data"));
}
#endif

TEST_CASE("what cannot be read is not called damaged") {
    const auto unreadable = reportWith({{Kind::Unreadable, "SC2Data/data/data.000", "denied"}});
    CHECK(verdict(unreadable) == ExitNotChecked);
    CHECK(contains(printed(unreadable), "unreadable: SC2Data/data/data.000: denied\n"
                                        "result        could not be checked in full"));
    CHECK(printed(unreadable, true).starts_with("{\"result\":\"not-checked\","));

    const auto both = reportWith({{Kind::Unreadable, "a", "denied"}, {Kind::Journal, "b", "bad"}});
    CHECK(verdict(both) == ExitDamaged);
}

TEST_CASE("a long list of problems is cut, not the count") {
    std::vector<casc::StoreProblem> problems(1000, {Kind::Unreadable, "a", "denied"});
    problems.push_back({Kind::Journal, "b", "bad"});
    problems.push_back({Kind::Journal, "c", "bad"});
    const auto report = reportWith(std::move(problems));
    CHECK(verdict(report) == ExitDamaged);
    const std::string text = printed(report);
    CHECK(contains(text, "and 2 more problems\nresult        damaged, 1002 problems\n"));
    CHECK_FALSE(contains(text, "journal: b"));
    CHECK(contains(printed(report, true), "\"problem_count\":1002,"));
}

TEST_CASE("files held in part are mentioned") {
    casc::StoreVerifyReport report;
    CHECK_FALSE(contains(printed(report), "in part"));
    report.partialBlobs = 3;
    CHECK(contains(printed(report), "in part       3 files"));
}
