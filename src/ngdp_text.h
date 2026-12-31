// SPDX-License-Identifier: BSD-3-Clause
//
// The two text formats of Blizzard's content delivery network: the version server's tables and
// the `key = value` configs. Format notes: sc2-file-format-docs, ngdp-casc.md.
#pragma once

#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace casckit {

/// 32 lower-case hex digits. Keys end up in URLs and file names, so nothing else is accepted.
bool isHexKey(std::string_view text);

/// Split on spaces, dropping empty parts.
std::vector<std::string_view> splitWords(std::string_view text);

/// A version-server answer: `Name!TYPE:size|...` header, `## ` comments, `|`-separated rows.
class VersionTable {
public:
    /// Fails without a header, or when a row does not have one cell per column.
    static std::expected<VersionTable, std::string> parse(std::string_view text);

    std::size_t rowCount() const {
        return rows_.size();
    }

    /// The cell of @p column (its name without the type), or nullopt if there is no such column.
    std::optional<std::string_view> cell(std::size_t row, std::string_view column) const;

    /// The first row whose @p column equals @p value.
    std::optional<std::size_t> findRow(std::string_view column, std::string_view value) const;

private:
    std::vector<std::string> columns_;
    std::vector<std::vector<std::string>> rows_;
};

/// A build or CDN config. Every line is kept, known or not, so text() returns the input unchanged.
class ConfigText {
public:
    static ConfigText parse(std::string_view text);

    /// The value of the first `key = value` line with this key.
    std::optional<std::string_view> value(std::string_view key) const;

    /// The value split on spaces; empty if the key is missing.
    std::vector<std::string_view> words(std::string_view key) const;

    /// Give @p key another value. Fails, and changes nothing, unless exactly one line has it.
    bool set(std::string_view key, std::string_view value);

    /// A copy without the lines of @p fields and of their sizes, such as `size` and `size-size`.
    ConfigText without(const std::vector<std::string>& fields) const;

    std::string text() const;

private:
    std::vector<std::string> lines_; ///< Without their '\n'.
};

} // namespace casckit
