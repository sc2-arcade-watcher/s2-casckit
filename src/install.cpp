// SPDX-License-Identifier: BSD-3-Clause
#include "install.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <ostream>
#include <span>
#include <system_error>
#include <utility>

#include <whiteout/storages/casc/mndx_catalog.h>
#include <whiteout/storages/casc/raw_store_writer.h>

#include "build_files.h"
#include "client_files.h"
#include "install_folder.h"
#include "output.h"
#include "verify.h"

namespace casckit {
namespace {

namespace fs = std::filesystem;
namespace casc = whiteout::storages::casc;

constexpr std::string_view kHelp =
    R"(usage: casckit install <folder> [options]
       casckit install --dry-run [options]
       casckit install <folder> --client-files-only [options]

Download StarCraft II from Blizzard's content servers into a new or empty
folder: the program files, and the game data that the client needs to start
offline. If it is interrupted, run it again with the same folder: it goes on
with the same build and languages, and downloads only what is missing.

  --dry-run               print what an install needs, and write nothing
  --client-files-only     write only the program files (Versions and Support64).
                          The folder must be new, empty, or from an earlier run
                          with this option; the game data cannot be added later
  --no-verify             do not read all game data again at the end
  --servers <s>           where the client itself may download missing game data:
                          offline (nowhere, the default) or blizzard
  --text-locale <l>       language of texts, such as enUS (default: enUS)
  --asset-locale <l>      language of voices (default: enUS)
  --build <n>             this build; it must be live or pinned
  --cdn-region <r>        content servers to use: us, eu, kr, tw, cn (default: us)
  --help                  print this text

exit codes: 0 ok, 2 usage, 3 server not reachable, 4 build not usable,
            5 folder not usable or not enough space, 6 game data damaged,
            7 game data not checked in full
)";

constexpr std::array<std::string_view, 12> kLocales = {"deDE", "enUS", "esES", "esMX",
                                                       "frFR", "itIT", "koKR", "plPL",
                                                       "ptBR", "ruRU", "zhCN", "zhTW"};

// --- What an install needs ----------------------------------------------------

struct Needed {
    std::size_t gameFiles = 0; ///< That the client checks before it starts offline.
    std::size_t packages = 0;
    std::uint64_t gameBytes = 0; ///< Of these files, as they are stored.
    /// All blobs of the store: these files, the ones the client reads without a check, and the
    /// build's manifests.
    WantedBlobs store;
    std::vector<ClientFile> programs;
};

std::uint64_t totalSize(const WantedBlobs& blobs) {
    std::uint64_t bytes = 0;
    for (const auto& [key, size] : blobs)
        bytes += size;
    return bytes;
}

std::uint64_t totalSize(const std::vector<ClientFile>& list) {
    std::uint64_t bytes = 0;
    for (const ClientFile& file : list)
        bytes += file.size;
    return bytes;
}

std::expected<Needed, ResolveError> findNeeded(BuildFiles& files, const ResolvedBuild& build,
                                               const Locales& locales) {
    const auto root = files.fetchManifest(build.buildText, "root");
    if (!root)
        return std::unexpected(root.error());
    const auto catalog = casc::MndxCatalog::open(*root, files.encodingBlob());
    if (!catalog)
        return unusable("the root manifest has an unknown format");
    const auto game = selectRequired(catalog->packages(), catalog->records(), locales);
    if (!game)
        return unusable(game.error());

    Needed needed;
    needed.gameFiles = game->files.size();
    needed.packages = game->packages;
    for (const RequiredFile& file : game->files)
        needed.store.emplace(file.eKey, files.encodedSize(file.eKey));
    needed.gameBytes = totalSize(needed.store);
    for (const RequiredFile& file : game->unchecked)
        needed.store.emplace(file.eKey, files.encodedSize(file.eKey));
    auto manifests = files.configBlobs(build.buildText);
    if (!manifests)
        return std::unexpected(manifests.error());
    needed.store.merge(*manifests);

    auto programs = fetchClientFileList(files, build.buildText);
    if (!programs)
        return std::unexpected(programs.error());
    needed.programs = std::move(*programs);
    return needed;
}

void printNeeded(const Needed& needed, const Locales& locales, std::ostream& out) {
    out << "locales       " << locales.text << " texts, " << locales.assets << " voices\n"
        << "game data     " << needed.gameFiles << " files of " << needed.packages
        << " packages, " << megabytes(needed.gameBytes) << "\n"
        << "programs      " << needed.programs.size() << " files, "
        << megabytes(totalSize(needed.programs)) << std::endl;
}

std::expected<void, ResolveError> dryRun(BuildFiles& files, const ResolvedBuild& build,
                                         const Locales& locales, std::ostream& out) {
    const auto needed = findNeeded(files, build, locales);
    if (!needed)
        return std::unexpected(needed.error());
    const auto programs = blobsOf(files, needed->programs);
    if (!programs)
        return std::unexpected(programs.error());
    printNeeded(*needed, locales, out);
    out << "to download   "
        << megabytes(files.plan(needed->store).bytes + files.plan(*programs).bytes) << "\n";
    return {};
}

// --- The program files --------------------------------------------------------

/// Why @p folder cannot take the program files, or an empty string. Another install is refused:
/// it always has files besides these two folders.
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
        if (name != u8"Versions" && name != u8"Support64")
            return "it has other files, such as '" + std::string(name.begin(), name.end()) +
                   "'; choose a new or empty folder";
    }
    return error ? "cannot read the folder: " + error.message() : "";
}

