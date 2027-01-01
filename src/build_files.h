// SPDX-License-Identifier: BSD-3-Clause
//
// Finds, downloads and decodes the files of one build: its indexes, manifests and blobs.
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <whiteout/storages/casc/encoding_editor.h>

#include "archive_index.h"
#include "client_files.h"
#include "md5.h"
#include "required_set.h"
#include "resolve.h"

namespace casckit {

/// The error for a build with a missing or wrong file.
std::unexpected<ResolveError> unusable(std::string message);

/// EKeys with the encoded sizes, or 0 where the size is not known.
using WantedBlobs = std::map<Key, std::uint64_t>;

struct BlobPlan {
    std::vector<Download> downloads;
    /// For each download, the blobs in it. Offsets count from the start of the download. The only
    /// blob of a download without a range has all of it, and its size is not set.
    std::vector<std::vector<IndexEntry>> blobs;
    std::uint64_t bytes = 0; ///< To download, as far as the sizes are known.
    std::size_t mirrorBlobs = 0; ///< That the mirror has; they are not in `bytes`.
    std::uint64_t mirrorBytes = 0;
    /// The downloads whose blob is in no index and not in the mirror. A server may still have it.
    std::vector<std::size_t> unlisted;
};

/// Download the blobs of @p plan. Each is checked against its key and then given to @p use, one
/// call at a time. @p use returns an error to stop with, if any.
std::expected<void, ResolveError> fetchBlobs(
    HttpClient& http, const BlobPlan& plan, const std::string& what,
    const std::function<std::optional<ResolveError>(const Key&, std::span<const std::uint8_t>)>&
        use);

/// The content of a blob, if it is the file named @p cKey.
std::expected<Body, ResolveError> decodeBlob(const std::string& what, const Key& cKey,
                                             std::span<const std::uint8_t> blob);

/// A downloaded file that is kept as it is.
struct RawFile {
    std::string key;
    Body bytes;
};

/// Downloads and decodes files of a build by their CKeys. It keeps pointers to the HttpClient and
/// to the Cdn of the ResolvedBuild given to open(), so both must outlive it.
class BuildFiles {
public:
    /// Downloads the indexes and the encoding table.
    static std::expected<BuildFiles, ResolveError> open(HttpClient& http,
                                                        const ResolvedBuild& build);

    /// The encoding table as downloaded.
    std::span<const std::uint8_t> encodingBlob() const {
        return encodingBlob_;
    }

    /// The archive indexes and then the file indexes as downloaded, in CDN config order.
    const std::vector<RawFile>& indexFiles() const {
        return indexes_.files;
    }

    /// Download the indexes of `patch-archives` and `patch-file-index`, in that order. A missing
    /// field gives no files.
    std::expected<std::vector<RawFile>, ResolveError> fetchPatchIndexes(
        const ConfigText& cdnConfig);

    /// The blobs of the manifests the build config names. It must name `encoding`, `root` and
    /// `install`; `download`, `size` and `patch-index` may be absent.
    std::expected<WantedBlobs, ResolveError> configBlobs(const ConfigText& buildConfig) const;

    /// Take the manifests named by `size` and `patch-index` out of @p wanted if no server has them
    /// any more, as is the case for most builds that are no longer offered. See lost(). The one
    /// named by `download` stays: without it the client of 4.8.4.73286 hung before its login
    /// screen.
    std::expected<void, ResolveError> dropLost(const ConfigText& buildConfig, WantedBlobs& wanted);

    /// The build config's fields whose files dropLost(), fetchPatchConfig() and
    /// fetchPatchManifest() found to be gone.
    const std::vector<std::string>& lost() const {
        return lost_;
    }

    /// Download the file named by `patch-config`, or nullopt if there is none or no server has it
    /// any more. The client reads it at every start, although it never patches an install that is
    /// complete, and does not start without it unless the build config has no such field.
    std::expected<std::optional<RawFile>, ResolveError> fetchPatchConfig(
        const ConfigText& buildConfig);

    /// Download the file named by `patch`, or nullopt if there is none or no server has it any more.
    /// Its key cannot be checked, only how it begins and, if the config has `patch-size`, its size.
    /// It is therefore not taken from a server without https.
    std::expected<std::optional<RawFile>, ResolveError> fetchPatchManifest(
        const ConfigText& buildConfig);

    BlobPlan plan(const WantedBlobs& wanted) const;

    /// The first of a file's blobs, which is the one the client uses.
    std::expected<WantedBlobs::value_type, ResolveError> blobOf(const std::string& what,
                                                                const Key& cKey) const;

    /// The size of a blob as the encoding table has it, or 0 if it is not listed there.
    std::uint64_t encodedSize(const Key& eKey) const;

    /// The file whose CKey is the first word of @p field in the build config.
    std::expected<Body, ResolveError> fetchManifest(const ConfigText& buildConfig,
                                                    const std::string& field);

private:
    /// Where the build's blobs are.
    struct Indexes {
        std::vector<std::string> archiveKeys;
        std::vector<std::vector<IndexEntry>> archives;
        std::vector<IndexEntry> looseFiles;
        std::vector<RawFile> files; ///< Those that the CDN config names.
    };

    BuildFiles(HttpClient& http, const Cdn& cdn, Indexes indexes, Body encodingBlob,
               whiteout::storages::casc::EncodingEditor encoding);

    HttpClient* http_;
    const Cdn* cdn_;
    Indexes indexes_;
    Body encodingBlob_;
    whiteout::storages::casc::EncodingEditor encoding_;
    std::vector<std::string> lost_;
};

/// The program files that an install manifest lists.
std::expected<std::vector<ClientFile>, ResolveError> readClientFileList(
    std::span<const std::uint8_t> manifest);

/// Download the build's install manifest and read it.
std::expected<std::vector<ClientFile>, ResolveError> fetchClientFileList(
    BuildFiles& files, const ConfigText& buildConfig);

/// A build config that the install in @p folder has, if it matches its key.
std::expected<ConfigText, ResolveError> readLocalConfig(const std::filesystem::path& folder,
                                                        const std::string& key);

/// Whether the client does not start with Blizzard's build config if the files of the fields
/// @p lost are missing. That is so for `patch-config`.
bool needsOwnConfig(const std::vector<std::string>& lost);

/// The build config that casckit makes for the client if needsOwnConfig(): @p buildConfig without
/// the fields @p lost.
RawFile makeOwnConfig(const ConfigText& buildConfig, const std::vector<std::string>& lost);

/// Whether @p config is what makeOwnConfig() can have made of @p buildConfig.
bool isOwnConfigOf(const ConfigText& config, const ConfigText& buildConfig);

/// The key of the patch config that @p buildConfig names, if the install in @p folder lacks it or
/// has it damaged.
std::optional<std::string> missingPatchConfig(const std::filesystem::path& folder,
                                              const ConfigText& buildConfig);

/// The program files of a build that the install in @p folder has, from the install manifest in its
/// store.
std::expected<std::vector<ClientFile>, ResolveError> installedPrograms(
    const std::filesystem::path& folder, const ConfigText& buildConfig);

/// How many of the game files that the client needs the store in @p folder lacks, by its index and
/// by the root manifest in it. Files that the client can do without are not counted.
std::expected<std::size_t, ResolveError> missingGameFiles(const std::filesystem::path& folder,
                                                          const ConfigText& buildConfig,
                                                          const Locales& locales);

/// The blobs of the files of @p list.
std::expected<WantedBlobs, ResolveError> blobsOf(const BuildFiles& files,
                                                 const std::vector<ClientFile>& list);

} // namespace casckit
