// SPDX-License-Identifier: BSD-3-Clause
#include "install.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
#include <ostream>
#include <span>
#include <system_error>
#include <utility>

#include <whiteout/storages/casc/blte_decoder.h>
#include <whiteout/storages/casc/encoding_editor.h>
#include <whiteout/storages/casc/manifests.h>
#include <whiteout/storages/casc/mndx_catalog.h>

#include "archive_index.h"
#include "blob_check.h"
#include "client_files.h"
#include "md5.h"
#include "ngdp_text.h"

namespace casckit {
namespace {

namespace fs = std::filesystem;
namespace casc = whiteout::storages::casc;

constexpr std::string_view kHelp =
    R"(usage: casckit install --dry-run [options]
       casckit install <folder> --client-files-only [options]

Download StarCraft II from Blizzard's content servers. Writing the game data is
not available yet, so one of the two modes is needed.

  --dry-run               print what an install needs, and write nothing
  --client-files-only     write the program files (Versions and Support64). The
                          folder must be new, empty, or from an earlier run
  --text-locale <l>       language of texts, such as enUS (default: enUS)
  --asset-locale <l>      language of voices (default: enUS)
  --build <n>             this build; it must be live or pinned
  --cdn-region <r>        content servers to use: us, eu, kr, tw, cn (default: us)
  --help                  print this text

exit codes: 0 ok, 2 usage, 3 server not reachable, 4 build not usable,
            5 folder not usable
)";

constexpr std::array<std::string_view, 12> kLocales = {"deDE", "enUS", "esES", "esMX",
                                                       "frFR", "itIT", "koKR", "plPL",
                                                       "ptBR", "ruRU", "zhCN", "zhTW"};

std::unexpected<ResolveError> unusable(std::string message) {
    return std::unexpected(ResolveError{ExitBuildNotUsable, std::move(message)});
}

std::string megabytes(std::uint64_t bytes) {
    std::array<char, 32> text{};
    std::snprintf(text.data(), text.size(), "%.1f MB", static_cast<double>(bytes) / 1e6);
    return text.data();
}

// --- Downloading blobs ------------------------------------------------------

/// Where the build's blobs are.
struct Indexes {
    std::vector<std::string> archiveKeys;
    std::vector<std::vector<IndexEntry>> archives;
    std::vector<IndexEntry> looseFiles;
};

std::expected<Indexes, ResolveError> fetchIndexes(HttpClient& http, const Cdn& cdn,
                                                  const ConfigText& cdnConfig) {
    std::vector<std::string> keys;
    for (const std::string_view field : {"archives", "file-index"})
        for (const std::string_view key : cdnConfig.words(field)) {
            if (!isHexKey(key))
                return unusable("the CDN config has no usable '" + std::string(field) + "'");
            keys.emplace_back(key);
        }
    std::vector<Download> downloads;
    for (const std::string& key : keys)
        downloads.push_back({cdnUrls(cdn, "data", key, ".index"), {}});
    std::vector<std::vector<IndexEntry>> parsed(keys.size());
    const auto done = http.getAll(
        downloads,
        [&](std::size_t i, const Body& body) {
            auto entries = parseIndex(*keyFromHex(keys[i]), body);
            if (!entries)
                return false;
            parsed[i] = std::move(*entries);
            return true;
        },
        [](std::size_t, const Body&) { return true; });
    if (!done)
        return std::unexpected(toError("archive index", done.error()));

    Indexes result;
    const std::size_t archives = cdnConfig.words("archives").size();
    for (std::size_t i = archives; i < parsed.size(); ++i)
        result.looseFiles.insert(result.looseFiles.end(), parsed[i].begin(), parsed[i].end());
    parsed.resize(archives);
    keys.resize(archives);
    result.archives = std::move(parsed);
    result.archiveKeys = std::move(keys);
    return result;
}

/// EKeys with the encoded sizes, or 0 where the size is not known.
using WantedBlobs = std::map<Key, std::uint64_t>;

struct BlobPlan {
    std::vector<Download> downloads;
    /// For each download, the blobs in it. Offsets count from the start of the download. The only
    /// blob of a download without a range has all of it, and its size is not set.
    std::vector<std::vector<IndexEntry>> blobs;
    std::uint64_t bytes = 0; ///< To download, as far as the sizes are known.
};

BlobPlan planBlobs(const Cdn& cdn, const Indexes& indexes, const WantedBlobs& wanted) {
    std::vector<Key> keys;
    for (const auto& [key, size] : wanted)
        keys.push_back(key);
    Located located = locate(std::move(keys), indexes.archives, indexes.looseFiles);
    for (const Key& key : located.unlisted)
        located.loose.push_back({key, static_cast<std::uint32_t>(wanted.at(key)), 0});

    BlobPlan plan;
    for (ArchiveRange& range : mergeRanges(std::move(located.archived))) {
        plan.downloads.push_back({cdnUrls(cdn, "data", indexes.archiveKeys[range.archive]),
                                  ByteRange{range.start, range.end}});
        plan.bytes += range.end - range.start;
        for (IndexEntry& blob : range.blobs)
            blob.offset -= static_cast<std::uint32_t>(range.start);
        plan.blobs.push_back(std::move(range.blobs));
    }
    for (const IndexEntry& blob : located.loose) {
        std::optional<ByteRange> range;
        if (blob.size > 0)
            range = {0, blob.size};
        plan.downloads.push_back({cdnUrls(cdn, "data", toHex(blob.eKey)), range});
        plan.bytes += blob.size;
        plan.blobs.push_back({blob});
    }
    return plan;
}

/// Download the blobs of @p plan. Each is checked against its key and then given to @p use, one
/// call at a time. @p use returns an error to stop with, if any.
std::expected<void, ResolveError> fetchBlobs(
    HttpClient& http, const BlobPlan& plan, const std::string& what,
    const std::function<std::optional<ResolveError>(const Key&, std::span<const std::uint8_t>)>&
        use) {
    const auto bytesOf = [&](std::size_t i, const IndexEntry& blob, const Body& body) {
        const std::span<const std::uint8_t> all(body);
        return plan.downloads[i].range ? all.subspan(blob.offset, blob.size) : all;
    };
    std::optional<ResolveError> stopped;
    const auto done = http.getAll(
        plan.downloads,
        [&](std::size_t i, const Body& body) {
            return std::ranges::all_of(plan.blobs[i], [&](const IndexEntry& blob) {
                return blobDefect(blob.eKey, bytesOf(i, blob, body)).empty();
            });
        },
        [&](std::size_t i, const Body& body) {
            for (const IndexEntry& blob : plan.blobs[i])
                if (!stopped)
                    stopped = use(blob.eKey, bytesOf(i, blob, body));
            return !stopped;
        });
    if (!done)
        return std::unexpected(toError(what, done.error()));
    if (stopped)
        return std::unexpected(std::move(*stopped));
    return {};
}

/// The content of a blob, if it is the file named @p cKey.
std::expected<Body, ResolveError> decode(const std::string& what, const Key& cKey,
                                         std::span<const std::uint8_t> blob) {
    casc::BlteRefusal refusal;
    auto content = casc::decodeBlte(blob, &refusal);
    if (!content)
        return unusable(what + ": " +
                        (refusal.reason == casc::BlteRefusal::Reason::Encrypted
                             ? "it is encrypted"
                             : "its data cannot be decoded"));
    if (md5(*content) != cKey)
        return unusable(what + ": the content does not match its key");
    return std::move(*content);
}

// --- The build's manifests ---------------------------------------------------

/// Downloads and decodes files of a build by their CKeys.
class BuildFiles {
public:
    static std::expected<BuildFiles, ResolveError> open(HttpClient& http,
                                                        const ResolvedBuild& build) {
        const auto keys = build.buildText.words("encoding");
        const auto cKey = keys.empty() ? std::nullopt : keyFromHex(keys.front());
        const auto eKey = keys.size() < 2 ? std::nullopt : keyFromHex(keys[1]);
        if (!cKey || !eKey)
            return unusable("the build config has no usable 'encoding'");

        // The size lets a large file be fetched in pieces if no index lists it.
        std::uint64_t size = 0;
        if (const auto sizes = build.buildText.words("encoding-size"); sizes.size() == 2)
            std::from_chars(sizes[1].data(), sizes[1].data() + sizes[1].size(), size);

        auto indexes = fetchIndexes(http, build.cdn, build.cdnText);
        if (!indexes)
            return std::unexpected(indexes.error());
        Body blob;
        const auto done =
            fetchBlobs(http, planBlobs(build.cdn, *indexes, {{*eKey, size}}), "encoding table",
                       [&](const Key&, std::span<const std::uint8_t> bytes) {
                           blob.assign(bytes.begin(), bytes.end());
                           return std::optional<ResolveError>{};
                       });
        if (!done)
            return std::unexpected(done.error());
        const auto content = decode("encoding table", *cKey, blob);
        if (!content)
            return std::unexpected(content.error());
        auto table = casc::EncodingEditor::open(*content);
        if (!table)
            return unusable("the encoding table has an unknown format");
        return BuildFiles(http, build.cdn, std::move(*indexes), std::move(blob),
                          std::move(*table));
    }