/// Download the files of @p list that @p folder does not have.
std::expected<void, ResolveError> installClientFiles(HttpClient& http, const BuildFiles& files,
                                                     std::vector<ClientFile> list,
                                                     const fs::path& folder, std::ostream& out) {
    const std::size_t total = list.size();
    std::erase_if(list, [&](const ClientFile& file) { return hasClientFile(folder, file); });
    const auto wanted = blobsOf(files, list);
    if (!wanted)
        return std::unexpected(wanted.error());
    const BlobPlan plan = files.plan(*wanted);
    out << "programs      " << total << " files, " << total - list.size()
        << " there already, " << megabytes(plan.bytes) << " to download" << std::endl;

    std::multimap<Key, const ClientFile*> filesOf;
    for (const ClientFile& file : list)
        filesOf.emplace(files.blobOf(file.path, file.cKey)->first, &file);
    return fetchBlobs(
        http, plan, "program files",
        [&](const Key& eKey, std::span<const std::uint8_t> blob) -> std::optional<ResolveError> {
            const auto [first, last] = filesOf.equal_range(eKey);
            for (auto it = first; it != last; ++it) {
                const ClientFile& file = *it->second;
                const auto content = decodeBlob(file.path, file.cKey, blob);
                if (!content)
                    return content.error();
                const std::string problem = writeClientFile(folder, file, *content);
                if (!problem.empty())
                    return ResolveError{ExitFolder, problem};
            }
            return std::nullopt;
        });
}

// --- The whole client ---------------------------------------------------------

/// To leave free besides what is written.
constexpr std::uint64_t kSpareSpace = 1 << 30;

std::unexpected<ResolveError> badFolder(std::string message) {
    return std::unexpected(ResolveError{ExitFolder, std::move(message)});
}

std::string utf8(const fs::path& path) {
    const std::u8string text = path.u8string();
    return {text.begin(), text.end()};
}

std::span<const std::uint8_t> bytesOf(const std::string& text) {
    return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}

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
        (options.textLocaleGiven && options.locales.text != marker->textLocale) ||
        (options.assetLocaleGiven && options.locales.assets != marker->assetLocale))
        return badFolder("it has an unfinished install of build " + std::to_string(marker->build) +
                         " with " + marker->textLocale + " texts and " + marker->assetLocale +
                         " voices, which cannot be changed; choose another folder, or leave out "
                         "the options that differ");
    return std::move(*marker);
}

/// Open the store of a run that did not finish. All of its data is read.
std::expected<casc::RawStoreWriter, ResolveError> resumeStore(const fs::path& folder) {
    casc::RawResumeError why = casc::RawResumeError::None;
    auto writer = casc::RawStoreWriter::resume(utf8(folder), {}, casc::RawResumeDamage::Refuse,
                                               &why);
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
        return badFolder("its SC2Data folder is not what an earlier run left; choose another "
                         "folder");
    }
}

