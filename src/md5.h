// SPDX-License-Identifier: BSD-3-Clause
//
// MD5 (RFC 1321). The content network names files by their MD5, so this checks downloads against
// their names; it is not used for security. WhiteoutLib has one too, but not in its public headers.
#pragma once

#include <cstdint>
#include <span>
#include <string>

namespace casckit {

/// The MD5 of @p data as 32 lower-case hex digits.
std::string md5Hex(std::span<const std::uint8_t> data);

} // namespace casckit
