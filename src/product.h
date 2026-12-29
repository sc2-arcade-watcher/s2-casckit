// SPDX-License-Identifier: BSD-3-Clause
//
// The games that casckit installs, and their products: the same game for different audiences, each
// with its own builds.
#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace casckit {

/// What differs between the two games. They share the engine and all formats.
struct Game {
    std::string_view name;
    std::string_view dataFolder;     ///< Holds the store, below the install folder.
    std::string_view program;        ///< In a folder below `Versions`.
    std::string_view launcherMemory; ///< The name of the memory for the launcher's handshake.
    bool hasGameApi;                 ///< Whether the client loads maps for other programs.
};

struct Product {
    std::string_view code; ///< As on the version server.
    std::string_view name;
    std::string_view versionRegion; ///< A row of `versions` that has the current build.
    const Game* game;
};

/// In the order of the help texts.
std::span<const Product> products();

/// The product with @p code, or null.
const Product* findProduct(std::string_view code);

/// The code, with the name if the product is known: `s2 (global)`.
std::string productText(std::string_view code);

/// The data folder that @p folder has, or that of StarCraft II if it has none.
std::string dataFolderIn(const std::filesystem::path& folder);

} // namespace casckit
