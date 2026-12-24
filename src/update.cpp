// SPDX-License-Identifier: BSD-3-Clause
#include "update.h"

#include <charconv>
#include <cstdint>
#include <optional>
#include <ostream>
#include <utility>

namespace casckit {
namespace {

namespace fs = std::filesystem;
namespace casc = whiteout::storages::casc;

constexpr std::string_view kHelp = R"(usage: casckit update <folder> [options]

Bring an install that casckit made to the live build. Only what the install
lacks is downloaded, and its languages stay the same. Close the game first, and
do not start it before the update is done.

If it is interrupted, the install still has its old build. Run the command again
to go on.

  --build <n>         this build instead of the live one, also an older one; it
                      must be live or pinned
  --no-verify         do not read all game data again at the end
  --cdn-region <r>    content servers to use: us, eu, kr, tw, cn (default: us)
  --help              print this text

exit codes: 0 ok, 2 usage, 3 server not reachable, 4 build not usable,
            5 folder not usable or not enough space, 6 game data damaged,
            7 game data not checked in full
)";

/// The last number of a version such as 5.0.17.98370.
std::optional<std::uint32_t> buildOf(std::string_view version) {
    version.remove_prefix(version.rfind('.') + 1);
    std::uint32_t build = 0;
    const char* const end = version.data() + version.size();
    const auto [stop, error] = std::from_chars(version.data(), end, build);
    if (error != std::errc{} || stop != end)
        return std::nullopt;
    return build;
}

/// The build to update to. Without --build it is never one that nobody asked for.
std::expected<ResolvedBuild, ResolveError> findTarget(HttpClient& http,
                                                      const ResolveOptions& options,
                                                      const InstalledBuild& installed,
                                                      const std::vector<PinList>& pins) {
    auto target = resolveBuild(http, options, pins);
    if (!target || options.build)
        return target;
    if (!target->live)
        return std::unexpected(ResolveError{
            ExitNetwork, "the live build cannot be had: " + target->reason +
                             "; to use the pinned build, add --build " +
                             std::to_string(target->build)});
    if (const auto build = buildOf(installed.version);
        target->buildConfig != installed.buildConfig && build && target->build < *build)
        return std::unexpected(ResolveError{
            ExitBuildNotUsable, "the live build " + target->version + " is older than the installed " +
                                    installed.version + "; to go back to it, add --build " +
                                    std::to_string(target->build)});
    return target;
}

/// An error if the installed build is neither the one casckit installed nor another of Blizzard's:
/// then somebody has changed the game data, and an update would drop that.
std::expected<void, ResolveError> checkUnchanged(HttpClient& http, const ResolveOptions& options,
                                                 const InstalledBuild& installed,
                                                 const std::vector<PinList>& pins) {
    if (installed.buildConfig == installed.marker.buildConfig)
        return {};
    const auto served = reopenBuild(
        http, options, {0, installed.version, installed.buildConfig, installed.cdnConfig}, pins);
    if (served)
        return {};
    if (served.error().code == ExitNetwork)
        return std::unexpected(ResolveError{
            ExitNetwork, "cannot tell whether the installed build is one of Blizzard's: " +
                             served.error().message});
    return badFolder("its game data was changed (build config " + installed.buildConfig +
                     " is not one of Blizzard's), and an update would drop the changes");
}

std::expected<casc::RawStoreWriter, ResolveError> openStore(const fs::path& folder) {
    casc::RawAppendError why = casc::RawAppendError::None;
    auto writer = casc::RawStoreWriter::append(utf8(folder), {}, &why);
    if (writer)
        return std::move(*writer);
    switch (why) {
    case casc::RawAppendError::Damaged:
        return std::unexpected(ResolveError{
            ExitDamaged, "its game data is damaged; 'casckit verify' lists the problems. Install "
                         "into a new folder"});
    case casc::RawAppendError::InUse:
        return badFolder("the game is running; close it first");
    case casc::RawAppendError::Inaccessible:
        return badFolder("its game data cannot be read or changed");
    default:
        return badFolder("its game data is in a state that casckit cannot add to; install into a "
                         "new folder");
    }
}

/// @return Whether anything had to be downloaded or written to the store.
std::expected<bool, ResolveError> update(HttpClient& http, const UpdateOptions& options,
                                         const std::vector<PinList>& pins,
                                         const InstallEnvironment& environment, std::ostream& out,
                                         std::ostream& err) {
    const auto installed = readInstalled(options.folder);
    if (!installed)
        return badFolder(installed.error());
    out << "installed     " << installed->version << std::endl;
    const auto target = findTarget(http, options.build, *installed, pins);
    if (!target)
        return std::unexpected(target.error());
    if (!target->reason.empty())
        err << "casckit: using a pinned build: " << target->reason << "\n";
    out << "build         " << target->version << (target->live ? " (live)" : " (pinned)")
        << std::endl;

    const InstallMarker marker{target->build,
                               target->version,
                               target->buildConfig,
                               target->cdnConfig,
                               installed->marker.textLocale,
                               installed->marker.assetLocale};
    if (target->buildConfig == installed->buildConfig &&
        target->cdnConfig == installed->cdnConfig) {
        if (marker != installed->marker) {
            // An update was stopped after its last change to the store.
            if (const std::string problem = writeMarker(options.folder, marker); !problem.empty())
                return badFolder(problem);
            out << "finished the update of an earlier run" << std::endl;
        }
        return false;
    }
    if (const auto unchanged = checkUnchanged(http, options.build, *installed, pins); !unchanged)
        return std::unexpected(unchanged.error());

    const Locales locales{marker.textLocale, marker.assetLocale};
    const auto newBuild = fetchNewBuild(http, *target, locales);
    if (!newBuild)
        return std::unexpected(newBuild.error());
    printNeeded(newBuild->needed, locales, out);
    auto writer = openStore(options.folder);
    if (!writer)
        return std::unexpected(writer.error());
    if (const std::string problem =
            spaceProblem(*newBuild, &*writer, options.folder, environment.space);
        !problem.empty())
        return badFolder(problem);

    // An update does not change whether the client may download. Early installs named an address that
    // made its start slow.
    const bool early = installed->servers.hosts == "127.0.0.1" &&
                       installed->servers.servers == "http://127.0.0.1:9/";
    const std::string buildInfo = buildInfoText(marker, target->cdn.path,
                                                early ? offlineServers() : installed->servers);
    if (auto filled = fillStore(http, *newBuild, *target, buildInfo, *writer, options.folder,
                                environment, out, err);
        !filled) {
        filled.error().message += "\nThe install still has its old build. Run the same command "
                                  "again to go on";
        return std::unexpected(filled.error());
    }
    if (const std::string problem = writeMarker(options.folder, marker); !problem.empty())
        return badFolder(problem + "\nThe new build is installed. Run the same command again to "
                                   "finish");
    return true;
}

} // namespace

