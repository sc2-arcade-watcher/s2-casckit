// SPDX-License-Identifier: BSD-3-Clause
#include "update.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <optional>
#include <ostream>
#include <utility>

#include "folder_lock.h"
#include "product.h"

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

If the install already has that build, its program files are checked, and those
that are missing or damaged are downloaded again. Missing game data is added, but
damaged game data is not repaired.

  --product <p>       change StarCraft II to s2 (global), s2t (public test) or
                      s2c (China), or Heroes of the Storm to hero or herot
                      (public test); without it the product stays
  --build <n>         this build instead of the live one, also an older one;
                      'casckit builds' lists them
  --no-verify         do not read all game data again at the end
  --cdn-region <r>    content servers to use: us, eu, kr, tw, cn (default: us)
  --mirror <folder>   a folder with copies of files from Blizzard's servers, laid
                      out as there: data/ab/cd/<key>, config, patch. It is tried
                      first; can be given more than once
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
        target->product == installed.marker.product &&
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
    if (installed.buildConfig == clientConfigOf(installed.marker))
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
                     " is not one of Blizzard's), and an update would drop the changes. If that is "
                     "from 'casckit overlay', 'casckit overlay --remove' takes it out");
}

/// Download the program files of the installed build that are missing or damaged, except those that
/// @p leftOut names. The store does not have them, and is not changed.
/// @return Whether there were any.
std::expected<bool, ResolveError> repairPrograms(HttpClient& http, const ResolvedBuild& build,
                                                 const fs::path& folder,
                                                 const std::string& leftOut,
                                                 const InstallEnvironment& environment,
                                                 std::ostream& out) {
    auto programs = installedPrograms(folder, build.buildText);
    if (!programs)
        return std::unexpected(programs.error());
    const auto without = splitWords(leftOut);
    std::erase_if(*programs, [&](const ClientFile& file) {
        return std::ranges::find(without, file.path) != without.end();
    });
    const std::size_t total = programs->size();
    std::erase_if(*programs,
                  [&](const ClientFile& file) { return hasClientFile(folder, file); });
    if (programs->empty())
        return false;
    out << "checked       " << total << " program files, " << programs->size()
        << " missing or damaged" << std::endl;

    std::uint64_t space = kSpareSpace;
    for (const ClientFile& file : *programs)
        space += file.size;
    if (const std::string problem = spaceProblem(folder, space, environment.space);
        !problem.empty())
        return badFolder(problem);
    const auto files = BuildFiles::open(http, build);
    if (!files)
        return std::unexpected(files.error());
    if (const auto staged = stageClientFiles(http, *files, *programs, folder, out); !staged)
        return std::unexpected(staged.error());
    if (const auto placed = placeClientFiles(*programs, folder); !placed)
        return std::unexpected(placed.error());
    return true;
}

/// Bring back the patch config that @p buildConfig names, that of the client. casckit 0.1.0 did not
/// install it.
/// @return Whether it was missing or damaged.
std::expected<bool, ResolveError> repairPatchConfig(HttpClient& http, const ResolvedBuild& build,
                                                    const ConfigText& buildConfig,
                                                    const fs::path& folder, std::ostream& out) {
    const auto key = missingPatchConfig(folder, buildConfig);
    if (!key)
        return false;
    const auto body =
        http.get(cdnUrls(build.cdn, "config", *key),
                 [&](const Body& bytes) { return md5Hex(bytes) == *key; });
    if (!body)
        return std::unexpected(toError("patch config " + *key, body.error()));
    const std::string_view text(reinterpret_cast<const char*>(body->data()), body->size());
    if (const std::string problem = writeConfig(folder, dataFolderIn(folder), *key, text);
        !problem.empty())
        return badFolder(problem);
    out << "added the patch config, which was missing or damaged" << std::endl;
    return true;
}

enum class Updated {
    Nothing,
    Programs, ///< Files of the installed build outside its store; the store is as it was.
    Store,
};

