// SPDX-License-Identifier: BSD-3-Clause
//
// Folders on this computer with copies of files from Blizzard's content servers.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "http.h"
#include "md5.h"

namespace casckit {

class Mirror {
public:
    /// List the files of @p folders. Each has the layout of the servers below a game's path, such
    /// as `tpr/sc2`: `data/ab/cd/<key>`, and the same with `config` and `patch`. One with only
    /// `data` files can leave that folder out. If several have a file, the first one's is used. The
    /// error is a message for the user.
    static std::expected<Mirror, std::string> open(
        const std::vector<std::filesystem::path>& folders);

    /// Whether there is a copy of the file that @p url names. Only its end counts, from the kind
    /// on.
    bool has(std::string_view url) const {
        return find(url).has_value();
    }

    /// The copy, or a part of it. Nothing says that it is good: check it like a download.
    std::optional<Body> read(std::string_view url, std::optional<ByteRange> range = {}) const;

    /// The keys of the archives that are there together with their index.
    std::vector<std::string> archives() const;

    /// Files below `data`.
    std::size_t fileCount() const {
        return files_.size() + indexes_.size();
    }

private:
    struct KeyHash {
        std::size_t operator()(const Key& key) const {
            std::size_t hash = 0; // A key is an MD5, so any part of it will do.
            std::memcpy(&hash, key.data(), sizeof(hash));
            return hash;
        }
    };
    /// Where each file is: a position in `roots_`.
    using Files = std::unordered_map<Key, std::uint32_t, KeyHash>;

    struct Root {
        std::filesystem::path folder;
        std::filesystem::path data;
    };

    std::optional<std::filesystem::path> find(std::string_view url) const;

    std::vector<Root> roots_;
    Files files_;
    Files indexes_; ///< The files that end in `.index`.
};

} // namespace casckit
