// SPDX-License-Identifier: BSD-3-Clause
#include "blob_check.h"

#include <algorithm>
#include <cstddef>
#include <string_view>

#include "bytes.h"

namespace casckit {

std::string blobDefect(const Key& eKey, std::span<const std::uint8_t> blob,
                       std::optional<std::uint64_t> size) {
    // Magic (4), header size (4); then, unless that is 0: flags (1), chunk count (3), and for each
    // chunk its encoded size (4), decoded size (4) and MD5 (16). Numbers are big-endian.
    constexpr std::size_t kPrefix = 8;
    constexpr std::size_t kTableStart = 12;
    constexpr std::size_t kTableEntry = 24;
    constexpr std::string_view kMagic = "BLTE";

    if (size && blob.size() != *size)
        return "it has " + std::to_string(blob.size()) + " bytes, not " + std::to_string(*size);
    if (blob.size() < kPrefix || !std::ranges::equal(blob.first(kMagic.size()), kMagic))
        return "it is not a BLTE blob";

    const std::uint64_t headerSize = readBE(blob.subspan(4, 4));
    if (headerSize == 0)
        return md5(blob) == eKey ? "" : "it does not match its key";
    if (headerSize < kTableStart || headerSize > blob.size())
        return "its header is damaged";
    const auto header = blob.first(static_cast<std::size_t>(headerSize));
    if (md5(header) != eKey)
        return "its header does not match its key";

    const std::uint64_t chunks = readBE(header.subspan(9, 3));
    if (chunks == 0 || headerSize != kTableStart + chunks * kTableEntry)
        return "its header is damaged";
    auto rest = blob.subspan(header.size());
    for (std::size_t i = 0; i < chunks; ++i) {
        const auto entry = header.subspan(kTableStart + i * kTableEntry, kTableEntry);
        const std::uint64_t chunkSize = readBE(entry.first(4));
        if (chunkSize > rest.size())
            return "it ends inside chunk " + std::to_string(i);
        const auto chunk = rest.first(static_cast<std::size_t>(chunkSize));
        if (!std::ranges::equal(md5(chunk), entry.subspan(8, 16)))
            return "chunk " + std::to_string(i) + " does not match its MD5";
        rest = rest.subspan(chunk.size());
    }
    return rest.empty() ? "" : "it has bytes after its last chunk";
}

} // namespace casckit