    /// The encoding table as downloaded.
    std::span<const std::uint8_t> encodingBlob() const {
        return encodingBlob_;
    }

    BlobPlan plan(const WantedBlobs& wanted) const {
        return planBlobs(*cdn_, indexes_, wanted);
    }

    /// The first of a file's blobs, which is the one the client uses.
    std::expected<WantedBlobs::value_type, ResolveError> blobOf(const std::string& what,
                                                                const Key& cKey) const {
        const auto file = encoding_.findFile(cKey);
        if (!file || file->blobs.empty())
            return unusable("the encoding table lacks " + what);
        return WantedBlobs::value_type{file->blobs.front().eKey, file->blobs.front().encodedSize};
    }

    std::uint64_t encodedSize(const Key& eKey) const {
        const auto blob = encoding_.findBlob(eKey);
        return blob ? blob->encodedSize : 0;
    }

    /// The file whose CKey is the first word of @p field in the build config.
    std::expected<Body, ResolveError> fetchManifest(const ConfigText& buildConfig,
                                                    const std::string& field) {
        const auto words = buildConfig.words(field);
        const auto cKey = words.empty() ? std::nullopt : keyFromHex(words.front());
        if (!cKey)
            return unusable("the build config has no usable '" + field + "'");
        const auto wanted = blobOf("the " + field + " manifest", *cKey);
        if (!wanted)
            return std::unexpected(wanted.error());
        std::expected<Body, ResolveError> content;
        const auto done =
            fetchBlobs(*http_, plan({*wanted}), field + " manifest",
                       [&](const Key&, std::span<const std::uint8_t> blob) {
                           content = decode(field + " manifest", *cKey, blob);
                           return std::optional<ResolveError>{};
                       });
        if (!done)
            return std::unexpected(done.error());
        return content;
    }

private:
    BuildFiles(HttpClient& http, const Cdn& cdn, Indexes indexes, Body encodingBlob,
               casc::EncodingEditor encoding)
        : http_(&http), cdn_(&cdn), indexes_(std::move(indexes)),
          encodingBlob_(std::move(encodingBlob)), encoding_(std::move(encoding)) {}

