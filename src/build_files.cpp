// SPDX-License-Identifier: BSD-3-Clause
#include "build_files.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <string_view>
#include <system_error>
#include <utility>

#include <whiteout/storages/casc/blte_decoder.h>
#include <whiteout/storages/casc/manifests.h>
#include <whiteout/storages/casc/mndx_catalog.h>

#include "blob_check.h"
#include "mirror.h"
#include "ngdp_text.h"
#include "product.h"
#include "store_read.h"

namespace casckit {

namespace casc = whiteout::storages::casc;

std::unexpected<ResolveError> unusable(std::string message) {
    return std::unexpected(ResolveError{ExitBuildNotUsable, std::move(message)});
}

namespace {

// --- Downloading blobs ------------------------------------------------------

struct FetchedIndexes {
    std::vector<RawFile> files;
    std::vector<std::vector<IndexEntry>> entries; ///< Of each file.
};

/// Download the indexes that @p fields of the CDN config name, in that order.
std::expected<FetchedIndexes, ResolveError> fetchIndexes(
    HttpClient& http, const Cdn& cdn, std::string_view kind, const std::string& what,
    const ConfigText& cdnConfig, std::initializer_list<std::string_view> fields) {
    FetchedIndexes result;
    for (const std::string_view field : fields)
        for (const std::string_view key : cdnConfig.words(field)) {
            if (!isHexKey(key))
                return unusable("the CDN config has no usable '" + std::string(field) + "'");
            result.files.push_back({std::string(key), {}});
        }
    std::vector<Download> downloads;
    for (const RawFile& file : result.files)
        downloads.push_back({cdnUrls(cdn, kind, file.key, ".index"), {}});
    result.entries.resize(result.files.size());
    const auto done = http.getAll(
        downloads,
        [&](std::size_t i, const Body& body) {
            auto entries = parseIndex(*keyFromHex(result.files[i].key), body);
            if (!entries)
                return false;
            result.entries[i] = std::move(*entries);
            return true;
        },
        [&](std::size_t i, Body body) {
            result.files[i].bytes = std::move(body);
            return true;
        });
    if (!done)
        return std::unexpected(toError(what, done.error()));
    return result;
}

/// `data/ab/cd/<name>`, as in Mirror and Download::copy.
std::string dataFile(const std::string& name) {
    return "data/" + name.substr(0, 2) + "/" + name.substr(2, 2) + "/" + name;
}

BlobPlan planBlobs(const Cdn& cdn, const std::vector<std::string>& archiveKeys,
                   const std::vector<std::vector<IndexEntry>>& archives,
                   const std::vector<IndexEntry>& looseFiles, const WantedBlobs& wanted,
                   const Mirror* mirror) {
    std::vector<Key> keys;
    for (const auto& [key, size] : wanted)
        keys.push_back(key);
    Located located = locate(std::move(keys), archives, looseFiles);
    const auto inMirror = [&](const std::string& name) {
        return mirror && mirror->has(dataFile(name));
    };
    std::vector<bool> archiveInMirror;
    for (const std::string& key : archiveKeys)
        archiveInMirror.push_back(inMirror(key));

    BlobPlan plan;
    const auto count = [&](std::uint64_t size, std::size_t blobs, bool local) {
        (local ? plan.mirrorBytes : plan.bytes) += size;
        plan.mirrorBlobs += local ? blobs : 0;
    };
    // A copy in the mirror gets a download of its own, with the archive to fall back on.
    std::erase_if(located.archived, [&](const ArchivedBlob& blob) {
        const std::string name = toHex(blob.entry.eKey);
        if (archiveInMirror[blob.archive] || !inMirror(name))
            return false;
        const std::uint64_t start = blob.entry.offset;
        plan.downloads.push_back({cdnUrls(cdn, "data", archiveKeys[blob.archive]),
                                  ByteRange{start, start + blob.entry.size}, dataFile(name)});
        plan.blobs.push_back({{blob.entry.eKey, blob.entry.size, 0}});
        count(blob.entry.size, 1, true);
        return true;
    });
    for (ArchiveRange& range : mergeRanges(std::move(located.archived))) {
        plan.downloads.push_back({cdnUrls(cdn, "data", archiveKeys[range.archive]),
                                  ByteRange{range.start, range.end}});
        count(range.end - range.start, range.blobs.size(), archiveInMirror[range.archive]);
        for (IndexEntry& blob : range.blobs)
            blob.offset -= static_cast<std::uint32_t>(range.start);
        plan.blobs.push_back(std::move(range.blobs));
    }
    /// @return Whether the mirror has it.
    const auto addLoose = [&](const IndexEntry& blob) {
        std::optional<ByteRange> range;
        if (blob.size > 0)
            range = {0, blob.size};
        const std::string name = toHex(blob.eKey);
        plan.downloads.push_back({cdnUrls(cdn, "data", name), range});
        plan.blobs.push_back({blob});
        const bool local = inMirror(name);
        count(blob.size, 1, local);
        return local;
    };
    for (const IndexEntry& blob : located.loose)
        addLoose(blob);
    for (const Key& key : located.unlisted)
        if (!addLoose({key, static_cast<std::uint32_t>(wanted.at(key)), 0}))
            plan.unlisted.push_back(plan.downloads.size() - 1);
    return plan;
}

} // namespace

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

std::expected<Body, ResolveError> decodeBlob(const std::string& what, const Key& cKey,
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

BuildFiles::BuildFiles(HttpClient& http, const Cdn& cdn, Indexes indexes, Body encodingBlob,
                       casc::EncodingEditor encoding)
    : http_(&http), cdn_(&cdn), indexes_(std::move(indexes)),
      encodingBlob_(std::move(encodingBlob)), encoding_(std::move(encoding)) {}

std::expected<BuildFiles, ResolveError> BuildFiles::open(HttpClient& http,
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

    auto fetched = fetchIndexes(http, build.cdn, "data", "archive index", build.cdnText,
                                {"archives", "file-index"});
    if (!fetched)
        return std::unexpected(fetched.error());
    const std::size_t archives = build.cdnText.words("archives").size();
    Indexes indexes;
    for (std::size_t i = 0; i < fetched->files.size(); ++i) {
        std::vector<IndexEntry>& entries = fetched->entries[i];
        if (i < archives) {
            indexes.archiveKeys.push_back(fetched->files[i].key);
            indexes.archives.push_back(std::move(entries));
        } else {
            indexes.looseFiles.insert(indexes.looseFiles.end(), entries.begin(), entries.end());
        }
    }
    indexes.files = std::move(fetched->files);

    // Archives of the mirror come first, also those that Blizzard has dropped, which the CDN config
    // no longer names. One without a good index is of no use.
    if (const Mirror* const mirror = http.mirror())
        for (const std::string& name : mirror->archives()) {
            std::vector<IndexEntry> entries;
            if (const auto known = std::ranges::find(indexes.archiveKeys, name);
                known != indexes.archiveKeys.end()) {
                const auto at = indexes.archives.begin() + (known - indexes.archiveKeys.begin());
                entries = std::move(*at);
                indexes.archives.erase(at);
                indexes.archiveKeys.erase(known);
            } else {
                const auto bytes = mirror->read(dataFile(name + ".index"));
                auto parsed = parseIndex(*keyFromHex(name), bytes.value_or(Body{}));
                if (!parsed)
                    continue;
                entries = std::move(*parsed);
            }
            indexes.archiveKeys.insert(indexes.archiveKeys.begin(), name);
            indexes.archives.insert(indexes.archives.begin(), std::move(entries));
        }

    const BlobPlan table = planBlobs(build.cdn, indexes.archiveKeys, indexes.archives,
                                     indexes.looseFiles, {{*eKey, size}}, http.mirror());
    Body blob;
    const auto done = fetchBlobs(http, table, "encoding table",
                                 [&](const Key&, std::span<const std::uint8_t> bytes) {
                                     blob.assign(bytes.begin(), bytes.end());
                                     return std::optional<ResolveError>{};
                                 });
    if (!done)
        return std::unexpected(done.error());
    const auto content = decodeBlob("encoding table", *cKey, blob);
    if (!content)
        return std::unexpected(content.error());
    auto encoding = casc::EncodingEditor::open(*content);
    if (!encoding)
        return unusable("the encoding table has an unknown format");
    return BuildFiles(http, build.cdn, std::move(indexes), std::move(blob),
                      std::move(*encoding));
}

std::expected<std::vector<RawFile>, ResolveError> BuildFiles::fetchPatchIndexes(
    const ConfigText& cdnConfig) {
    auto fetched = fetchIndexes(*http_, *cdn_, "patch", "patch index", cdnConfig,
                                {"patch-archives", "patch-file-index"});
    if (!fetched)
        return std::unexpected(fetched.error());
    return std::move(fetched->files);
}

std::expected<WantedBlobs, ResolveError> BuildFiles::configBlobs(
    const ConfigText& buildConfig) const {
    WantedBlobs wanted;
    for (const std::string field :
         {"encoding", "root", "install", "download", "size", "patch-index"}) {
        const bool required = field == "encoding" || field == "root" || field == "install";
        const auto words = buildConfig.words(field);
        if (words.empty() && !required)
            continue;
        const auto cKey = words.empty() ? std::nullopt : keyFromHex(words[0]);
        // The root has no EKey in the config.
        const bool hasEKey = field != "root" && words.size() > 1;
        const auto eKey = hasEKey ? keyFromHex(words[1]) : std::nullopt;
        if (!cKey || (hasEKey && !eKey))
            return unusable("the build config has no usable '" + field + "'");
        if (eKey) {
            std::uint64_t size = 0;
            if (const auto sizes = buildConfig.words(field + "-size"); sizes.size() > 1) {
                const char* const end = sizes[1].data() + sizes[1].size();
                const auto [stop, error] = std::from_chars(sizes[1].data(), end, size);
                if (error != std::errc{} || stop != end)
                    size = 0;
            }
            wanted.emplace(*eKey, size);
        } else {
            const auto blob = blobOf("the " + field + " manifest", *cKey);
            if (!blob)
                return std::unexpected(blob.error());
            wanted.insert(*blob);
        }
    }
    return wanted;
}

std::expected<void, ResolveError> BuildFiles::dropLost(const ConfigText& buildConfig,
                                                       WantedBlobs& wanted) {
    for (const std::string field : {"size", "patch-index", "download"}) {
        const auto words = buildConfig.words(field);
        const auto eKey = words.size() < 2 ? std::nullopt : keyFromHex(words[1]);
        const auto blob = eKey ? wanted.find(*eKey) : wanted.end();
        if (blob == wanted.end())
            continue;
        const auto urls = plan({*blob}).downloads.front().urls;
        auto there = http_->probe(urls);
        // The servers were seen to deny a file once that they had a few seconds later.
        if (!there && there.error().failure == FetchFailure::Missing)
            there = http_->probe(urls);
        if (there)
            continue;
        if (there.error().failure != FetchFailure::Missing)
            return std::unexpected(toError("the " + field + " manifest", there.error()));
        wanted.erase(blob);
        lost_.push_back(field);
    }
    return {};
}

std::expected<std::optional<RawFile>, ResolveError> BuildFiles::fetchPatchConfig(
    const ConfigText& buildConfig) {
    const auto words = buildConfig.words("patch-config");
    if (words.empty())
        return std::nullopt;
    const std::string key(words[0]);
    if (!isHexKey(key))
        return unusable("the build config has no usable 'patch-config'");
    const auto urls = cdnUrls(*cdn_, "config", key);
    const auto isGood = [&](const Body& bytes) { return md5Hex(bytes) == key; };
    auto body = http_->get(urls, isGood);
    if (!body && body.error().failure == FetchFailure::Missing)
        body = http_->get(urls, isGood); // As in dropLost().
    if (!body && body.error().failure == FetchFailure::Missing) {
        lost_.push_back("patch-config");
        return std::nullopt;
    }
    if (!body)
        return std::unexpected(toError("patch config " + key, body.error()));
    return RawFile{key, std::move(*body)};
}

std::expected<std::optional<RawFile>, ResolveError> BuildFiles::fetchPatchManifest(
    const ConfigText& buildConfig) {
    const auto words = buildConfig.words("patch");
    if (words.empty())
        return std::nullopt;
    if (!isHexKey(words[0]))
        return unusable("the build config has no usable 'patch'");

    std::optional<std::uint64_t> size;
    if (const auto sizes = buildConfig.words("patch-size"); !sizes.empty()) {
        std::uint64_t value = 0;
        const char* const end = sizes[0].data() + sizes[0].size();
        const auto [stop, error] = std::from_chars(sizes[0].data(), end, value);
        if (error != std::errc{} || stop != end)
            return unusable("the build config has no usable 'patch-size'");
        size = value;
    }

    const std::string key(words[0]);
    const auto looksRight = [&](const Body& bytes) {
        return bytes.size() >= 2 && bytes[0] == 'P' && bytes[1] == 'A' &&
               (!size || bytes.size() == *size);
    };
    Cdn cdn = *cdn_;
    cdn.plainServers.clear();
    const auto urls = cdnUrls(cdn, "patch", key);
    auto body = http_->get(urls, looksRight);
    if (!body && body.error().failure == FetchFailure::Missing)
        body = http_->get(urls, looksRight); // As in dropLost().
    if (!body && body.error().failure == FetchFailure::Missing) {
        lost_.push_back("patch");
        return std::nullopt;
    }
    if (!body) {
        // HttpClient speaks of a key, which is not what was checked.
        if (body.error().failure == FetchFailure::Damaged)
            return unusable("patch manifest " + key + ": it is damaged or has the wrong size");
        return std::unexpected(toError("patch manifest", body.error()));
    }
    return RawFile{key, std::move(*body)};
}

BlobPlan BuildFiles::plan(const WantedBlobs& wanted) const {
    return planBlobs(*cdn_, indexes_.archiveKeys, indexes_.archives, indexes_.looseFiles, wanted,
                     http_->mirror());
}

std::expected<WantedBlobs::value_type, ResolveError> BuildFiles::blobOf(const std::string& what,
                                                                        const Key& cKey) const {
    const auto file = encoding_.findFile(cKey);
    if (!file || file->blobs.empty())
        return unusable("the encoding table lacks " + what);
    return WantedBlobs::value_type{file->blobs.front().eKey, file->blobs.front().encodedSize};
}

std::uint64_t BuildFiles::encodedSize(const Key& eKey) const {
    const auto blob = encoding_.findBlob(eKey);
    return blob ? blob->encodedSize : 0;
}

std::expected<Body, ResolveError> BuildFiles::fetchManifest(const ConfigText& buildConfig,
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
                       content = decodeBlob(field + " manifest", *cKey, blob);
                       return std::optional<ResolveError>{};
                   });
    if (!done)
        return std::unexpected(done.error());
    return content;
}

