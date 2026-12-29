// SPDX-License-Identifier: BSD-3-Clause
//
// What `install` and `update` share: finding out what a build needs, and bringing it into a store.
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <iosfwd>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <whiteout/storages/casc/raw_store_writer.h>

#include "build_files.h"
#include "install_folder.h"
#include "required_set.h"

namespace casckit {

/// What the commands take from the computer they run on.
struct InstallEnvironment {
    bool progress = false; ///< Show the progress on the error output.
    FreeSpace space = freeSpace;
};

/// What must stay free on the disk.
inline constexpr std::uint64_t kSpareSpace = 1 << 30;

struct Needed {
    std::size_t gameFiles = 0; ///< That the client checks before it starts offline.
    std::size_t packages = 0;
    std::uint64_t gameBytes = 0; ///< Of these files, as they are stored.
    /// All blobs of the store: these files, the ones the client reads without a check, and the
    /// build's manifests.
    WantedBlobs store;
    std::vector<ClientFile> programs;
};

std::expected<Needed, ResolveError> findNeeded(BuildFiles& files, const ResolvedBuild& build,
                                               const Locales& locales);

void printNeeded(const Needed& needed, const Locales& locales, std::ostream& out);

/// All of a build that has to be known before a store is changed.
struct NewBuild {
    BuildFiles files;
    Needed needed;
    std::vector<RawFile> patchIndexes;
    std::optional<RawFile> patchConfig;
    std::optional<RawFile> patchManifest;
};

/// Download it. @p http and @p build must outlive the result.
std::expected<NewBuild, ResolveError> fetchNewBuild(HttpClient& http, const ResolvedBuild& build,
                                                    const Locales& locales);

/// Say which files the build is left without, if any.
/// @return Them as InstallMarker::leftOut has them.
std::string leftOut(const BuildFiles& files, std::ostream& err);

/// Why what is still to be written does not fit, or an empty string. Without @p writer that is all
/// of the build, otherwise what the store lacks. 1 GiB must stay free.
std::string spaceProblem(const NewBuild& newBuild,
                         const whiteout::storages::casc::RawStoreWriter* writer,
                         const std::filesystem::path& folder, const FreeSpace& query);

/// Open the store in @p folder to add to it.
std::expected<whiteout::storages::casc::RawStoreWriter, ResolveError> openStore(
    const std::filesystem::path& folder);

/// Download the files of @p list that @p folder does not have, and check them on the disk. They
/// are only staged: placeClientFiles() gives them their names.
std::expected<void, ResolveError> stageClientFiles(HttpClient& http, const BuildFiles& files,
                                                   std::vector<ClientFile> list,
                                                   const std::filesystem::path& folder,
                                                   std::ostream& out);

/// Give the staged files their names. Afterwards @p folder has all files of @p list.
std::expected<void, ResolveError> placeClientFiles(const std::vector<ClientFile>& list,
                                                   const std::filesystem::path& folder);

/// Download what the store and the program files lack and complete the store. .build.info gets the
/// content @p buildInfo last of all, just after the program files are replaced.
std::expected<void, ResolveError> fillStore(HttpClient& http, const NewBuild& newBuild,
                                            const ResolvedBuild& build,
                                            const std::string& buildInfo,
                                            whiteout::storages::casc::RawStoreWriter& writer,
                                            const std::filesystem::path& folder,
                                            const InstallEnvironment& environment,
                                            std::ostream& out, std::ostream& err);

/// Check the finished store and say what to do if it is not good.
ExitCode verifyAtEnd(const std::filesystem::path& folder, const InstallEnvironment& environment,
                     std::ostream& out, std::ostream& err);

/// Print @p error, with the folder if it is about that, and return its code.
int report(const ResolveError& error, const std::filesystem::path& folder, std::ostream& err);

/// The error for a folder that cannot be used.
std::unexpected<ResolveError> badFolder(std::string message);

/// @p path as WhiteoutLib takes it.
std::string utf8(const std::filesystem::path& path);

} // namespace casckit
