// SPDX-License-Identifier: BSD-3-Clause
//
// What the full install needs to know about, and writes to, its target folder besides the store:
// the marker of a run that has not finished, the free space and the text of .build.info.
#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace casckit {

/// What a run installs. It is written into the folder, so that a later run can go on with it.
struct InstallMarker {
    std::uint32_t build = 0;
    std::string version;     ///< Digits and dots.
    std::string buildConfig; ///< Key.
    std::string cdnConfig;   ///< Key.
    std::string textLocale;  ///< Four letters, such as "enUS".
    std::string assetLocale; ///< Four letters.
    std::string product = "s2c"; ///< A known one. Early installs do not name it; they are all this.
    /// What no server had any more, separated by spaces: the fields size, patch-index, download,
    /// patch-config and patch of the build config, and paths of other files.
    std::string leftOut = {};
    /// Key of the build config that casckit made for the client, or empty: see makeOwnConfig().
    std::string ownBuildConfig = {};

    bool operator==(const InstallMarker&) const = default;
};

/// The build config that the client is to use if there is no overlay.
inline const std::string& clientConfigOf(const InstallMarker& marker) {
    return marker.ownBuildConfig.empty() ? marker.buildConfig : marker.ownBuildConfig;
}

/// Write a config file, which is named by its key, into the store in @p folder. One with this name
/// is replaced.
/// @return An empty string, or why it is not written.
std::string writeConfig(const std::filesystem::path& folder, const std::string& dataFolder,
                        const std::string& key, std::string_view text);

/// Write casckit-install.txt into @p folder, which must be there, and flush it to the disk.
/// @return An empty string, or why it is not written. A marker that readMarker() would refuse is
///         not written.
std::string writeMarker(const std::filesystem::path& folder, const InstallMarker& marker);

/// Read casckit-install.txt. Every field is checked, so the values are safe to use in URLs.
std::expected<InstallMarker, std::string> readMarker(const std::filesystem::path& folder);

enum class FolderKind {
    New,        ///< Missing, empty, or with only what a run leaves before it writes the marker.
    Unfinished, ///< Has a marker and no .build.info.
};

/// What a full install can do with @p folder. Changes nothing.
/// @return The kind, or why the folder is refused. A New folder may not be empty yet: call
///         clearLeftovers() before RawStoreWriter::create().
std::expected<FolderKind, std::string> inspectFolder(const std::filesystem::path& folder);

/// Make a New folder empty. A missing folder stays missing. Never deletes a folder with content.
/// @return An empty string, or why the folder cannot be emptied. A folder that is not New is left
///         as it is.
std::string clearLeftovers(const std::filesystem::path& folder);

/// The number of bytes that can be written below a folder.
using FreeSpace =
    std::function<std::expected<std::uint64_t, std::string>(const std::filesystem::path&)>;

/// The free space for @p folder. If it is missing, its nearest existing parent is asked.
std::expected<std::uint64_t, std::string> freeSpace(const std::filesystem::path& folder);

/// Why @p needed bytes do not fit below @p folder, or an empty string.
std::string spaceProblem(const std::filesystem::path& folder, std::uint64_t needed,
                         const FreeSpace& query);

/// Where .build.info says to download from: the CDN Hosts and CDN Servers cells.
struct BuildInfoServers {
    std::string hosts;
    std::string servers;
};

/// An address that nothing answers. The client gives up on this one at once; with 127.0.0.1 it was
/// measured to try for 40 seconds more at every start.
inline BuildInfoServers offlineServers() {
    return {"0.0.0.0", "http://0.0.0.0:9/"};
}

/// An install that casckit finished.
struct InstalledBuild {
    InstallMarker marker; ///< Its languages count. Its build can be older, if an update was stopped.
    std::string version;  ///< This and the keys are from .build.info.
    std::string buildConfig;
    std::string cdnConfig;
    BuildInfoServers servers;
    std::string cdnPath;
};

/// Whether the client uses a changed build of `casckit overlay`. The marker does not name it. After
/// a stopped update it is the version that differs.
inline bool hasOverlay(const InstalledBuild& installed) {
    return installed.version == installed.marker.version &&
           installed.buildConfig != clientConfigOf(installed.marker);
}

/// Read it, or why @p folder has none. Changes nothing.
std::expected<InstalledBuild, std::string> readInstalled(const std::filesystem::path& folder);

/// The content of .build.info for @p build. The arguments are not checked: @p cdnPath and
/// @p servers must have no '|' or line break.
std::string buildInfoText(const InstallMarker& build, const std::string& cdnPath,
                          const BuildInfoServers& servers);

} // namespace casckit