std::expected<std::vector<ClientFile>, ResolveError> readClientFileList(
    std::span<const std::uint8_t> manifest) {
    const auto opened = casc::InstallManifest::open(manifest);
    if (!opened)
        return unusable("the install manifest has an unknown format");
    auto list = selectClientFiles(*opened);
    if (!list)
        return unusable(list.error());
    return std::move(*list);
}

std::expected<std::vector<ClientFile>, ResolveError> fetchClientFileList(
    BuildFiles& files, const ConfigText& buildConfig) {
    const auto content = files.fetchManifest(buildConfig, "install");
    if (!content)
        return std::unexpected(content.error());
    return readClientFileList(*content);
}

std::expected<ConfigText, ResolveError> readLocalConfig(const std::filesystem::path& folder,
                                                        const std::string& key) {
    std::ifstream in(folder / dataFolderIn(folder) / "config" / key.substr(0, 2) /
                         key.substr(2, 2) / key,
                     std::ios::binary);
    const Body text{std::istreambuf_iterator<char>(in), {}};
    if (md5Hex(text) != key)
        return std::unexpected(
            ResolveError{ExitDamaged, "the build config " + key + " is missing or damaged"});
    return ConfigText::parse(std::string(text.begin(), text.end()));
}

bool needsOwnConfig(const std::vector<std::string>& lost) {
    return std::ranges::contains(lost, "patch-config") || std::ranges::contains(lost, "download");
}

