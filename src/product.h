// SPDX-License-Identifier: BSD-3-Clause
//
// The products of a game: the same game for different audiences, each with its
// own builds.
#pragma once

#include <span>
#include <string>
#include <string_view>

namespace casckit {

struct Product {
    std::string_view code; ///< As on the version server.
    std::string_view name;
    std::string_view versionRegion; ///< A row of `versions` that has the current build.
};

/// In the order of the help texts.
std::span<const Product> products();

/// The product with @p code, or null.
const Product* findProduct(std::string_view code);

/// The code, with the name if the product is known: `s2 (global)`.
std::string productText(std::string_view code);

} // namespace casckit
