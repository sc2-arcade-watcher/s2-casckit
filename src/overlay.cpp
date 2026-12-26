// SPDX-License-Identifier: BSD-3-Clause
//
// The client finds a file through three tables: the build config names the root and the encoding
// table, the root gives a path its CKey, and the encoding table gives a CKey its EKey. An overlay
// is a copy of all three with the user's files in them, next to Blizzard's in the same store.
// .build.info says which build config the client uses.
#include "overlay.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <ostream>
#include <set>
#include <span>
#include <system_error>
#include <utility>

#include <whiteout/storages/casc/blte_encoder.h>
#include <whiteout/storages/casc/encoding_editor.h>
#include <whiteout/storages/casc/mndx_builder.h>
#include <whiteout/storages/casc/mndx_catalog.h>

#include "build_files.h"
#include "folder_lock.h"
#include "install_folder.h"
#include "ngdp_text.h"
#include "output.h"
#include "resolve.h"
#include "store_read.h"

namespace casckit {
namespace {

namespace fs = std::filesystem;
namespace casc = whiteout::storages::casc;

constexpr std::string_view kHelp = R"(usage: casckit overlay <install> <files> [--dry-run]
       casckit overlay <install> --remove

Add files to the game data of an install that casckit made, or replace files of
the game. Close the game first.

<files> is a folder in which each file has its path in the game, such as
  mods/liberty.sc2mod/base.sc2data/GameData/UnitData.xml
A file that the game has is replaced, every other file is added. New files must
be inside a mod, as a folder: packed .SC2Mod files have to be unpacked. A new
mod is loaded by maps and mods that depend on it.

Each run starts from Blizzard's files, so it takes the place of the overlay of
an earlier run. The files are copied; <files> is not needed afterwards.

An install with an overlay works only offline: Blizzard's servers end the
session just after the login.

