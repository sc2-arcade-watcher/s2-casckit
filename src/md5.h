// SPDX-License-Identifier: BSD-3-Clause
//
// MD5 (RFC 1321). The content network names files by their MD5, so this checks downloads against
// their names; it is not used for security. WhiteoutLib has one too, but not in its public headers.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace casckit {

/// A content key (CKey) or encoding key (EKey): 16 bytes, an MD5.
using Key = std::array<std::uint8_t, 16>;

/// 32 lower-case hex digits.
std::string toHex(const Key& key);

/// Reads what toHex() writes, and nothing else.
std::optional<Key> keyFromHex(std::string_view hex);

Key md5(std::span<const std::uint8_t> data);

/// The MD5 of @p data as 32 lower-case hex digits.
std::string md5Hex(std::span<const std::uint8_t> data);

} // namespace casckit
