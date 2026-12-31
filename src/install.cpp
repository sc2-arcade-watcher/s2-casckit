// SPDX-License-Identifier: BSD-3-Clause
#include "install.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <ostream>
#include <system_error>
#include <utility>

#include <whiteout/storages/casc/raw_store_writer.h>

#include "build_files.h"
#include "client_files.h"
#include "folder_lock.h"
#include "install_folder.h"
#include "output.h"
#include "product.h"
#include "store_fill.h"

namespace casckit {
namespace {

namespace fs = std::filesystem;
namespace casc = whiteout::storages::casc;

constexpr std::string_view kHelp =
    R"(usage: casckit install <folder> [options]
       casckit install --dry-run [options]
       casckit install <folder> --client-files-only [options]

Download StarCraft II or Heroes of the Storm from Blizzard's content servers
into a new or empty folder: the program files, and the game data that the client
needs to start offline. If it is interrupted, run it again with the same folder:
it goes on with the same build and languages, and downloads only what is
missing.

  --dry-run               print what an install needs, and write nothing
  --client-files-only     write only the program files (Versions, Support64 and
                          Support/BlizzardBrowser). The folder must be new,
                          empty, or from an earlier run with this option; the
                          game data cannot be added later
  --no-verify             do not read all game data again at the end
  --servers <s>           where the client itself may download missing game data:
                          offline (nowhere, the default) or blizzard
  --text-locale <l>       language of texts, such as enUS (default: enUS)
  --asset-locale <l>      language of voices (default: enUS)
  --product <p>           s2 (global, the default), s2t (public test) or s2c
                          (China); hero or herot (public test) for Heroes of
                          the Storm
  --build <n>             this build of the product instead of the live one;
                          'casckit builds' lists them
  --cdn-region <r>        content servers to use: us, eu, kr, tw, cn (default: us)
  --mirror <folder>       a folder with copies of files from Blizzard's servers,
                          laid out as there: data/ab/cd/<key>, config, patch.
                          It is tried first; can be given more than once
  --help                  print this text

exit codes: 0 ok, 2 usage, 3 server not reachable, 4 build not usable,
            5 folder not usable or not enough space, 6 game data damaged,
            7 game data not checked in full
)";

constexpr std::array<std::string_view, 12> kLocales = {"deDE", "enUS", "esES", "esMX",
                                                       "frFR", "itIT", "koKR", "plPL",
                                                       "ptBR", "ruRU", "zhCN", "zhTW"};

std::expected<void, ResolveError> dryRun(HttpClient& http, BuildFiles& files,
                                         const ResolvedBuild& build, const Locales& locales,
                                         std::ostream& out, std::ostream& err) {
    auto needed = findNeeded(files, build, locales);
    if (!needed)
        return std::unexpected(needed.error());
    const auto dropped = dropMissing(http, files, *needed, {}, nullptr);
    if (!dropped)
        return std::unexpected(dropped.error());
    const auto programs = blobsOf(files, needed->programs);
    if (!programs)
        return std::unexpected(programs.error());
    if (const auto config = files.fetchPatchConfig(build.buildText); !config)
        return std::unexpected(config.error());
    if (const auto patch = files.fetchPatchManifest(build.buildText); !patch)
        return std::unexpected(patch.error());
    printNeeded(*needed, locales, out);
    leftOut(files, *dropped, err);
    const BlobPlan store = files.plan(needed->store);
    const BlobPlan rest = files.plan(*programs);
    if (http.mirror())
        out << "from mirror   " << store.mirrorBlobs + rest.mirrorBlobs << " files, "
            << megabytes(store.mirrorBytes + rest.mirrorBytes) << "\n";
    out << "to download   " << megabytes(store.bytes + rest.bytes) << "\n";
    return {};
}

/// Why @p folder cannot take the program files, or an empty string. Another install is refused:
/// it always has files besides these folders.
std::string folderProblem(const fs::path& folder) {
    std::error_code error;
    const fs::file_status status = fs::status(folder, error);
    if (status.type() == fs::file_type::not_found)
        return {};
    if (error)
        return "cannot open the folder: " + error.message();
    if (!fs::is_directory(status))
        return "it is not a folder";
    fs::directory_iterator entry(folder, error);
    for (; !error && entry != fs::directory_iterator(); entry.increment(error)) {
        const std::u8string name = entry->path().filename().u8string();
        if (name != u8"Versions" && name != u8"Support64" && name != u8"Support")
            return "it has other files, such as '" + std::string(name.begin(), name.end()) +
                   "'; choose a new or empty folder";
    }
    return error ? "cannot read the folder: " + error.message() : "";
}

// --- The whole client ---------------------------------------------------------

/// What the first run chose, if @p folder has an unfinished install.
std::expected<std::optional<InstallMarker>, ResolveError> findMarker(
    const InstallOptions& options) {
    const auto kind = inspectFolder(options.folder);
    if (!kind)
        return badFolder(kind.error());
    if (*kind == FolderKind::New)
        return std::nullopt;
    auto marker = readMarker(options.folder);
    if (!marker)
        return badFolder(marker.error());
    if ((options.build.build && *options.build.build != marker->build) ||
        (options.build.productGiven && options.build.product != marker->product) ||
        (options.textLocaleGiven && options.locales.text != marker->textLocale) ||
        (options.assetLocaleGiven && options.locales.assets != marker->assetLocale))
        return badFolder("it has an unfinished install of build " + std::to_string(marker->build) +
                         " of " + productText(marker->product) + " with " + marker->textLocale +
                         " texts and " + marker->assetLocale +
                         " voices, which cannot be changed; choose another folder, or leave out "
                         "the options that differ");
    return std::move(*marker);
}

/// Lock @p folder for @p lock.
/// @return An empty string, or why it is not locked.
std::string takeLock(const fs::path& folder, FolderLock& lock) {
    auto taken = lockFolder(folder);
    if (!taken)
        return taken.error();
    lock = std::move(*taken);
    return {};
}

/// Open the store of a run that did not finish, and lock its folder. All of its data is read.
std::expected<casc::RawStoreWriter, ResolveError> resumeStore(const fs::path& folder,
                                                              FolderLock& lock) {
    if (const std::string problem = takeLock(folder, lock); !problem.empty())
        return badFolder(problem);
    casc::RawResumeError why = casc::RawResumeError::None;
    auto writer = casc::RawStoreWriter::resume(
        utf8(folder), {.dataFolder = dataFolderIn(folder)}, casc::RawResumeDamage::Refuse, &why);
    if (writer)
        return std::move(*writer);
    switch (why) {
    case casc::RawResumeError::Damaged:
        return std::unexpected(
            ResolveError{ExitDamaged, "game data written by an earlier run is damaged, so the "
                                      "install cannot go on; nothing was deleted. Install into "
                                      "another folder, and check the disk"});
    case casc::RawResumeError::Inaccessible:
        return badFolder("the game data of the earlier run cannot be read or changed");
    default:
        return badFolder("its " + dataFolderIn(folder) +
                         " folder is not what an earlier run left; choose another folder");
    }
}

/// Make @p folder a new store with its marker, and lock it. Until the marker is there, another run
/// can do the same; one of them gets the lock.
std::expected<casc::RawStoreWriter, ResolveError> createStore(const fs::path& folder,
                                                              const InstallMarker& marker,
                                                              FolderLock& lock) {
    if (const std::string problem = clearLeftovers(folder); !problem.empty())
        return badFolder(problem);
    auto writer = casc::RawStoreWriter::create(
        utf8(folder), {.dataFolder = std::string(findProduct(marker.product)->game->dataFolder)});
    if (!writer)
        return badFolder("cannot create the game data folder in it");
    if (const std::string problem = takeLock(folder, lock); !problem.empty())
        return badFolder(problem);
    if (const std::string problem = writeMarker(folder, marker); !problem.empty())
        return badFolder(problem);
    return std::move(*writer);
}

std::expected<void, ResolveError> installAll(HttpClient& http, InstallOptions options,
                                             const std::vector<PinList>& pins,
                                             const InstallEnvironment& environment,
                                             std::ostream& out, std::ostream& err) {
    auto marker = findMarker(options);
    if (!marker)
        return std::unexpected(marker.error());
    if (const auto used = useMirrors(http, options.mirrors, out); !used)
        return used;
    const bool resuming = marker->has_value();
    if (resuming)
        setProduct(options.build, (*marker)->product);
    const auto build =
        resuming ? reopenBuild(http, options.build,
                               {(*marker)->build, (*marker)->version, (*marker)->buildConfig,
                                (*marker)->cdnConfig},
                               pins)
                 : resolveBuild(http, options.build, pins);
    if (!build)
        return std::unexpected(build.error());
    if (options.blizzardServers &&
        (build->cdn.clientHosts.empty() || build->cdn.clientServers.empty()))
        return std::unexpected(
            ResolveError{ExitNetwork, "the version server does not say which servers the client "
                                      "can use; try later, or leave out '--servers blizzard'"});
    if (!build->reason.empty())
        err << "casckit: using a pinned build: " << build->reason << "\n";
    out << "product       " << productText(build->product) << "\n"
        << "build         " << build->version
        << (resuming      ? " (of the unfinished install)"
            : build->live ? " (live)"
                          : " (pinned)")
        << std::endl;
    if (!resuming)
        *marker = InstallMarker{build->build,         build->version,
                                build->buildConfig,   build->cdnConfig,
                                options.locales.text, options.locales.assets,
                                build->product};
    const Locales locales{(*marker)->textLocale, (*marker)->assetLocale};

    auto newBuild = fetchNewBuild(http, *build, locales);
    if (!newBuild)
        return std::unexpected(newBuild.error());
    const auto dropped =
        dropMissing(http, newBuild->files, newBuild->needed, options.folder, nullptr);
    if (!dropped)
        return std::unexpected(dropped.error());
    printNeeded(newBuild->needed, locales, out);
    (*marker)->leftOut = leftOut(newBuild->files, *dropped, err);
    (*marker)->ownBuildConfig = newBuild->ownConfig ? newBuild->ownConfig->key : "";

    const auto checkSpace = [&](const casc::RawStoreWriter* writer) {
        return spaceProblem(*newBuild, writer, options.folder, environment.space);
    };
    if (resuming)
        out << "reading what the earlier run downloaded" << std::endl;
    else if (const std::string problem = checkSpace(nullptr); !problem.empty())
        return badFolder(problem);
    FolderLock lock;
    auto writer = resuming ? resumeStore(options.folder, lock)
                           : createStore(options.folder, **marker, lock);
    if (!writer)
        return std::unexpected(writer.error());
    if (resuming)
        if (const std::string problem = checkSpace(&*writer); !problem.empty())
            return badFolder(problem);
    // What is left out may have changed since the earlier run.
    if (resuming)
        if (const std::string problem = writeMarker(options.folder, **marker); !problem.empty())
            return badFolder(problem);

    const BuildInfoServers servers =
        options.blizzardServers
            ? BuildInfoServers{build->cdn.clientHosts, build->cdn.clientServers}
            : offlineServers();
    auto filled = fillStore(http, *newBuild, *build,
                            buildInfoText(**marker, build->cdn.path, servers), *writer,
                            options.folder, environment, out, err);
    if (!filled)
        filled.error().message += "\nWhat was downloaded is kept. Run the same command again to "
                                  "go on";
    return filled;
}

int runInstallAll(HttpClient& http, const InstallOptions& options,
                  const std::vector<PinList>& pins, const InstallEnvironment& environment,
                  std::ostream& out, std::ostream& err) {
    if (const auto done = installAll(http, options, pins, environment, out, err); !done)
        return report(done.error(), options.folder, err);
    if (options.verify)
        if (const ExitCode code = verifyAtEnd(options.folder, environment, out, err);
            code != ExitOk)
            return code;
    out << "done" << std::endl;
    return ExitOk;
}

} // namespace

