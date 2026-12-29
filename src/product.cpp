// SPDX-License-Identifier: BSD-3-Clause
#include "product.h"

#include <algorithm>
#include <array>

namespace casckit {
namespace {

/// s2 also has a row for cn, with an old build. s2c has no other row.
constexpr std::array<Product, 3> kProducts = {{
    {"s2", "global", "us"},
    {"s2t", "public test", "us"},
    {"s2c", "China", "cn"},
}};

} // namespace

std::span<const Product> products() {
    return kProducts;
}

const Product* findProduct(std::string_view code) {
    const auto it = std::ranges::find(kProducts, code, &Product::code);
    return it == kProducts.end() ? nullptr : &*it;
}

std::string productText(std::string_view code) {
    std::string text(code);
    if (const Product* const product = findProduct(code))
        text.append(" (").append(product->name).append(")");
    return text;
}

} // namespace casckit
