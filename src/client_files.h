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

/// The Windows files below `Versions` and `Support64`: enough to start the 64-bit client. The error
/// is a message for the user, also when the manifest has no 64-bit client or a path that could lead
/// out of the install folder.
std::expected<std::vector<ClientFile>, std::string> selectClientFiles(
    const whiteout::storages::casc::InstallManifest& manifest);

/// Whether @p file is below @p root with the right content.
bool hasClientFile(const std::filesystem::path& root, const ClientFile& file);

/// Write @p content as @p file below @p root, replacing what is there. The file gets its name only
/// once it is complete. @return An empty string, or a message for the user.
std::string writeClientFile(const std::filesystem::path& root, const ClientFile& file,
                            std::span<const std::uint8_t> content);

} // namespace casckit
