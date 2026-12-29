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
Blizzard still has, and the live ones.

  --all            also list the known builds that Blizzard no longer offers:
                     needs a mirror   can be installed with 'install --mirror'
                                      by those who have copies of its files
                     incomplete       the same, without the map editor or
                                      another file the game may do without
                     not available    no copy of all its files is known
                     encrypted        its build config cannot be read
                     older format     from before StarCraft II 3.0
  --product <p>    only this one: s2 (global), s2t (public test) or s2c (China);
                   hero or herot (public test) for Heroes of the Storm
  --json           print JSON
  --help           print this text

exit codes: 0 ok, 2 usage
)";

struct BuildsOptions {
    std::string product; ///< Empty for all.
    bool all = false;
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
        } else if (name == "--all") {
            options.all = true;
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
    const KnownBuild* known = nullptr; ///< If Blizzard no longer offers it.
};

std::string_view textFor(KnownState state) {
    switch (state) {
    case KnownState::NeedsMirror:
        return "needs a mirror";
    case KnownState::Incomplete:
        return "needs a mirror, incomplete";
    case KnownState::Gone:
        return "not available";
    case KnownState::Encrypted:
        return "encrypted";
    case KnownState::OldFormat:
        return "older format";
    }
    return "";
}

/// What stands behind the version.
std::string noteOf(const ListedBuild& build, const std::string& product) {
    if (!build.known)
        return build.live ? "live" : "";
    const std::string& name = build.known->product;
    return (name == product || name.empty() ? "" : name + ", ") +
           std::string(textFor(build.known->state));
}

/// The builds of @p pins and the live one, newest first; with @p all also those no longer offered.
std::vector<ListedBuild> listBuilds(HttpClient& http, const PinList& pins, bool all,
                                    std::ostream& err) {
    std::vector<ListedBuild> builds;
    for (const Pin& pin : pins.builds)
        builds.push_back({pin.build, pin.version});
    if (all)
        for (const KnownBuild& known : pins.known)
            builds.push_back({known.build, known.version, false, &known});
    std::ranges::sort(builds, std::ranges::greater{}, &ListedBuild::build);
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
        const std::vector<ListedBuild> builds = listBuilds(http, list, options->all, err);
        std::size_t width = 0;
        for (const ListedBuild& build : builds)
            width = std::max(width, build.version.size());
        if (!options->json)
            out << productText(list.product) << "\n";
        for (const ListedBuild& build : builds) {
            if (!options->json) {
                const std::string note = noteOf(build, list.product);
                out << "  " << build.version;
                if (!note.empty())
                    out << std::string(width - build.version.size() + 2, ' ') << note;
                out << "\n";
                continue;
            }
            json += (json.empty() ? "{\"product\":" : ",{\"product\":") + jsonString(list.product) +
                    ",\"build\":" + std::to_string(build.build) +
                    ",\"version\":" + jsonString(build.version) +
                    ",\"live\":" + (build.live ? "true" : "false") + ",\"state\":" +
                    jsonString(build.known ? wordFor(build.known->state) : "offered") + "}";
        }
    }
    if (options->json)
        out << "[" << json << "]\n";
    return ExitOk;
}

} // namespace casckit
