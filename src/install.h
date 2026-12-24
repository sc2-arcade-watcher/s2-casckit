// SPDX-License-Identifier: BSD-3-Clause
//
// `casckit install`: the files an install needs. So far it can show them and download the program
// files; the game data is not written yet.
#pragma once

#include <expected>
#include <filesystem>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

#include "http.h"
#include "pins.h"
#include "required_set.h"
#include "resolve.h"

namespace casckit {

struct InstallOptions {
    ResolveOptions build; ///< Which build, and from which servers.
    Locales locales;
    std::filesystem::path folder; ///< Empty only for a dry run.
    bool dryRun = false;
    bool clientFilesOnly = false;
    bool help = false;
};

/// Parse what follows `casckit install`. The error is a message for the user.
std::expected<InstallOptions, std::string> parseInstallArgs(
    const std::vector<std::string_view>& args);

/// Run the command and return its exit code.
int runInstall(const std::vector<std::string_view>& args, HttpClient& http,
               const std::vector<PinList>& pins, std::ostream& out, std::ostream& err);

} // namespace casckit