/// @return What had to be changed.
std::expected<Updated, ResolveError> update(HttpClient& http, UpdateOptions options,
                                            const std::vector<PinList>& pins,
                                            const InstallEnvironment& environment, std::ostream& out,
                                            std::ostream& err) {
    const auto lock = lockFolder(options.folder);
    if (!lock)
        return badFolder(lock.error());
    const auto installed = readInstalled(options.folder);
    if (!installed)
        return badFolder(installed.error());
    if (const auto used = useMirrors(http, options.mirrors, out); !used)
        return std::unexpected(used.error());
    out << "installed     " << installed->version << " of "
        << productText(installed->marker.product) << std::endl;
    if (!options.build.productGiven)
        setProduct(options.build, installed->marker.product);
    if (const Game& game = *findProduct(installed->marker.product)->game;
        findProduct(options.build.product)->game != &game)
        return badFolder("it has " + std::string(game.name) +
                         "; install the other game into another folder");
    const auto target = findTarget(http, options.build, *installed, pins);
    if (!target)
        return std::unexpected(target.error());
    if (!target->reason.empty())
        err << "casckit: using a pinned build: " << target->reason << "\n";
    out << "product       " << productText(target->product) << "\n"
        << "build         " << target->version << (target->live ? " (live)" : " (pinned)")
        << std::endl;

    // Early installs named an address that made the client's start slow.
    const bool early = installed->servers.hosts == "127.0.0.1" &&
                       installed->servers.servers == "http://127.0.0.1:9/";
    const bool offline = early || installed->servers.hosts == offlineServers().hosts;
    InstallMarker marker{target->build,
                         target->version,
                         target->buildConfig,
                         target->cdnConfig,
                         installed->marker.textLocale,
                         installed->marker.assetLocale,
                         target->product};
    const auto clientConfig = readLocalConfig(options.folder, installed->buildConfig);
    const bool own = clientConfig && isOwnConfigOf(*clientConfig, target->buildText);
    // The CDN config changes without a new build. Only a client that downloads needs the new one.
    if ((own || target->buildConfig == installed->buildConfig) &&
        (offline || target->cdnConfig == installed->cdnConfig)) {
        marker.cdnConfig = installed->cdnConfig;
        if (marker.buildConfig == installed->marker.buildConfig)
            marker.leftOut = installed->marker.leftOut;
        if (own)
            marker.ownBuildConfig = installed->buildConfig;
        if (marker != installed->marker) {
            // An update was stopped after its last change to the store.
            if (const std::string problem = writeMarker(options.folder, marker); !problem.empty())
                return badFolder(problem);
            out << "finished the update of an earlier run" << std::endl;
        }
        const auto config = repairPatchConfig(
            http, *target, own ? *clientConfig : target->buildText, options.folder, out);
        if (!config)
            return std::unexpected(config.error());
        const auto repaired = repairPrograms(http, *target, options.folder, marker.leftOut,
                                             environment, out);
        if (!repaired)
            return std::unexpected(repaired.error());
        const auto missing = missingGameFiles(options.folder, target->buildText,
                                              {marker.textLocale, marker.assetLocale});
        if (!missing)
            return std::unexpected(missing.error());
        if (*missing == 0)
            return *config || *repaired ? Updated::Programs : Updated::Nothing;
        // An older casckit did not know that they are needed.
        out << "game data     " << *missing
            << (*missing == 1 ? " game file is missing" : " game files are missing") << std::endl;
        marker.cdnConfig = target->cdnConfig;
    }
    if (const auto unchanged = checkUnchanged(http, options.build, *installed, pins); !unchanged)
        return std::unexpected(unchanged.error());

    const Locales locales{marker.textLocale, marker.assetLocale};
    auto newBuild = fetchNewBuild(http, *target, locales);
    if (!newBuild)
        return std::unexpected(newBuild.error());
    auto writer = openStore(options.folder);
    if (!writer)
        return std::unexpected(writer.error());
    const auto dropped =
        dropMissing(http, newBuild->files, newBuild->needed, options.folder, &*writer);
    if (!dropped)
        return std::unexpected(dropped.error());
    printNeeded(newBuild->needed, locales, out);
    marker.leftOut = leftOut(newBuild->files, *dropped, err);
    marker.ownBuildConfig = newBuild->ownConfig ? newBuild->ownConfig->key : "";
    if (const std::string problem =
            spaceProblem(*newBuild, &*writer, options.folder, environment.space);
        !problem.empty())
        return badFolder(problem);

    // An update does not change whether the client may download.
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
    return Updated::Store;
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
        } else if (name == "--mirror") {
            if (++i == args.size() || args[i].empty())
                return std::unexpected("--mirror needs a folder");
            options.mirrors.emplace_back(args[i]);
        } else if (name == "--build" || name == "--product" || name == "--cdn-region") {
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
    if (*updated == Updated::Nothing) {
        out << "already installed" << std::endl;
        return ExitOk;
    }
    if (options->verify && *updated == Updated::Store)
        if (const ExitCode code = verifyAtEnd(options->folder, environment, out, err);
            code != ExitOk)
            return code;
    out << "done" << std::endl;
    return ExitOk;
}

} // namespace casckit