    HttpClient* http_;
    const Cdn* cdn_;
    Indexes indexes_;
    Body encodingBlob_;
    casc::EncodingEditor encoding_;
};

std::expected<std::vector<ClientFile>, ResolveError> fetchClientFileList(
    BuildFiles& files, const ConfigText& buildConfig) {
    const auto content = files.fetchManifest(buildConfig, "install");
    if (!content)
        return std::unexpected(content.error());
    const auto manifest = casc::InstallManifest::open(*content);
    if (!manifest)
        return unusable("the install manifest has an unknown format");
    auto list = selectClientFiles(*manifest);
    if (!list)
        return unusable(list.error());
    return std::move(*list);
}

std::expected<WantedBlobs, ResolveError> blobsOf(const BuildFiles& files,
                                                 const std::vector<ClientFile>& list) {
    WantedBlobs wanted;
    for (const ClientFile& file : list) {
        const auto blob = files.blobOf(file.path, file.cKey);
        if (!blob)
            return std::unexpected(blob.error());
        wanted.insert(*blob);
    }
    return wanted;
}

// --- The two modes -----------------------------------------------------------

std::expected<void, ResolveError> dryRun(BuildFiles& files, const ResolvedBuild& build,
                                         const Locales& locales, std::ostream& out) {
    const auto root = files.fetchManifest(build.buildText, "root");
    if (!root)
        return std::unexpected(root.error());
    const auto catalog = casc::MndxCatalog::open(*root, files.encodingBlob());
    if (!catalog)
        return unusable("the root manifest has an unknown format");
    const auto game = selectRequired(catalog->packages(), catalog->records(), locales);
    if (!game)
        return unusable(game.error());
    WantedBlobs wanted;
    std::uint64_t gameBytes = 0;
    for (const RequiredFile& file : game->files) {
        const auto [blob, isNew] = wanted.emplace(file.eKey, files.encodedSize(file.eKey));
        if (isNew)
            gameBytes += blob->second;
    }

    const auto clientFiles = fetchClientFileList(files, build.buildText);
    if (!clientFiles)
        return std::unexpected(clientFiles.error());
    const auto clientBlobs = blobsOf(files, *clientFiles);
    if (!clientBlobs)
        return std::unexpected(clientBlobs.error());
    std::uint64_t clientBytes = 0;
    for (const ClientFile& file : *clientFiles)
        clientBytes += file.size;

    const BlobPlan gamePlan = files.plan(wanted);
    const BlobPlan clientPlan = files.plan(*clientBlobs);
    out << "locales       " << locales.text << " texts, " << locales.assets << " voices\n"
        << "game data     " << game->files.size() << " files of " << game->packages
        << " packages, " << megabytes(gameBytes) << "\n"
        << "programs      " << clientFiles->size() << " files, " << megabytes(clientBytes) << "\n"
        << "to download   " << megabytes(gamePlan.bytes + clientPlan.bytes) << "\n";
    return {};
}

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

std::expected<void, ResolveError> installClientFiles(HttpClient& http, BuildFiles& files,
                                                     const ResolvedBuild& build,
                                                     const fs::path& folder, std::ostream& out) {
    auto list = fetchClientFileList(files, build.buildText);
    if (!list)
        return std::unexpected(list.error());
    const std::size_t total = list->size();
    std::erase_if(*list, [&](const ClientFile& file) { return hasClientFile(folder, file); });
    const auto wanted = blobsOf(files, *list);
    if (!wanted)
        return std::unexpected(wanted.error());
    const BlobPlan plan = files.plan(*wanted);
    out << "programs      " << total << " files, " << total - list->size()
        << " there already, " << megabytes(plan.bytes) << " to download" << std::endl;

    std::multimap<Key, const ClientFile*> filesOf;
    for (const ClientFile& file : *list)
        filesOf.emplace(files.blobOf(file.path, file.cKey)->first, &file);
    return fetchBlobs(
        http, plan, "program files",
        [&](const Key& eKey, std::span<const std::uint8_t> blob) -> std::optional<ResolveError> {
            const auto [first, last] = filesOf.equal_range(eKey);
            for (auto it = first; it != last; ++it) {
                const ClientFile& file = *it->second;
                const auto content = decode(file.path, file.cKey, blob);
                if (!content)
                    return content.error();
                const std::string problem = writeClientFile(folder, file, *content);
                if (!problem.empty())
                    return ResolveError{ExitFolder, problem};
            }
            return std::nullopt;
        });
}

} // namespace