  --remove     go back to Blizzard's files
  --dry-run    show what would be added and replaced, and write nothing
  --help       print this text

exit codes: 0 ok, 2 usage, 4 a file cannot be used, 5 folder not usable or not
            enough space, 6 game data damaged
)";

std::unexpected<ResolveError> badFile(const std::string& path, const std::string& problem) {
    return unusable(path + ": " + problem);
}

/// How the client compares paths: without case, and '\' is '/'.
std::string lookupForm(std::string text) {
    for (char& c : text)
        c = c == '\\' ? '/' : c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    return text;
}

struct UserFile {
    std::string path; ///< In the game, as the user wrote it, with '/'.
    fs::path source;
};

/// All files below @p folder by the lookup form of their paths.
std::expected<std::map<std::string, UserFile>, ResolveError> listFiles(const fs::path& folder) {
    std::map<std::string, UserFile> files;
    std::error_code error;
    fs::recursive_directory_iterator entry(folder, error);
    for (; !error && entry != fs::recursive_directory_iterator(); entry.increment(error)) {
        const std::string path = utf8(entry->path().lexically_relative(folder).generic_u8string());
        const fs::file_status link = entry->symlink_status(error);
        if (error)
            break;
        if (fs::is_directory(link))
            continue;
        std::error_code ignored;
        if (!fs::is_regular_file(entry->path(), ignored))
            return badFile(path, "it is not a file");
        const auto [other, isNew] = files.try_emplace(lookupForm(path), path, entry->path());
        if (!isNew)
            return badFile(path, "for the game this is the same path as " + other->second.path);
    }
    if (error)
        return unusable(utf8(folder) + ": " + error.message());
    if (files.empty())
        return unusable(utf8(folder) + ": it has no files");
    return files;
}

std::expected<Body, std::string> readWhole(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    Body bytes{std::istreambuf_iterator<char>(in), {}};
    if (!in.is_open() || in.bad())
        return std::unexpected("cannot read it");
    if (bytes.empty())
        return std::unexpected("it is empty, which the game's format does not allow");
    // One file of the store has to hold it, and the root has 32 bits for its size.
    if (bytes.size() > (std::size_t{1} << 30) - (std::size_t{1} << 20))
        return std::unexpected("it is too large");
    return bytes;
}

/// Blizzard's files that an overlay starts from.
struct Original {
    ConfigText config;
    casc::EncodingEditor encoding;
    casc::MndxCatalog root;
    std::string rootSpec; ///< How the root is encoded.
};

ResolveError damaged(const std::string& problem) {
    return {ExitDamaged, problem};
}

/// The first blob of a file, which is the one the client uses.
std::expected<casc::EncodingBlob, ResolveError> firstBlob(const casc::EncodingEditor& encoding,
                                                          const std::string& what,
                                                          const Key& cKey) {
    const auto file = encoding.findFile(cKey);
    if (!file || file->blobs.empty() ||
        file->blobs.front().eSpec == casc::EncodingEditor::kNoESpec)
        return unusable(what + " is not listed in the encoding table");
    return file->blobs.front();
}

std::expected<Body, ResolveError> readManifest(const StoreReader& store, const std::string& what,
                                               const Key& cKey, const Key& eKey) {
    const auto blob = store.read(eKey);
    if (!blob)
        return std::unexpected(damaged(what + ": " + blob.error()));
    return decodeBlob(what, cKey, *blob);
}

std::expected<Original, ResolveError> readOriginal(const fs::path& folder,
                                                   const StoreReader& store,
                                                   const std::string& buildConfig) {
    const fs::path path = folder / "SC2Data" / "config" / buildConfig.substr(0, 2) /
                          buildConfig.substr(2, 2) / buildConfig;
    const auto text = readWhole(path);
    if (!text || md5Hex(*text) != buildConfig)
        return std::unexpected(damaged("the build config " + buildConfig +
                                       " is missing or damaged"));
    ConfigText config = ConfigText::parse(std::string(text->begin(), text->end()));
    const auto keys = config.words("encoding");
    const auto rootKeys = config.words("root");
    const auto encodingCKey = keys.size() < 2 ? std::nullopt : keyFromHex(keys[0]);
    const auto encodingEKey = keys.size() < 2 ? std::nullopt : keyFromHex(keys[1]);
    const auto rootCKey = rootKeys.empty() ? std::nullopt : keyFromHex(rootKeys.front());
    if (!encodingCKey || !encodingEKey || !rootCKey)
        return unusable("the build config has an unknown format");

    const auto table = readManifest(store, "the encoding table", *encodingCKey, *encodingEKey);
    if (!table)
        return std::unexpected(table.error());
    auto encoding = casc::EncodingEditor::open(*table);
    if (!encoding)
        return unusable("the encoding table has an unknown format");
    const auto rootBlob = firstBlob(*encoding, "the root manifest", *rootCKey);
    if (!rootBlob)
        return std::unexpected(rootBlob.error());
    const auto root = readManifest(store, "the root manifest", *rootCKey, rootBlob->eKey);
    if (!root)
        return std::unexpected(root.error());
    auto catalog = casc::MndxCatalog::open(*root, {});
    if (!catalog)
        return unusable("the root manifest has an unknown format");
    std::string rootSpec = encoding->eSpec(rootBlob->eSpec);
    return Original{std::move(config), std::move(*encoding), std::move(*catalog),
                    std::move(rootSpec)};
}

/// The records of the game's files that @p files replaces.
std::map<std::string, std::vector<casc::MndxRecord>> findReplaced(
    const casc::MndxCatalog& root, const std::map<std::string, UserFile>& files) {
    std::map<std::string, std::vector<casc::MndxRecord>> found;
    for (casc::MndxRecord& record : root.records()) {
        std::string path = lookupForm(record.path);
        if (files.contains(path))
            found[std::move(path)].push_back(std::move(record));
    }
    return found;
}

struct Blob {
    Key eKey{};
    Body bytes;
};

/// All that an overlay adds to the store.
struct NewFiles {
    std::vector<Blob> blobs;
    std::string config;
    std::vector<std::string> mods; ///< Mods that the game does not have.
};

/// Encodes new contents and lists them in the encoding table.
class Encoder {
public:
    /// @p plainSpec is an encoding that fits all contents.
    Encoder(casc::EncodingEditor& encoding, const StoreReader& store, std::string plainSpec)
        : encoding_(encoding), store_(store), plainSpec_(std::move(plainSpec)) {}

