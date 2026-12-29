// SPDX-License-Identifier: BSD-3-Clause
//
// The program files of the client. They lie beside the store as plain files; the install manifest
// lists them.
#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include <whiteout/storages/casc/manifests.h>

#include "md5.h"

namespace casckit {

struct ClientFile {
    std::string path; ///< Below the install folder, with '/'.
    Key cKey{};
    std::uint32_t size = 0;
};

/// The Windows files below `Versions` and `Support64`, enough to start the 64-bit client, and below
/// `Support/BlizzardBrowser`, without which it cannot show the Battle.net login form. The error is a
/// message for the user, also when the manifest has no 64-bit client or a path that could lead out
/// of the install folder.
std::expected<std::vector<ClientFile>, std::string> selectClientFiles(
    const whiteout::storages::casc::InstallManifest& manifest);

/// Whether @p file is the program that starts the 64-bit client.
bool isClientProgram(const ClientFile& file);

/// Whether the game runs without @p file: the map editor, and the program that finds the build a map
/// or replay needs.
bool isOptionalProgram(const ClientFile& file);

/// Where @p file belongs below @p root.
std::filesystem::path clientFilePath(const std::filesystem::path& root, const ClientFile& file);

/// Whether @p file is below @p root with the right content.
bool hasClientFile(const std::filesystem::path& root, const ClientFile& file);

/// New files are written in two steps, so that all of them can be complete before one is replaced.
/// Write @p content beside where @p file belongs, under a name ending in `.part`.
/// @return An empty string, or a message for the user.
std::string stageClientFile(const std::filesystem::path& root, const ClientFile& file,
                            std::span<const std::uint8_t> content);

/// Whether stageClientFile() has written @p file with the right content.
bool hasStagedFile(const std::filesystem::path& root, const ClientFile& file);

/// Give a staged file its name, replacing what is there. @return As stageClientFile().
std::string placeClientFile(const std::filesystem::path& root, const ClientFile& file);

} // namespace casckit
