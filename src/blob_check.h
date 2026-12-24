// SPDX-License-Identifier: BSD-3-Clause
//
// Checks a BLTE blob, the form in which the content network stores a file, without decoding it.
// Format notes: sc2-file-format-docs, blte.md.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "md5.h"

namespace casckit {

/// What is wrong with a downloaded blob, or an empty string if it is the one named @p eKey.
/// Every byte is covered: the EKey is the MD5 of the header, which holds the MD5 of each chunk. A
/// blob without a chunk table is hashed whole.
/// @param size The size the archive index gives, if known.
std::string blobDefect(const Key& eKey, std::span<const std::uint8_t> blob,
                       std::optional<std::uint64_t> size = std::nullopt);

} // namespace casckit