    /// Encode @p content as @p spec, if that is not empty and possible. Many files of the game have
    /// an encoding that was made for their size, or that the library cannot write.
    /// @return An empty string, or why @p content cannot be used.
    std::string add(const Key& cKey, const Body& content, std::string spec = "") {
        if (const auto known = encoding_.findFile(cKey)) {
            if (known->blobs.empty() || (!added_.contains(cKey) &&
                                         !store_.has(known->blobs.front().eKey)))
                return "the game has a file with the same content that is not installed; change "
                       "the content a little";
            return {};
        }
        auto blob = spec.empty() ? std::nullopt : casc::encodeBlte(content, spec);
        if (!blob) {
            spec = plainSpec_;
            blob = casc::encodeBlte(content, spec);
        }
        const auto index = encoding_.findESpec(spec);
        if (!blob || !index)
            return "it cannot be encoded as '" + spec + "', like the root manifest";
        const casc::EncodingFile file{cKey, content.size(), {{blob->eKey, blob->data.size(),
                                                              *index}}};
        if (!encoding_.add({&file, 1}))
            return "it cannot be added to the encoding table";
        added_.insert(cKey);
        blobs_.push_back({blob->eKey, std::move(blob->data)});
        return {};
    }

    std::vector<Blob> takeBlobs() {
        return std::move(blobs_);
    }

private:
    casc::EncodingEditor& encoding_;
    const StoreReader& store_;
    std::string plainSpec_;
    std::set<Key> added_;
    std::vector<Blob> blobs_;
};

std::string whyRefused(const casc::MndxRefusal& refusal) {
    using Reason = casc::MndxRefusal::Reason;
    switch (refusal.reason) {
    case Reason::NameTooLong:
        return "its path is too long; the game allows 260 bytes";
    case Reason::CaseMismatch:
        return "the game has this path in other upper or lower case; write it the same way";
    default:
        return "it cannot be added to the root manifest";
    }
}

/// The mod that @p package is or is inside of: its path up to the first folder with an extension.
std::string modOf(const std::string& package) {
    return package.substr(0, package.find('/', package.find(".sc2")));
}

/// Make the overlay in memory. @p original is changed.
std::expected<NewFiles, ResolveError> makeOverlay(Original& original, const StoreReader& store,
                                                  const std::map<std::string, UserFile>& files,
                                                  std::ostream& out) {
    auto builder = casc::MndxBuilder::from(original.root);
    if (!builder)
        return unusable("the root manifest cannot be changed");
    std::set<std::string> knownMods;
    for (const std::string& package : original.root.packages())
        knownMods.insert(modOf(lookupForm(package)));

    const auto replaced = findReplaced(original.root, files);
    Encoder encoder(original.encoding, store, original.rootSpec);
    NewFiles result;
    for (const auto& [lookup, file] : files) {
        const auto content = readWhole(file.source);
        if (!content)
            return badFile(file.path, content.error());
        const Key cKey = md5(*content);
        const auto size = static_cast<std::uint32_t>(content->size());
        std::string spec;
        if (const auto records = replaced.find(lookup); records != replaced.end()) {
            // In the builds seen so far, all records of a path have the same encoding.
            const auto old =
                firstBlob(original.encoding, file.path, records->second.front().cKey);
            if (!old)
                return std::unexpected(old.error());
            spec = original.encoding.eSpec(old->eSpec);
            if (spec.contains("e:{"))
                return badFile(file.path, "the game's file is encrypted; replacing such files is "
                                          "not supported");
            if (builder->repoint(file.path, cKey, size) != records->second.size())
                return badFile(file.path, "it cannot be replaced in the root manifest");
            out << "replaced      " << file.path << "\n";
        } else {
            const std::string package = packageOf(file.path);
            if (package.empty())
                return badFile(file.path, "the game has no such file, and a new one must be inside "
                                          "a mod folder such as mods/my.sc2mod; packed mods have "
                                          "to be unpacked");
            casc::MndxRefusal refusal;
            if (!builder->add({package, file.path.substr(package.size() + 1), cKey, size, 0},
                              &refusal))
                return badFile(file.path, whyRefused(refusal));
            const std::string mod = modOf(lookupForm(package));
            if (knownMods.insert(mod).second)
                result.mods.push_back(file.path.substr(0, mod.size()));
            out << "added         " << file.path << "\n";
        }
        if (const std::string problem = encoder.add(cKey, *content, spec); !problem.empty())
            return badFile(file.path, problem);
    }

    const auto root = builder->build();
    if (!root)
        return unusable("the root manifest cannot be written");
    const Key rootKey = md5(*root);
    if (const std::string problem = encoder.add(rootKey, *root);
        !problem.empty())
        return unusable("the root manifest: " + problem);
    auto table = original.encoding.encode();
    if (!table || !original.encoding.validate())
        return unusable("the encoding table cannot be written");

    const bool changed =
        original.config.set("root", toHex(rootKey)) &&
        original.config.set("encoding", toHex(table->cKey) + " " + toHex(table->eKey)) &&
        original.config.set("encoding-size", std::to_string(table->decodedSize) + " " +
                                                 std::to_string(table->encodedSize));
    if (!changed)
        return unusable("the build config has an unknown format");
    result.config = original.config.text();
    result.blobs = encoder.takeBlobs();
    result.blobs.push_back({table->eKey, std::move(table->blob)});
    return result;
}

/// Add @p files to the store and let .build.info name the build config @p buildConfig.
std::expected<void, ResolveError> writeStore(const fs::path& folder,
                                             const InstalledBuild& installed,
                                             const std::string& buildConfig,
                                             const NewFiles& files) {
    auto writer = openStore(folder);
    if (!writer)
        return std::unexpected(writer.error());
    const auto failed = [&](const std::string& what) {
        return badFolder("cannot write " + what + ": " + writer->detail() +
                         "\nThe install is as it was before");
    };
    for (const Blob& blob : files.blobs)
        if (!writer->hasBlob(blob.eKey) && !writer->addBlob(blob.eKey, blob.bytes))
            return failed("the game data");
    if (!files.config.empty() &&
        !writer->addConfig(buildConfig, std::vector<std::uint8_t>(files.config.begin(),
                                                                  files.config.end())))
        return failed("the build config");
    InstallMarker build = installed.marker;
    build.buildConfig = buildConfig;
    build.cdnConfig = installed.cdnConfig;
    const std::string info = buildInfoText(build, installed.cdnPath, installed.servers);
    if (!writer->finish(std::vector<std::uint8_t>(info.begin(), info.end())))
        return failed("the store's index");
    return {};
}

/// Read what was written again.
std::expected<void, ResolveError> checkWritten(const fs::path& folder, const NewFiles& files) {
    const auto store = StoreReader::open(folder);
    if (!store)
        return std::unexpected(damaged(store.error()));
    for (const Blob& blob : files.blobs) {
        const auto bytes = store->read(blob.eKey);
        if (!bytes || *bytes != blob.bytes)
            return std::unexpected(damaged(
                "the overlay is not on the disk as it was written; check the disk. 'casckit "
                "overlay --remove' goes back to Blizzard's files"));
    }
    return {};
}

std::expected<void, ResolveError> overlay(const OverlayOptions& options,
                                          const InstallEnvironment& environment,
                                          std::ostream& out) {
    FolderLock lock;
    if (!options.dryRun) {
        auto taken = lockFolder(options.folder);
        if (!taken)
            return badFolder(taken.error());
        lock = std::move(*taken);
    }
    const auto installed = readInstalled(options.folder);
    if (!installed)
        return badFolder(installed.error());
    if (installed->version != installed->marker.version)
        return badFolder("its last update was stopped; run 'casckit update' on it first");
    out << "installed     " << installed->version
        << (hasOverlay(*installed) ? ", with an overlay" : "") << std::endl;

    if (options.remove) {
        if (hasOverlay(*installed))
            if (auto done = writeStore(options.folder, *installed, installed->marker.buildConfig,
                                       {});
                !done)
                return done;
        out << (hasOverlay(*installed) ? "removed" : "there is no overlay") << std::endl;
        return {};
    }

    const auto files = listFiles(options.files);
    if (!files)
        return std::unexpected(files.error());
    const auto store = StoreReader::open(options.folder);
    if (!store)
        return std::unexpected(damaged(store.error()));
    auto original = readOriginal(options.folder, *store, installed->marker.buildConfig);
    if (!original)
        return std::unexpected(original.error());
    const auto made = makeOverlay(*original, *store, *files, out);
    if (!made)
        return std::unexpected(made.error());

    std::uint64_t size = 0;
    for (const Blob& blob : made->blobs)
        size += store->has(blob.eKey) ? 0 : blob.bytes.size();
    out << "to write      " << megabytes(size) << std::endl;
    for (const std::string& mod : made->mods) {
        std::string dependency = "file:" + mod;
        std::ranges::replace(dependency, '/', '\\');
        out << "new mod       only maps and mods that depend on " << dependency << " load it\n";
    }
    if (options.dryRun)
        return {};

    if (const std::string problem =
            spaceProblem(options.folder, kSpareSpace + size, environment.space);
        !problem.empty())
        return badFolder(problem);
    const std::string key =
        md5Hex(std::vector<std::uint8_t>(made->config.begin(), made->config.end()));
    if (key != installed->buildConfig)
        if (auto done = writeStore(options.folder, *installed, key, *made); !done)
            return done;
    if (auto good = checkWritten(options.folder, *made); !good)
        return good;
    out << "done; this install now works only offline" << std::endl;
    return {};
}

} // namespace