RawFile makeOwnConfig(const ConfigText& buildConfig, const std::vector<std::string>& lost) {
    const std::string text = buildConfig.without(lost).text();
    Body bytes(text.begin(), text.end());
    std::string key = md5Hex(bytes);
    return {std::move(key), std::move(bytes)};
}

bool isOwnConfigOf(const ConfigText& config, const ConfigText& buildConfig) {
    std::vector<std::string> lost;
    for (const char* const field : {"size", "patch-index", "download", "patch-config", "patch"})
        if (buildConfig.value(field) && !config.value(field))
            lost.emplace_back(field);
    return needsOwnConfig(lost) && buildConfig.without(lost).text() == config.text();
}

std::optional<std::string> missingPatchConfig(const std::filesystem::path& folder,
                                              const ConfigText& buildConfig) {
    const auto words = buildConfig.words("patch-config");
    if (words.empty() || !isHexKey(words[0]))
        return std::nullopt;
    const std::string key(words[0]);
    return readLocalConfig(folder, key) ? std::nullopt : std::optional(key);
}

/// The encoding table that @p store has.
struct InstalledEncoding {
    Body blob;
    casc::EncodingEditor table;
};

static std::optional<InstalledEncoding> installedEncoding(const StoreReader& store,
                                                          const ConfigText& buildConfig) {
    const auto keys = buildConfig.words("encoding");
    const auto cKey = keys.size() < 2 ? std::nullopt : keyFromHex(keys[0]);
    const auto eKey = keys.size() < 2 ? std::nullopt : keyFromHex(keys[1]);
    if (!cKey || !eKey)
        return std::nullopt;
    auto blob = store.read(*eKey);
    if (!blob)
        return std::nullopt;
    const auto content = decodeBlob("encoding table", *cKey, *blob);
    auto table = content ? casc::EncodingEditor::open(*content) : std::nullopt;
    if (!table)
        return std::nullopt;
    return InstalledEncoding{std::move(*blob), std::move(*table)};
}

