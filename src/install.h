// SPDX-License-Identifier: BSD-3-Clause
//
// `casckit install`: download the client into a new folder, or go on with an install that did not
// finish.
#pragma once

#include <expected>
#include <filesystem>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

#include "http.h"
#include "install_folder.h"
#include "pins.h"
#include "required_set.h"
#include "resolve.h"

namespace casckit {

struct InstallOptions {
    ResolveOptions build; ///< Which build, and from which servers.
    Locales locales;
    bool textLocaleGiven = false; ///< Otherwise it is the default, or that of the unfinished install.
    bool assetLocaleGiven = false;
    std::filesystem::path folder; ///< Empty only for a dry run.
    bool dryRun = false;
    bool clientFilesOnly = false;
    bool verify = true; ///< Check the whole store at the end.
    bool blizzardServers = false; ///< Let the client download by itself.
    bool help = false;
};

/// Parse what follows `casckit install`. The error is a message for the user.
std::expected<InstallOptions, std::string> parseInstallArgs(
    const std::vector<std::string_view>& args);

/// What the command takes from the computer it runs on.
struct InstallEnvironment {
    bool progress = false; ///< Show the progress on the error output.
    FreeSpace space = freeSpace;
};

/// Run the command and return its exit code.
int runInstall(const std::vector<std::string_view>& args, HttpClient& http,
               const std::vector<PinList>& pins, std::ostream& out, std::ostream& err,
               const InstallEnvironment& environment = {});

} // namespace casckit