/// Make @p folder a new store with its marker.
std::expected<casc::RawStoreWriter, ResolveError> createStore(const fs::path& folder,
                                                              const InstallMarker& marker) {
    if (const std::string problem = clearLeftovers(folder); !problem.empty())
        return badFolder(problem);
    auto writer = casc::RawStoreWriter::create(utf8(folder));
    if (!writer)
        return badFolder("cannot create the game data folder in it");
    if (const std::string problem = writeMarker(folder, marker); !problem.empty())
        return badFolder(problem);
    return std::move(*writer);
}

/// Everything of a build that is not a blob of the content network's archives.
struct StoreFiles {
    std::vector<RawFile> patchIndexes;
    std::optional<RawFile> patchManifest;
};

/// Download what @p writer lacks and complete the store.
std::expected<void, ResolveError> fillStore(HttpClient& http, const BuildFiles& files,
                                            const ResolvedBuild& build, const Needed& needed,
                                            const StoreFiles& others, const InstallMarker& marker,
                                            casc::RawStoreWriter& writer,
                                            const InstallOptions& options, bool progress,
                                            std::ostream& out, std::ostream& err) {
    const auto failed = [&](const std::string& what) {
        return ResolveError{ExitFolder, "cannot write " + what + ": " + writer.detail()};
    };
    // Already here, and one of the largest.
    if (const auto eKey = keyFromHex(build.buildText.words("encoding")[1]);
        !writer.hasBlob(*eKey) && !writer.addBlob(*eKey, files.encodingBlob()))
        return std::unexpected(failed("the encoding table"));

    WantedBlobs missing = needed.store;
    std::erase_if(missing, [&](const auto& blob) { return writer.hasBlob(blob.first); });
    const std::uint64_t total = totalSize(missing);
    out << "game data     " << needed.store.size() - missing.size() << " of "
        << needed.store.size() << " files there, " << megabytes(total) << " to download"
        << std::endl;
    {
        ProgressLine line("downloaded", progress ? &err : nullptr);
        std::uint64_t done = 0;
        const auto fetched = fetchBlobs(
            http, files.plan(missing), "game data",
            [&](const Key& eKey,
                std::span<const std::uint8_t> blob) -> std::optional<ResolveError> {
                if (!writer.addBlob(eKey, blob))
                    return failed("the game data");
                line.update(done += blob.size(), total);
                return std::nullopt;
            });
        if (!fetched)
            return fetched;
    }
    if (others.patchManifest) {
        const auto eKey = keyFromHex(others.patchManifest->key);
        if (!writer.hasBlob(*eKey) && !writer.addRawBlob(*eKey, others.patchManifest->bytes))
            return std::unexpected(failed("the patch manifest"));
    }

    const auto programs = installClientFiles(http, files, needed.programs, options.folder, out);
    if (!programs)
        return programs;
    for (const ClientFile& file : needed.programs)
        if (!hasClientFile(options.folder, file))
            return badFolder(file.path + " is not on the disk as it was written");

    for (const auto& [key, config] : {std::pair(build.buildConfig, build.buildText.text()),
                                      std::pair(build.cdnConfig, build.cdnText.text())})
        if (!writer.addConfig(key, bytesOf(config)))
            return std::unexpected(failed("config " + key));
    for (const std::vector<RawFile>* const list : {&files.indexFiles(), &others.patchIndexes})
        for (const RawFile& index : *list)
            if (!writer.addArchiveIndex(index.key, index.bytes))
                return std::unexpected(failed("index " + index.key));
    const BuildInfoServers servers =
        options.blizzardServers
            ? BuildInfoServers{build.cdn.clientHosts, build.cdn.clientServers}
            : offlineServers();
    if (!writer.finish(bytesOf(buildInfoText(marker, build.cdn.path, servers))))
        return std::unexpected(failed("the store's index"));
    return {};
}