/// The blob of the file @p cKey.
static std::optional<Key> blobIn(const casc::EncodingEditor& table, const Key& cKey) {
    const auto file = table.findFile(cKey);
    return file && !file->blobs.empty() ? std::optional(file->blobs.front().eKey) : std::nullopt;
}

std::expected<std::vector<ClientFile>, ResolveError> installedPrograms(
    const std::filesystem::path& folder, const ConfigText& buildConfig) {
    const auto keys = buildConfig.words("install");
    const auto cKey = keys.empty() ? std::nullopt : keyFromHex(keys[0]);
    auto eKey = keys.size() < 2 ? std::nullopt : keyFromHex(keys[1]);
    if (!cKey || (keys.size() > 1 && !eKey))
        return unusable("the build config has no usable 'install'");
    const auto store = StoreReader::open(folder);
    if (!store)
        return std::unexpected(ResolveError{ExitDamaged, store.error()});
    if (!eKey) // Old builds name it by its content only.
        if (const auto encoding = installedEncoding(*store, buildConfig))
            eKey = blobIn(encoding->table, *cKey);
    if (!eKey)
        return std::unexpected(ResolveError{
            ExitDamaged, "cannot check the program files, because the store's encoding table cannot "
                         "be read; 'casckit verify' lists the problems"});
    const auto blob = store->read(*eKey);
    if (!blob)
        return std::unexpected(
            ResolveError{ExitDamaged, "cannot check the program files, because the install "
                                      "manifest cannot be read: " +
                                          blob.error() + "; 'casckit verify' lists the problems"});
    const auto content = decodeBlob("install manifest", *cKey, *blob);
    if (!content)
        return std::unexpected(content.error());
    return readClientFileList(*content);
}

