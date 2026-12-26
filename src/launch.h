// SPDX-License-Identifier: BSD-3-Clause
//
// `casckit launch`: start an installed client the way the Battle.net app does.
#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <iosfwd>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "launcher_ipc.h"

namespace casckit {

struct LaunchOptions {
    std::filesystem::path folder;
    bool help = false;
};

/// Parse what follows `casckit launch`. The error is a message for the user.
std::expected<LaunchOptions, std::string> parseLaunchArgs(
    const std::vector<std::string_view>& args);

/// A program to start.
struct ClientProgram {
    std::filesystem::path program;       ///< Absolute.
    std::filesystem::path workingFolder; ///< Absolute.
    std::string arguments;               ///< ASCII, without the program.
    std::uint32_t build = 0;             ///< From the name of its folder.
};

/// The program of the install in @p folder. Its folder is named after a build, which can be older
/// than the installed one, @p version. The error is a message for the user.
std::expected<ClientProgram, std::string> findClient(const std::filesystem::path& folder,
                                                     const std::string& version);

/// What launching needs from Windows. One object starts one client.
class ClientSystem {
public:
    virtual ~ClientSystem() = default;

    virtual std::uint32_t ownProcessId() = 0;
    /// The memory that the client looks for, filled with zeros. It is freed with this object.
    virtual std::expected<LauncherMemory, std::string> createMemory() = 0;
    /// @return An empty string, or why the program did not start.
    virtual std::string start(const ClientProgram& client) = 0;
    /// The exit code of the started program, if it has ended.
    virtual std::optional<std::uint32_t> exitCode() = 0;
    virtual void wait(std::chrono::milliseconds time) = 0;
};

/// The real one, or null if this is not a Windows program.
std::unique_ptr<ClientSystem> windowsClientSystem();

/// Run the command and return its exit code. @p system can be null.
int runLaunch(const std::vector<std::string_view>& args, ClientSystem* system, std::ostream& out,
              std::ostream& err);

} // namespace casckit
