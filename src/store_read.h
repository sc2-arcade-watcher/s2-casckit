// SPDX-License-Identifier: BSD-3-Clause
//
// Reads single blobs of a finished local store by their EKeys, whichever build they belong to.
// Format: https://github.com/sc2-arcade-watcher/sc2-file-format-docs (casc-local-store.md).
#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "md5.h"

namespace casckit {

class StoreReader {
public:
    /// Read the store's index: the newest .idx file of each of the 16 buckets. What a client has
    /// only put into the journal behind it is not seen. @p folder is the install folder.
    static std::expected<StoreReader, std::string> open(const std::filesystem::path& folder);

    /// Whether the index lists the blob. It has only the first nine bytes of each key.
    bool has(const Key& eKey) const {
        return find(eKey).has_value();
    }

    /// Read a blob and check it against its key. The error is a message for the user.
    std::expected<std::vector<std::uint8_t>, std::string> read(const Key& eKey) const;

private:
    struct Place {
        std::uint32_t segment = 0;
        std::uint32_t offset = 0;
        std::uint32_t size = 0; ///< With the header in front of the blob.
    };

    std::optional<Place> find(const Key& eKey) const;

    std::filesystem::path data_;
    std::array<std::vector<std::uint8_t>, 16> buckets_; ///< Sorted records.
};

} // namespace casckit
