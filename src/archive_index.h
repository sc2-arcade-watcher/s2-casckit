// SPDX-License-Identifier: BSD-3-Clause
//
// Finds blobs on the content network. Most are packed into archives, each with an index of what it
// holds; the others are loose files, listed in the CDN config's `file-index`.
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include "md5.h"

namespace casckit {

struct IndexEntry {
    Key eKey{};
    std::uint32_t size = 0;
    std::uint32_t offset = 0; ///< In the archive; 0 in a file index.
};

/// Read an archive index or a file index. Every byte is checked against @p name, the index's key in
/// the CDN config. The error is a message for the user.
std::expected<std::vector<IndexEntry>, std::string> parseIndex(const Key& name,
                                                               std::span<const std::uint8_t> bytes);

struct ArchivedBlob {
    std::size_t archive = 0; ///< Position in the CDN config's `archives`.
    IndexEntry entry;
};

struct Located {
    std::vector<ArchivedBlob> archived;
    std::vector<IndexEntry> loose;
    std::vector<Key> unlisted; ///< In no index.
};

/// Find every key of @p wanted; repeated keys count once. An archive is preferred to a loose file,
/// and an earlier archive to a later one.
Located locate(std::vector<Key> wanted, std::span<const std::vector<IndexEntry>> archives,
               std::span<const IndexEntry> looseFiles);

/// One download: the bytes [start, end) of an archive and the blobs in them, in archive order.
struct ArchiveRange {
    std::size_t archive = 0;
    std::uint64_t start = 0;
    std::uint64_t end = 0;
    std::vector<IndexEntry> blobs;
};

struct MergeLimits {
    /// Bytes between two blobs that are downloaded for nothing to save a request.
    std::uint64_t gap = 256 << 10;
    /// Largest merged range; see HttpOptions::pieceSize. A larger blob gets a range of its own.
    std::uint64_t size = 8 << 20;
};

/// Group blobs that lie close together, so that they take one request.
std::vector<ArchiveRange> mergeRanges(std::vector<ArchivedBlob> blobs,
                                      const MergeLimits& limits = {});

} // namespace casckit
