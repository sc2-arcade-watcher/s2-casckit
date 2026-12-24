// SPDX-License-Identifier: BSD-3-Clause
#include "archive_index.h"

#include <algorithm>
#include <tuple>

#include "bytes.h"

namespace casckit {

std::expected<std::vector<IndexEntry>, std::string> parseIndex(
    const Key& name, std::span<const std::uint8_t> bytes) {
    // Blocks of entries, the last key of each block, the hash of each block, then the footer: hash
    // of the last keys and block hashes (8), version (1), zeros (2), block size in KiB (1), widths
    // of offset, size, key and hash (1 each), entry count (4, little-endian), footer hash (8).
    // Hashes are the first bytes of an MD5.
    constexpr std::size_t kFooter = 28;
    constexpr std::size_t kHash = 8;
    constexpr std::size_t kKey = 16;
    constexpr std::size_t kSize = 4;

    const auto bad = [&name](const char* why) {
        return std::unexpected("index " + toHex(name) + ": " + why);
    };
    const auto matches = [](std::span<const std::uint8_t> data,
                            std::span<const std::uint8_t> hash) {
        const Key actual = md5(data);
        return std::ranges::equal(std::span(actual).first(kHash), hash);
    };

    if (bytes.size() < kFooter)
        return bad("too short");
    const auto footer = bytes.last(kFooter);
    if (md5(footer) != name)
        return bad("does not match its key");
    const std::size_t blockSize = std::size_t{footer[11]} << 10;
    const std::size_t offsetWidth = footer[12];
    // An index of an archive group has five-byte offsets that start with an archive number.
    if (footer[8] != 1 || blockSize == 0 || (offsetWidth != 0 && offsetWidth != 4) ||
        footer[13] != kSize || footer[14] != kKey || footer[15] != kHash)
        return bad("unknown layout");

    const auto body = bytes.first(bytes.size() - kFooter);
    const std::size_t perBlock = blockSize + kKey + kHash;
    const std::size_t blocks = body.size() / perBlock;
    if (blocks * perBlock != body.size())
        return bad("wrong size");
    const auto table = body.subspan(blocks * blockSize);
    if (!matches(table, footer.first(kHash)))
        return bad("the block table does not match its hash");

    const std::size_t entrySize = kKey + kSize + offsetWidth;
    const std::uint64_t count = readLE(footer.subspan(16, 4));
    if (count > blocks * (blockSize / entrySize))
        return bad("wrong entry count");
    std::vector<IndexEntry> entries;
    entries.reserve(static_cast<std::size_t>(count));
    for (std::size_t b = 0; b < blocks; ++b) {
        const auto block = body.subspan(b * blockSize, blockSize);
        if (!matches(block, table.subspan(blocks * kKey + b * kHash, kHash)))
            return bad("a block does not match its hash");
        for (std::size_t at = 0; at + entrySize <= blockSize; at += entrySize) {
            const auto raw = block.subspan(at, entrySize);
            IndexEntry entry;
            std::ranges::copy(raw.first(kKey), entry.eKey.begin());
            if (entry.eKey == Key{}) // Padding up to the end of the block.
                break;
            entry.size = static_cast<std::uint32_t>(readBE(raw.subspan(kKey, kSize)));
            entry.offset = static_cast<std::uint32_t>(readBE(raw.subspan(kKey + kSize)));
            entries.push_back(entry);
        }
    }
    if (entries.size() != count)
        return bad("wrong entry count");
    return entries;
}

Located locate(std::vector<Key> wanted, std::span<const std::vector<IndexEntry>> archives,
               std::span<const IndexEntry> looseFiles) {
    std::ranges::sort(wanted);
    const auto repeated = std::ranges::unique(wanted);
    wanted.erase(repeated.begin(), repeated.end());

    Located result;
    std::vector<bool> found(wanted.size());
    // True the first time a wanted key is seen.
    const auto take = [&](const Key& key) {
        const auto it = std::ranges::lower_bound(wanted, key);
        if (it == wanted.end() || *it != key)
            return false;
        const auto at = static_cast<std::size_t>(it - wanted.begin());
        const bool first = !found[at];
        found[at] = true;
        return first;
    };
    for (std::size_t a = 0; a < archives.size(); ++a)
        for (const IndexEntry& entry : archives[a])
            if (take(entry.eKey))
                result.archived.push_back({a, entry});
    for (const IndexEntry& entry : looseFiles)
        if (take(entry.eKey))
            result.loose.push_back(entry);
    for (std::size_t i = 0; i < wanted.size(); ++i)
        if (!found[i])
            result.unlisted.push_back(wanted[i]);
    return result;
}

std::vector<ArchiveRange> mergeRanges(std::vector<ArchivedBlob> blobs, const MergeLimits& limits) {
    std::ranges::sort(blobs, {}, [](const ArchivedBlob& blob) {
        return std::tuple(blob.archive, blob.entry.offset);
    });
    std::vector<ArchiveRange> ranges;
    for (const auto& [archive, entry] : blobs) {
        const std::uint64_t start = entry.offset;
        const std::uint64_t end = start + entry.size;
        if (!ranges.empty()) {
            ArchiveRange& last = ranges.back();
            const std::uint64_t mergedEnd = std::max(last.end, end);
            if (last.archive == archive && start <= last.end + limits.gap &&
                mergedEnd - last.start <= limits.size) {
                last.end = mergedEnd;
                last.blobs.push_back(entry);
                continue;
            }
        }
        ranges.push_back({archive, start, end, {entry}});
    }
    return ranges;
}

} // namespace casckit
