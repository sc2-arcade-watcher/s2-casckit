// SPDX-License-Identifier: BSD-3-Clause
//
// Which game files the client needs on the disk to start offline.
#pragma once

#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <whiteout/storages/casc/types.h>

#include "md5.h"

namespace casckit {

/// The client's two language settings, such as `enUS`. Each adds its own files.
struct Locales {
    std::string text = "enUS";
    std::string assets = "enUS";
};

/// Whether the client's offline check covers @p package, a package path of the root manifest. It
/// does for packages below `mods` and `campaigns` that are a mod or a campaign themselves, or whose
/// name starts with `base` or `teen` or is one of the two locales.
bool isRequiredPackage(std::string_view package, const Locales& locales);

struct RequiredFile {
    Key cKey{};
    Key eKey{};
    std::string path = {}; ///< In the root manifest. Only set in RequiredSet::unchecked.
};

struct RequiredSet {
    std::vector<RequiredFile> files; ///< One for each content, sorted by CKey.
    std::size_t packages = 0;        ///< Required packages, with files or not.
    std::size_t records = 0;         ///< Required paths. Several can have the same content.
    /// Files below the `versions` and `shaders` folders of required packages. The client does not
    /// check them, but reads them when it starts. One for each content that is not in `files`,
    /// sorted by CKey.
    std::vector<RequiredFile> unchecked;
};

/// Select the files of all required packages. Those in their `versions` and `shaders` folders,
/// which the client does not check, go to `unchecked` and are not counted in `records`.
///
/// If there is a `Battle.net/Battle.net.mpq`, as in 3.0.5.39117, it and the `team` packages are
/// required too: that client reached its login screen with both and not without them. Which of the
/// two it needs is not known. Later builds do not have the first and start without the second.
/// @param packages MndxCatalog::packages().
/// @param records  MndxCatalog::records() of a catalog opened with its encoding table.
/// @return The files, or a message for the user if one is not in the encoding table.
std::expected<RequiredSet, std::string> selectRequired(
    const std::vector<std::string>& packages,
    std::span<const whiteout::storages::casc::MndxRecord> records, const Locales& locales);

} // namespace casckit
