// SPDX-License-Identifier: BSD-3-Clause
#include "ngdp_text.h"

#include <algorithm>

namespace casckit {
namespace {

/// Unlike splitWords(), keeps empty parts.
std::vector<std::string_view> split(std::string_view text, char separator) {
    std::vector<std::string_view> parts;
    while (true) {
        const std::size_t at = text.find(separator);
        parts.push_back(text.substr(0, at));
        if (at == std::string_view::npos)
            return parts;
        text.remove_prefix(at + 1);
    }
}

std::string_view trim(std::string_view text) {
    const std::size_t first = text.find_first_not_of(" \t\r");
    if (first == std::string_view::npos)
        return {};
    return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}

/// The key of a `key = value` line, or an empty text.
std::string_view keyOf(std::string_view line) {
    const std::size_t equals = line.find('=');
    if (line.starts_with('#') || equals == std::string_view::npos)
        return {};
    return trim(line.substr(0, equals));
}

} // namespace

bool isHexKey(std::string_view text) {
    return text.size() == 32 &&
           text.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

std::vector<std::string_view> splitWords(std::string_view text) {
    std::vector<std::string_view> words = split(text, ' ');
    std::erase(words, std::string_view{});
    return words;
}

std::expected<VersionTable, std::string> VersionTable::parse(std::string_view text) {
    VersionTable table;
    for (std::string_view line : split(text, '\n')) {
        if (line.ends_with('\r'))
            line.remove_suffix(1);
        if (line.empty() || line.starts_with('#'))
            continue;
        const auto cells = split(line, '|');
        if (table.columns_.empty()) {
            for (const std::string_view cell : cells) {
                const std::size_t type = cell.find('!');
                if (type == std::string_view::npos)
                    return std::unexpected("not a version-server table");
                table.columns_.emplace_back(cell.substr(0, type));
            }
            continue;
        }
        if (cells.size() != table.columns_.size())
            return std::unexpected("table row " + std::to_string(table.rows_.size() + 1) + " has " +
                                   std::to_string(cells.size()) + " cells instead of " +
                                   std::to_string(table.columns_.size()));
        table.rows_.emplace_back(cells.begin(), cells.end());
    }
    if (table.columns_.empty())
        return std::unexpected("empty version-server table");
    return table;
}

std::optional<std::string_view> VersionTable::cell(std::size_t row, std::string_view column) const {
    const auto it = std::ranges::find(columns_, column);
    if (it == columns_.end() || row >= rows_.size())
        return std::nullopt;
    return rows_[row][static_cast<std::size_t>(it - columns_.begin())];
}

std::optional<std::size_t> VersionTable::findRow(std::string_view column,
                                                 std::string_view value) const {
    for (std::size_t row = 0; row < rows_.size(); ++row)
        if (cell(row, column) == value)
            return row;
    return std::nullopt;
}

ConfigText ConfigText::parse(std::string_view text) {
    ConfigText config;
    for (const std::string_view line : split(text, '\n'))
        config.lines_.emplace_back(line);
    return config;
}

std::optional<std::string_view> ConfigText::value(std::string_view key) const {
    for (const std::string_view line : lines_)
        if (keyOf(line) == key)
            return trim(line.substr(line.find('=') + 1));
    return std::nullopt;
}

bool ConfigText::set(std::string_view key, std::string_view value) {
    if (std::ranges::count(lines_, key, keyOf) != 1)
        return false;
    *std::ranges::find(lines_, key, keyOf) = std::string(key) + " = " + std::string(value);
    return true;
}

std::vector<std::string_view> ConfigText::words(std::string_view key) const {
    return splitWords(value(key).value_or(""));
}

ConfigText ConfigText::without(const std::vector<std::string>& fields) const {
    ConfigText result = *this;
    std::erase_if(result.lines_, [&](const std::string& line) {
        const std::string_view key = keyOf(line);
        return std::ranges::any_of(fields, [&](const std::string& field) {
            return key == field || key == field + "-size";
        });
    });
    return result;
}

std::string ConfigText::text() const {
    std::string text;
    for (std::size_t i = 0; i < lines_.size(); ++i) {
        if (i > 0)
            text += '\n';
        text += lines_[i];
    }
    return text;
}

} // namespace casckit
