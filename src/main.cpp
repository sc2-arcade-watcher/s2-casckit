// SPDX-License-Identifier: BSD-3-Clause
#include <iostream>
#include <string_view>
#include <vector>

#include <whiteout/utils/simple_http_handler.h>

#include "http.h"
#include "pins.h"
#include "resolve.h"

namespace {

constexpr std::string_view kHelp = R"(usage: casckit <command> [options]

commands:
  resolve     print the build to install and where its files are

'casckit <command> --help' lists a command's options.
Unofficial; not affiliated with Blizzard Entertainment.
)";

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
    if (command == "resolve") {
        // Enough workers for every host of a region (three at most) at two requests each.
        whiteout::utils::SimpleHttpHandler handler(8);
        casckit::HttpClient http(handler);
        return casckit::runResolve({args.begin() + 1, args.end()}, http, casckit::builtInPins(),
                                   std::cout, std::cerr);
    }
    std::cerr << "casckit: unknown command '" << command << "'\nTry 'casckit --help'.\n";
    return casckit::ExitUsage;
}
