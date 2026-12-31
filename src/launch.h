// SPDX-License-Identifier: BSD-3-Clause
//
// `casckit launch`: start an installed client the way the Battle.net app does, or into a map.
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

#include "game_api.h"
#include "install_folder.h"
#include "launcher_ipc.h"

namespace casckit {

struct LaunchOptions {
    std::filesystem::path folder;
    std::filesystem::path map; ///< Empty for a start up to the login screen.
    Match match;               ///< Its map is not set here.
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
};

/// The program of the build that @p folder has, never one that is left from another build. The error
/// is a message for the user.
std::expected<ClientProgram, std::string> findClient(const std::filesystem::path& folder,
                                                     const InstalledBuild& installed);

/// What the client shows.
struct ClientWindow {
    enum class Kind {
        None,
        Message, ///< Nothing but a message box.
        Game,
    };
    Kind kind = Kind::None;
    std::string message; ///< The text of the message box, UTF-8.
};

/// What launching needs from Windows. One object starts one client.
class ClientSystem {
public:
    virtual ~ClientSystem() = default;

    virtual std::uint32_t ownProcessId() = 0;
    /// The memory that the client looks for, filled with zeros. It is freed with this object.
    /// @p name is Game::launcherMemory.
    virtual std::expected<LauncherMemory, std::string> createMemory(const std::string& name) = 0;
    /// @return An empty string, or why the program did not start.
    virtual std::string start(const ClientProgram& client) = 0;
    /// The exit code of the started program, if it has ended.
    virtual std::optional<std::uint32_t> exitCode() = 0;
    virtual void wait(std::chrono::milliseconds time) = 0;
    virtual ClientWindow window() = 0;

    // The client's interface for programs, which it offers if it is started with -listen.

    /// A port of 127.0.0.1 that nothing uses.
    virtual std::expected<std::uint16_t, std::string> freePort() = 0;
    /// Try once to connect to the client. @return Whether it listens on @p port.
    virtual bool connect(std::uint16_t port) = 0;
    /// Send a request and wait for its answer. The error is why there is none.
    virtual std::expected<std::string, std::string> ask(const std::string& request) = 0;
    virtual void disconnect() = 0;
};

/// The real one, or null if this is not a Windows program.
std::unique_ptr<ClientSystem> windowsClientSystem();

/// Run the command and return its exit code. @p system can be null.
int runLaunch(const std::vector<std::string_view>& args, ClientSystem* system, std::ostream& out,
              std::ostream& err);

} // namespace casckit