std::expected<std::size_t, ResolveError> missingGameFiles(const std::filesystem::path& folder,
                                                          const ConfigText& buildConfig,
                                                          const Locales& locales) {
    const auto damaged = [](const std::string& problem) {
        return std::unexpected(
            ResolveError{ExitDamaged, "cannot tell whether game files are missing: " + problem +
                                          "; 'casckit verify' lists the problems"});
    };
    const auto words = buildConfig.words("root");
    const auto cKey = words.empty() ? std::nullopt : keyFromHex(words[0]);
    if (!cKey)
        return unusable("the build config has no usable 'root'");
    const auto store = StoreReader::open(folder);
    if (!store)
        return damaged(store.error());
    const auto encoding = installedEncoding(*store, buildConfig);
    if (!encoding)
        return damaged("the encoding table cannot be read");
    const auto eKey = blobIn(encoding->table, *cKey);
    if (!eKey)
        return damaged("the encoding table lacks the root manifest");
    const auto blob = store->read(*eKey);
    if (!blob)
        return damaged("the root manifest cannot be read: " + blob.error());
    const auto root = decodeBlob("root manifest", *cKey, *blob);
    if (!root)
        return std::unexpected(root.error());
    const auto catalog = casc::MndxCatalog::open(*root, encoding->blob);
    if (!catalog)
        return unusable("the root manifest has an unknown format");
    const auto needed = selectRequired(catalog->packages(), catalog->records(), locales);
    if (!needed)
        return unusable(needed.error());
    return static_cast<std::size_t>(std::ranges::count_if(
        needed->files, [&](const RequiredFile& file) { return !store->has(file.eKey); }));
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

} // namespace casckit