std::expected<InstallOptions, std::string> parseInstallArgs(
    const std::vector<std::string_view>& args) {
    InstallOptions options;
    std::vector<std::string_view> forResolve;
    bool serversGiven = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string name(args[i]);
        if (name == "--dry-run") {
            options.dryRun = true;
        } else if (name == "--client-files-only") {
            options.clientFilesOnly = true;
        } else if (name == "--no-verify") {
            options.verify = false;
        } else if (name == "--help" || name == "-h") {
            options.help = true;
        } else if (name == "--text-locale" || name == "--asset-locale") {
            if (++i == args.size())
                return std::unexpected(name + " needs a value");
            if (std::ranges::find(kLocales, args[i]) == kLocales.end()) {
                std::string known;
                for (const std::string_view locale : kLocales)
                    known.append(known.empty() ? "" : ", ").append(locale);
                return std::unexpected("unknown locale '" + std::string(args[i]) +
                                       "'; the locales are " + known);
            }
            const bool text = name == "--text-locale";
            (text ? options.locales.text : options.locales.assets) = args[i];
            (text ? options.textLocaleGiven : options.assetLocaleGiven) = true;
        } else if (name == "--servers") {
            if (++i == args.size())
                return std::unexpected(name + " needs a value");
            if (args[i] != "offline" && args[i] != "blizzard")
                return std::unexpected("--servers is offline or blizzard, not '" +
                                       std::string(args[i]) + "'");
            options.blizzardServers = args[i] == "blizzard";
            serversGiven = true;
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
    if (options.help)
        return options;
    if (options.dryRun && options.clientFilesOnly)
        return std::unexpected("--dry-run and --client-files-only exclude each other");
    if (!options.verify && (options.dryRun || options.clientFilesOnly))
        return std::unexpected("--no-verify is only for a full install");
    if (serversGiven && (options.dryRun || options.clientFilesOnly))
        return std::unexpected("--servers is only for a full install");
    if (!options.dryRun && options.folder.empty())
        return std::unexpected("which folder?");
    return options;
}

int runInstall(const std::vector<std::string_view>& args, HttpClient& http,
               const std::vector<PinList>& pins, std::ostream& out, std::ostream& err,
               const InstallEnvironment& environment) {
    const auto options = parseInstallArgs(args);
    if (!options) {
        err << "casckit: " << options.error() << "\nTry 'casckit install --help'.\n";
        return ExitUsage;
    }
    if (options->help) {
        out << kHelp;
        return ExitOk;
    }
    if (!options->dryRun && !options->clientFilesOnly)
        return runInstallAll(http, *options, pins, environment, out, err);
    if (options->clientFilesOnly) {
        const std::string problem = folderProblem(options->folder);
        if (!problem.empty()) {
            err << "casckit: " << options->folder << ": " << problem << "\n";
            return ExitFolder;
        }
    }

    const auto run = [&]() -> std::expected<void, ResolveError> {
        if (const auto used = useMirrors(http, options->mirrors, out); !used)
            return used;
        const auto build = resolveBuild(http, options->build, pins);
        if (!build)
            return std::unexpected(build.error());
        if (!build->reason.empty())
            err << "casckit: using a pinned build: " << build->reason << "\n";
        out << "product       " << productText(build->product) << "\n"
            << "build         " << build->version << (build->live ? " (live)" : " (pinned)")
            << std::endl;
        auto files = BuildFiles::open(http, *build);
        if (!files)
            return std::unexpected(files.error());
        if (options->dryRun)
            return dryRun(http, *files, *build, options->locales, out, err);
        auto list = fetchClientFileList(*files, build->buildText);
        if (!list)
            return std::unexpected(list.error());
        const auto staged = stageClientFiles(http, *files, *list, options->folder, out);
        return staged ? placeClientFiles(*list, options->folder) : staged;
    };
    const auto done = run();
    if (!done) {
        err << "casckit: " << done.error().message << "\n";
        return done.error().code;
    }
    if (options->clientFilesOnly)
        out << "done" << std::endl;
    return ExitOk;
}

} // namespace casckit