std::string packageOf(std::string_view path) {
    std::size_t end = 0;
    for (std::size_t from = 0, slash = 0; (slash = path.find('/', from)) != path.npos;
         from = slash + 1) {
        const std::string name = lookupForm(std::string(path.substr(from, slash - from)));
        const std::size_t dot = name.rfind(".sc2");
        const std::string_view rest =
            dot == name.npos ? "" : std::string_view(name).substr(dot + 4);
        if (!rest.empty() && std::ranges::all_of(rest, [](char c) { return c >= 'a' && c <= 'z'; }))
            end = slash;
    }
    return std::string(path.substr(0, end));
}

std::expected<OverlayOptions, std::string> parseOverlayArgs(
    const std::vector<std::string_view>& args) {
    OverlayOptions options;
    for (const std::string_view arg : args) {
        const std::string name(arg);
        if (name == "--remove")
            options.remove = true;
        else if (name == "--dry-run")
            options.dryRun = true;
        else if (name == "--help" || name == "-h")
            options.help = true;
        else if (name.empty() || name.starts_with('-'))
            return std::unexpected("unknown argument '" + name + "'");
        else if (options.folder.empty())
            options.folder = name;
        else if (options.files.empty())
            options.files = name;
        else
            return std::unexpected("more than two folders given");
    }
    if (options.help)
        return options;
    if (options.folder.empty())
        return std::unexpected("which install folder?");
    if (options.remove && (options.dryRun || !options.files.empty()))
        return std::unexpected("--remove takes only the install folder");
    if (!options.remove && options.files.empty())
        return std::unexpected("which folder with files?");
    return options;
}

int runOverlay(const std::vector<std::string_view>& args, std::ostream& out, std::ostream& err,
               const InstallEnvironment& environment) {
    const auto options = parseOverlayArgs(args);
    if (!options) {
        err << "casckit: " << options.error() << "\nTry 'casckit overlay --help'.\n";
        return ExitUsage;
    }
    if (options->help) {
        out << kHelp;
        return ExitOk;
    }
    const auto done = overlay(*options, environment, out);
    return done ? ExitOk : report(done.error(), options->folder, err);
}

} // namespace casckit
