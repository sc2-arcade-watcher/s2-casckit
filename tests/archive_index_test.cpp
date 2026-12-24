// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include <vector>

#include "archive_index.h"
#include "fixtures.h"

using casckit::ArchivedBlob;
using casckit::ArchiveRange;
using casckit::IndexEntry;
using casckit::Key;
using casckit::mergeRanges;
using casckit::parseIndex;

/// Entries with keys in ascending order.
static std::vector<IndexEntry> manyEntries(std::uint32_t count) {
    std::vector<IndexEntry> entries;
    for (std::uint32_t i = 0; i < count; ++i) {
        Key key = keyNumber(1);
        key[1] = static_cast<std::uint8_t>(i >> 8);
        key[2] = static_cast<std::uint8_t>(i);
        entries.push_back({key, 10 + i, 0x01000000 + i});
    }
    return entries;
}

TEST_CASE("parseIndex reads archive indexes") {
    // A 4 KiB block holds 170 entries: part of a block, exactly one, and more than two.
    for (const std::uint32_t count : {1u, 170u, 400u}) {
        const auto entries = manyEntries(count);
        const IndexFile file = makeIndex(entries);
        const auto parsed = parseIndex(file.name, file.bytes);
        INFO("entries " << count);
        REQUIRE(parsed);
        REQUIRE(parsed->size() == count);
        for (std::size_t i = 0; i < count; ++i) {
            CHECK((*parsed)[i].eKey == entries[i].eKey);
            CHECK((*parsed)[i].size == entries[i].size);
            CHECK((*parsed)[i].offset == entries[i].offset);
        }
    }
}

TEST_CASE("parseIndex reads file indexes, which have no offsets") {
    const IndexFile file = makeIndex({{keyNumber(7), 1234, 0}}, 0);
    const auto parsed = parseIndex(file.name, file.bytes);
    REQUIRE(parsed);
    REQUIRE(parsed->size() == 1);
    CHECK(parsed->front().size == 1234);
    CHECK(parsed->front().offset == 0);
}

TEST_CASE("parseIndex reads an empty index") {
    const IndexFile file = makeIndex({});
    const auto parsed = parseIndex(file.name, file.bytes);
    REQUIRE(parsed);
    CHECK(parsed->empty());
}

TEST_CASE("parseIndex notices a change of any byte") {
    const IndexFile file = makeIndex({{keyNumber(1), 5, 6}, {keyNumber(2), 7, 8}});
    int accepted = 0;
    for (std::size_t i = 0; i < file.bytes.size(); ++i) {
        Bytes changed = file.bytes;
        changed[i] ^= 1;
        accepted += parseIndex(file.name, changed).has_value();
    }
    CHECK(accepted == 0);
}

TEST_CASE("parseIndex refuses what it cannot read") {
    CHECK_FALSE(parseIndex(casckit::md5({}), {}));
    const IndexFile file = makeIndex({{keyNumber(1), 5, 6}});
    CHECK_FALSE(parseIndex(file.name, std::span(file.bytes).last(28 + 1)));

    // The footer matches the name in these.
    const IndexFile group = makeIndex({{keyNumber(1), 5, 6}}, 5);
    CHECK(parseIndex(group.name, group.bytes).error().ends_with("unknown layout"));
    for (const std::int64_t count : {0, 2, 1'000'000}) {
        const IndexFile wrong = makeIndex({{keyNumber(1), 5, 6}}, 4, count);
        CHECK(parseIndex(wrong.name, wrong.bytes).error().ends_with("wrong entry count"));
    }
}

TEST_CASE("locate prefers the first archive, then other archives, then loose files") {
    const std::vector<std::vector<IndexEntry>> archives = {
        {{keyNumber(1), 10, 100}, {keyNumber(9), 10, 200}},
        {{keyNumber(1), 11, 300}, {keyNumber(2), 12, 400}},
    };
    const std::vector<IndexEntry> looseFiles = {{keyNumber(2), 13, 0}, {keyNumber(3), 14, 0}};
    const auto located =
        casckit::locate({keyNumber(4), keyNumber(3), keyNumber(2), keyNumber(1), keyNumber(1)},
                        archives, looseFiles);
    REQUIRE(located.archived.size() == 2);
    CHECK(located.archived[0].archive == 0);
    CHECK(located.archived[0].entry.offset == 100);
    CHECK(located.archived[1].archive == 1);
    CHECK(located.archived[1].entry.eKey == keyNumber(2));
    REQUIRE(located.loose.size() == 1);
    CHECK(located.loose[0].size == 14);
    CHECK(located.unlisted == std::vector{keyNumber(4)});
}

static ArchivedBlob blobAt(std::size_t archive, std::uint32_t offset, std::uint32_t size) {
    return {archive, {keyNumber(static_cast<std::uint8_t>(offset)), size, offset}};
}

TEST_CASE("mergeRanges joins blobs up to the gap limit") {
    const auto ranges = mergeRanges({blobAt(0, 50, 10), blobAt(0, 0, 10), blobAt(0, 15, 10)},
                                    {.gap = 5, .size = 99});
    REQUIRE(ranges.size() == 2);
    CHECK(ranges[0].start == 0);
    CHECK(ranges[0].end == 25);
    REQUIRE(ranges[0].blobs.size() == 2);
    CHECK(ranges[0].blobs[0].offset == 0);
    CHECK(ranges[0].blobs[1].offset == 15);
    CHECK(ranges[1].start == 50);
    CHECK(ranges[1].end == 60);
}

TEST_CASE("mergeRanges keeps to the size limit, except for a blob that is larger") {
    const auto ranges = mergeRanges({blobAt(0, 0, 10), blobAt(0, 10, 10), blobAt(0, 20, 10),
                                     blobAt(0, 30, 50), blobAt(0, 80, 5)},
                                    {.gap = 5, .size = 20});
    REQUIRE(ranges.size() == 4);
    CHECK(ranges[0].end == 20);
    CHECK(ranges[1].end == 30);
    CHECK(ranges[2].start == 30);
    CHECK(ranges[2].end == 80);
    CHECK(ranges[3].end == 85);
}

TEST_CASE("mergeRanges does not join archives") {
    CHECK(mergeRanges({blobAt(1, 10, 10), blobAt(0, 0, 10)}).size() == 2);
    CHECK(mergeRanges({}).empty());
}

TEST_CASE("mergeRanges handles the end of a 4 GiB archive") {
    const auto ranges = mergeRanges({{0, {keyNumber(1), 0xf0, 0xffffff00}}});
    REQUIRE(ranges.size() == 1);
    CHECK(ranges[0].end == 0xfffffff0u);
}
