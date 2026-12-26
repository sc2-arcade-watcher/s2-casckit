// SPDX-License-Identifier: BSD-3-Clause
//
// `casckit overlay`: add files to the game data of an install, or replace some of them.
#pragma once

#include <expected>
#include <filesystem>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

#include "store_fill.h"

namespace casckit {

struct OverlayOptions {
    std::filesystem::path folder; ///< The install.
    std::filesystem::path files;  ///< A folder with the files, by their paths in the game.
    bool remove = false;
    bool dryRun = false;
    bool help = false;
};

/// Parse what follows `casckit overlay`. The error is a message for the user.
std::expected<OverlayOptions, std::string> parseOverlayArgs(
    const std::vector<std::string_view>& args);

/// The package that a new file belongs to: the path up to its last folder with a name such as
/// `x.sc2mod` or `base.sc2data`. Empty if there is none.
std::string packageOf(std::string_view path);

/// Run the command and return its exit code.
int runOverlay(const std::vector<std::string_view>& args, std::ostream& out, std::ostream& err,
               const InstallEnvironment& environment = {});

} // namespace casckit
