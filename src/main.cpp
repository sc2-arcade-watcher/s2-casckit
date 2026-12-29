// SPDX-License-Identifier: BSD-3-Clause
#include <algorithm>
#include <cstdio>
#include <iostream>
#include <string_view>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <io.h>
#else
#include <unistd.h>
#endif
#ifdef CASCKIT_LOADS_CURL
#include <dlfcn.h>
#endif

#include <whiteout/utils/simple_http_handler.h>

#include "builds.h"
#include "http.h"
#include "install.h"
#include "launch.h"
#include "overlay.h"
#include "pins.h"
#include "resolve.h"
#include "update.h"
#include "verify.h"

namespace {

constexpr std::string_view kHelp = R"(usage: casckit <command> [options]

commands:
  builds      list the builds that can be installed
  resolve     print the build to install and where its files are
  install     download the client into a new folder
  update      bring an install to another build
  verify      check the game data of an install folder
  overlay     add files to an install or replace some of its files
  launch      start the client in an install folder (Windows)

'casckit <command> --help' lists a command's options.
Unofficial; not affiliated with Blizzard Entertainment.
)";

/// Whether the error output is a terminal.
bool errIsTerminal() {
#ifdef _WIN32
    // https://learn.microsoft.com/cpp/c-runtime-library/reference/isatty
    return _isatty(_fileno(stderr)) != 0;
#else
    return isatty(STDERR_FILENO) != 0;
#endif
}

#ifdef _WIN32
/// Lets the console show file names, which are UTF-8 here, and sets it back at the end.
class ConsoleText {
public:
    // https://learn.microsoft.com/windows/console/setconsoleoutputcp
    ConsoleText() : before_(GetConsoleOutputCP()) { SetConsoleOutputCP(CP_UTF8); }
    ~ConsoleText() {
        if (before_ != 0)
            SetConsoleOutputCP(before_);
    }
    ConsoleText(const ConsoleText&) = delete;
    ConsoleText& operator=(const ConsoleText&) = delete;

private:
    UINT before_; ///< 0 without a console.
};
#endif

/// Whether downloads can work at all. Only a standalone build for Linux has to ask: it loads libcurl
/// at run time, under these names. Without it, every server would seem to be down.
bool canDownload() {
#ifdef CASCKIT_LOADS_CURL
    for (const char* const name : {"libcurl.so.4", "libcurl-gnutls.so.4"})
        if (dlopen(name, RTLD_NOW | RTLD_LOCAL)) // Stays loaded for WhiteoutLib.
            return true;
    return false;
#else
    return true;
#endif
}

} // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    const ConsoleText consoleText;
#endif
    const std::vector<std::string_view> args(argv + 1, argv + argc);
    if (args.empty()) {
        std::cerr << kHelp;
        return casckit::ExitUsage;
    }
    const std::string_view command = args.front();
    if (command == "--help" || command == "-h") {
        std::cout << kHelp;
        return casckit::ExitOk;
    }
    if (command == "--version") {
        std::cout << "casckit " CASCKIT_VERSION "\n";
        return casckit::ExitOk;
    }
    if (command == "builds" || command == "resolve" || command == "install" ||
        command == "update") {
        const bool help = std::ranges::any_of(
            args, [](std::string_view arg) { return arg == "--help" || arg == "-h"; });
        if (!help && !canDownload()) {
            std::cerr << "casckit: downloads need libcurl, which is not installed. Its package is "
                         "libcurl4 on Debian and Ubuntu, libcurl on Fedora and curl on Arch\n";
            return casckit::ExitNetwork;
        }
        // Enough workers for every host of a region (three at most) at two requests each.
        whiteout::utils::SimpleHttpHandler handler(8);
        casckit::HttpClient http(handler);
        const std::vector<std::string_view> rest(args.begin() + 1, args.end());
        if (command == "builds")
            return casckit::runBuilds(rest, http, casckit::builtInPins(), std::cout, std::cerr);
        if (command == "resolve")
            return casckit::runResolve(rest, http, casckit::builtInPins(), std::cout, std::cerr);
        casckit::InstallEnvironment environment;
        environment.progress = errIsTerminal();
        const auto run = command == "install" ? casckit::runInstall : casckit::runUpdate;
        return run(rest, http, casckit::builtInPins(), std::cout, std::cerr, environment);
    }
    if (command == "verify")
        return casckit::runVerify({args.begin() + 1, args.end()}, errIsTerminal(), std::cout,
                                  std::cerr);
    if (command == "overlay")
        return casckit::runOverlay({args.begin() + 1, args.end()}, std::cout, std::cerr);
    if (command == "launch") {
        const auto system = casckit::windowsClientSystem();
        return casckit::runLaunch({args.begin() + 1, args.end()}, system.get(), std::cout,
                                  std::cerr);
    }
    std::cerr << "casckit: unknown command '" << command << "'\nTry 'casckit --help'.\n";
    return casckit::ExitUsage;
}
