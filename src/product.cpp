// SPDX-License-Identifier: BSD-3-Clause
#include "product.h"

#include <algorithm>
#include <array>
#include <system_error>

namespace casckit {
namespace {

constexpr Game kStarCraft{"StarCraft II", "SC2Data", "SC2_x64.exe", "StarCraft II IPC Mem", true};
constexpr Game kHeroes{"Heroes of the Storm", "HeroesData", "HeroesOfTheStorm_x64.exe",
                       "Heroes of the Storm IPC Mem", false};

/// s2 and hero also have a row for cn, with an old build. s2c has no other row.
constexpr std::array<Product, 5> kProducts = {{
    {"s2", "global", "us", &kStarCraft},
    {"s2t", "public test", "us", &kStarCraft},
    {"s2c", "China", "cn", &kStarCraft},
    {"hero", "Heroes of the Storm", "us", &kHeroes},
    {"herot", "Heroes of the Storm, public test", "us", &kHeroes},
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

std::string dataFolderIn(const std::filesystem::path& folder) {
    std::error_code error;
    return std::string(std::filesystem::is_directory(folder / kHeroes.dataFolder, error)
                           ? kHeroes.dataFolder
                           : kStarCraft.dataFolder);
}

} // namespace casckit
