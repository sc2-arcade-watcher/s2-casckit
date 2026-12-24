// SPDX-License-Identifier: BSD-3-Clause
#include <cstdio>
#include <iostream>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include <whiteout/utils/simple_http_handler.h>

#include "http.h"
#include "install.h"
#include "pins.h"
#include "resolve.h"
#include "update.h"
#include "verify.h"

namespace {

constexpr std::string_view kHelp = R"(usage: casckit <command> [options]

commands:
  resolve     print the build to install and where its files are
  install     download the client into a new folder
  update      bring an install to another build
  verify      check the game data of an install folder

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

} // namespace

int main(int argc, char** argv) {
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
    if (command == "resolve" || command == "install" || command == "update") {
        // Enough workers for every host of a region (three at most) at two requests each.
        whiteout::utils::SimpleHttpHandler handler(8);
        casckit::HttpClient http(handler);
        const std::vector<std::string_view> rest(args.begin() + 1, args.end());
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
    std::cerr << "casckit: unknown command '" << command << "'\nTry 'casckit --help'.\n";
    return casckit::ExitUsage;
}
