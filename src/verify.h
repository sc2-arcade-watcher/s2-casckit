// SPDX-License-Identifier: BSD-3-Clause
//
// `casckit verify`: check a store against the client's format rules, without changing it.
#pragma once

#include <expected>
#include <filesystem>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

#include <whiteout/storages/casc/store_verify.h>

#include "resolve.h"

namespace casckit {

struct VerifyOptions {
    std::filesystem::path folder;
    bool json = false;
    bool help = false;
};

/// Parse what follows `casckit verify`. The error is a message for the user.
std::expected<VerifyOptions, std::string> parseVerifyArgs(
    const std::vector<std::string_view>& args);

/// ExitOk, ExitDamaged, or ExitNotChecked if all that is known is that something was unreadable.
ExitCode verdict(const whiteout::storages::casc::StoreVerifyReport& report);

/// Print @p report, whose problems are all listed, with the result @p code.
void printReport(const whiteout::storages::casc::StoreVerifyReport& report, ExitCode code,
                 bool json, std::ostream& out);

/// Check the store in @p folder and print the report on @p out. @p progress shows the progress on
/// @p err.
ExitCode verifyFolder(const std::filesystem::path& folder, bool json, bool progress,
                      std::ostream& out, std::ostream& err);

/// Run the command and return its exit code. @p progress shows the progress on @p err.
int runVerify(const std::vector<std::string_view>& args, bool progress, std::ostream& out,
              std::ostream& err);

} // namespace casckit