std::expected<UpdateOptions, std::string> parseUpdateArgs(
    const std::vector<std::string_view>& args) {
    UpdateOptions options;
    std::vector<std::string_view> forResolve;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string name(args[i]);
        if (name == "--no-verify") {
            options.verify = false;
        } else if (name == "--help" || name == "-h") {
            options.help = true;
        } else if (name == "--build" || name == "--cdn-region") {
            forResolve.push_back(args[i]);
            if (i + 1 < args.size())
                forResolve.push_back(args[++i]);
        } else if (name.empty() || name.starts_with('-')) {
            return std::unexpected("unknown argument '" + name + "'");
        } else if (!options.folder.empty()) {
            return std::unexpected("more than one folder given");
        } else {
            options.folder = name;
        }
    }
    auto build = parseResolveArgs(forResolve);
    if (!build)
        return std::unexpected(build.error());
    options.build = std::move(*build);
    if (!options.help && options.folder.empty())
        return std::unexpected("which folder?");
    return options;
}

int runUpdate(const std::vector<std::string_view>& args, HttpClient& http,
              const std::vector<PinList>& pins, std::ostream& out, std::ostream& err,
              const InstallEnvironment& environment) {
    const auto options = parseUpdateArgs(args);
    if (!options) {
        err << "casckit: " << options.error() << "\nTry 'casckit update --help'.\n";
        return ExitUsage;
    }
    if (options->help) {
        out << kHelp;
        return ExitOk;
    }
    const auto updated = update(http, *options, pins, environment, out, err);
    if (!updated)
        return report(updated.error(), options->folder, err);
    if (!*updated) {
        out << "already installed" << std::endl;
        return ExitOk;
    }
    if (options->verify)
        if (const ExitCode code = verifyAtEnd(options->folder, environment, out, err);
            code != ExitOk)
            return code;
    out << "done" << std::endl;
    return ExitOk;
}

} // namespace casckit
