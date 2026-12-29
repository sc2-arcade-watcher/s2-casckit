// SPDX-License-Identifier: BSD-3-Clause
#include "builds.h"

#include <algorithm>
#include <cstdint>
#include <expected>
#include <ostream>
#include <string>

#include "output.h"
#include "product.h"
#include "resolve.h"

namespace casckit {
namespace {

constexpr std::string_view kHelp = R"(usage: casckit builds [options]

List the builds that 'install' and 'update' can take, newest first: those that
this program knows, and the live ones.

  --product <p>    only this one: s2 (global), s2t (public test) or s2c (China);
                   hero or herot (public test) for Heroes of the Storm
  --json           print JSON
  --help           print this text

exit codes: 0 ok, 2 usage
)";

struct BuildsOptions {
    std::string product; ///< Empty for all.
    bool json = false;
    bool help = false;
};

std::expected<BuildsOptions, std::string> parseBuildsArgs(
    const std::vector<std::string_view>& args) {
    BuildsOptions options;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string name(args[i]);
        if (name == "--json") {
            options.json = true;
        } else if (name == "--help" || name == "-h") {
            options.help = true;
        } else if (name == "--product") {
            const auto product = i + 1 < args.size() ? parseResolveArgs({name, args[++i]})
                                                     : parseResolveArgs({name});
            if (!product)
                return std::unexpected(product.error());
            options.product = product->product;
        } else {
            return std::unexpected("unknown argument '" + name + "'");
        }
    }
    return options;
}

struct ListedBuild {
    std::uint32_t build = 0;
    std::string version;
    bool live = false;
};

/// The builds of @p pins and the live one, newest first.
std::vector<ListedBuild> listBuilds(HttpClient& http, const PinList& pins, std::ostream& err) {
    std::vector<ListedBuild> builds;
    for (const Pin& pin : pins.builds)
        builds.push_back({pin.build, pin.version});
    ResolveOptions options;
    setProduct(options, pins.product);
    const auto live = fetchLive(http, options);
    if (!live) {
        err << "casckit: the live build of " << pins.product
            << " is not known: " << live.error().message << "\n";
        return builds;
    }
    const auto at = std::ranges::find(builds, live->build, &ListedBuild::build);
    if (at != builds.end())
        at->live = true;
    else
        builds.push_back({live->build, live->version, true});
    std::ranges::sort(builds, std::ranges::greater{}, &ListedBuild::build);
    return builds;
}

} // namespace

int runBuilds(const std::vector<std::string_view>& args, HttpClient& http,
              const std::vector<PinList>& pins, std::ostream& out, std::ostream& err) {
    const auto options = parseBuildsArgs(args);
    if (!options) {
        err << "casckit: " << options.error() << "\nTry 'casckit builds --help'.\n";
        return ExitUsage;
    }
    if (options->help) {
        out << kHelp;
        return ExitOk;
    }
    std::string json;
    for (const PinList& list : pins) {
        if (!options->product.empty() && options->product != list.product)
            continue;
        const std::vector<ListedBuild> builds = listBuilds(http, list, err);
        if (!options->json)
            out << productText(list.product) << "\n";
        for (const ListedBuild& build : builds) {
            if (!options->json) {
                out << "  " << build.version << (build.live ? "  live" : "") << "\n";
                continue;
            }
            json += (json.empty() ? "{\"product\":" : ",{\"product\":") + jsonString(list.product) +
                    ",\"build\":" + std::to_string(build.build) +
                    ",\"version\":" + jsonString(build.version) +
                    ",\"live\":" + (build.live ? "true" : "false") + "}";
        }
    }
    if (options->json)
        out << "[" << json << "]\n";
    return ExitOk;
}

} // namespace casckit
