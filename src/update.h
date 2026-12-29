// SPDX-License-Identifier: BSD-3-Clause
//
// `casckit update`: bring an install that casckit made to another build, downloading only what it
// lacks.
#pragma once

#include <expected>
#include <filesystem>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

#include "http.h"
#include "pins.h"
#include "resolve.h"
#include "store_fill.h"

namespace casckit {

struct UpdateOptions {
    ResolveOptions build; ///< To which build, and from which servers.
    std::filesystem::path folder;
    std::vector<std::filesystem::path> mirrors;
    bool verify = true; ///< Check the whole store at the end.
    bool help = false;
};

/// Parse what follows `casckit update`. The error is a message for the user.
std::expected<UpdateOptions, std::string> parseUpdateArgs(
    const std::vector<std::string_view>& args);

/// Run the command and return its exit code.
int runUpdate(const std::vector<std::string_view>& args, HttpClient& http,
              const std::vector<PinList>& pins, std::ostream& out, std::ostream& err,
              const InstallEnvironment& environment = {});

} // namespace casckit