std::expected<void, ResolveError> installAll(HttpClient& http, const InstallOptions& options,
                                             const std::vector<PinList>& pins,
                                             const InstallEnvironment& environment,
                                             std::ostream& out, std::ostream& err) {
    auto marker = findMarker(options);
    if (!marker)
        return std::unexpected(marker.error());
    const bool resuming = marker->has_value();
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
    out << "build         " << build->version
        << (resuming      ? " (of the unfinished install)"
            : build->live ? " (live)"
                          : " (pinned)")
        << std::endl;
    if (!resuming)
        *marker = InstallMarker{build->build,       build->version,       build->buildConfig,
                                build->cdnConfig, options.locales.text, options.locales.assets};
    const Locales locales{(*marker)->textLocale, (*marker)->assetLocale};

    auto files = BuildFiles::open(http, *build);
    if (!files)
        return std::unexpected(files.error());
    const auto needed = findNeeded(*files, *build, locales);
    if (!needed)
        return std::unexpected(needed.error());
    StoreFiles others;
    auto patchIndexes = files->fetchPatchIndexes(build->cdnText);
    if (!patchIndexes)
        return std::unexpected(patchIndexes.error());
    others.patchIndexes = std::move(*patchIndexes);
    auto patchManifest = files->fetchPatchManifest(build->buildText);
    if (!patchManifest)
        return std::unexpected(patchManifest.error());
    others.patchManifest = std::move(*patchManifest);
    printNeeded(*needed, locales, out);

    std::uint64_t space = kSpareSpace + totalSize(needed->programs);
    for (const std::vector<RawFile>* const list :
         {&files->indexFiles(), &std::as_const(others.patchIndexes)})
        for (const RawFile& index : *list)
            space += index.bytes.size();
    const auto checkSpace = [&](std::uint64_t blobs) {
        return spaceProblem(options.folder, space + blobs, environment.space);
    };
    if (!resuming)
        if (const std::string problem = checkSpace(totalSize(needed->store)); !problem.empty())
            return badFolder(problem);
    if (resuming)
        out << "reading what the earlier run downloaded" << std::endl;
    auto writer = resuming ? resumeStore(options.folder) : createStore(options.folder, **marker);
    if (!writer)
        return std::unexpected(writer.error());
    if (resuming) {
        std::uint64_t missing = 0;
        for (const auto& [key, size] : needed->store)
            missing += writer->hasBlob(key) ? 0 : size;
        if (const std::string problem = checkSpace(missing); !problem.empty())
            return badFolder(problem);
    }

    auto filled = fillStore(http, *files, *build, *needed, others, **marker, *writer, options,
                            environment.progress, out, err);
    if (!filled)
        filled.error().message += "\nWhat was downloaded is kept. Run the same command again to "
                                  "go on";
    return filled;
}

int runInstallAll(HttpClient& http, const InstallOptions& options,
                  const std::vector<PinList>& pins, const InstallEnvironment& environment,
                  std::ostream& out, std::ostream& err) {
    if (const auto done = installAll(http, options, pins, environment, out, err); !done) {
        err << "casckit: ";
        if (done.error().code == ExitFolder || done.error().code == ExitDamaged)
            err << options.folder << ": ";
        err << done.error().message << "\n";
        return done.error().code;
    }
    if (options.verify) {
        out << "reading all game data again to check it" << std::endl;
        const ExitCode code = verifyFolder(options.folder, false, environment.progress, out, err);
        if (code != ExitOk) {
            err << "casckit: " << options.folder
                << (code == ExitNotChecked
                        ? ": some game data could not be read; run 'casckit verify' on it\n"
                        : ": the install is damaged and cannot be repaired; nothing was deleted. "
                          "Install into another folder, and check the disk\n");
            return code;
        }
    }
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
        const auto build = resolveBuild(http, options->build, pins);
        if (!build)
            return std::unexpected(build.error());
        if (!build->reason.empty())
            err << "casckit: using a pinned build: " << build->reason << "\n";
        out << "build         " << build->version << (build->live ? " (live)" : " (pinned)")
            << std::endl;
        auto files = BuildFiles::open(http, *build);
        if (!files)
            return std::unexpected(files.error());
        if (options->dryRun)
            return dryRun(*files, *build, options->locales, out);
        auto list = fetchClientFileList(*files, build->buildText);
        if (!list)
            return std::unexpected(list.error());
        return installClientFiles(http, *files, std::move(*list), options->folder, out);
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