std::expected<InstallOptions, std::string> parseInstallArgs(
    const std::vector<std::string_view>& args) {
    InstallOptions options;
    std::vector<std::string_view> forResolve;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string name(args[i]);
        if (name == "--dry-run") {
            options.dryRun = true;
        } else if (name == "--client-files-only") {
            options.clientFilesOnly = true;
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
            (name == "--text-locale" ? options.locales.text : options.locales.assets) = args[i];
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
    if (!options.dryRun && !options.clientFilesOnly)
        return std::unexpected("writing the game data is not available yet; "
                               "use --dry-run or --client-files-only");
    if (options.clientFilesOnly && options.folder.empty())
        return std::unexpected("which folder?");
    return options;
}

int runInstall(const std::vector<std::string_view>& args, HttpClient& http,
               const std::vector<PinList>& pins, std::ostream& out, std::ostream& err) {
    const auto options = parseInstallArgs(args);
    if (!options) {
        err << "casckit: " << options.error() << "\nTry 'casckit install --help'.\n";
        return ExitUsage;
    }
    if (options->help) {
        out << kHelp;
        return ExitOk;
    }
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
        return options->dryRun
                   ? dryRun(*files, *build, options->locales, out)
                   : installClientFiles(http, *files, *build, options->folder, out);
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
