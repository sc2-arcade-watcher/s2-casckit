// SPDX-License-Identifier: BSD-3-Clause
//
// `casckit resolve`: which build to install, and where its files are.
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <iosfwd>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "http.h"
#include "ngdp_text.h"
#include "pins.h"

namespace casckit {

enum ExitCode : int {
    ExitOk = 0,
    ExitUsage = 2,
    ExitNetwork = 3,        ///< A server could not be reached.
    ExitBuildNotUsable = 4, ///< The servers answered, but a needed file is missing or damaged.
    ExitFolder = 5,         ///< The install folder cannot be used.
    ExitDamaged = 6,        ///< The store is damaged.
    ExitNotChecked = 7,     ///< The store could not be read in full; no damage was found.
    ExitNotStarted = 8,     ///< The client did not start, or ended at once.
};

struct ResolveOptions {
    std::string product = "s2";
    bool productGiven = false;        ///< Otherwise it is the default.
    std::string versionRegion = "us"; ///< Row of `versions`.
    std::string cdnRegion = "us";     ///< Row of `cdns`. All regions serve the same files.
    std::optional<std::uint32_t> build;
    bool json = false;
    bool checkPin = false;
    bool help = false;
};

/// Parse what follows `casckit resolve`. The error is a message for the user.
std::expected<ResolveOptions, std::string> parseResolveArgs(
    const std::vector<std::string_view>& args);

/// Set the product, which must be a known one, and the region that has its current build.
void setProduct(ResolveOptions& options, std::string_view code);

/// What names one build: enough to download it again.
struct BuildKeys {
    std::uint32_t build = 0;
    std::string version;
    std::string buildConfig; ///< Key of the build config.
    std::string cdnConfig;   ///< Key of the CDN config.
};

struct ResolvedBuild {
    std::string product;
    bool live = false; ///< Not known, so false, after reopenBuild().
    std::string reason; ///< Why a pin was used; empty for the live build.
    std::uint32_t build = 0;
    std::string version;
    std::string buildConfig;
    std::string cdnConfig;
    Cdn cdn;
    std::size_t archives = 0;
    ConfigText buildText; ///< Content of the build config, with keys for root, encoding, install.
    ConfigText cdnText;
};

struct ResolveError {
    ExitCode code = ExitNetwork;
    std::string message;
};

/// @p what names the file or server that failed.
ResolveError toError(const std::string& what, const FetchError& error);

/// What the version server names as the live build of the product and region of @p options. Its
/// configs are not checked.
std::expected<BuildKeys, ResolveError> fetchLive(HttpClient& http, const ResolveOptions& options);

/// The live build if the version server answers and both its configs match their keys, otherwise
/// the newest pin (or the pin of @p options.build). A pin is opened with the live CDN config, or
/// with the listed one if that cannot be used.
std::expected<ResolvedBuild, ResolveError> resolveBuild(HttpClient& http,
                                                        const ResolveOptions& options,
                                                        const std::vector<PinList>& pins);

/// The build @p keys names, live or not, pinned or not; for going on with a build chosen earlier.
/// Downloads and checks its two configs, from the servers resolveBuild() would use. It never takes
/// another build instead. Whether the build is live is not asked: `live` is false and `reason`
/// empty. `options.build` is not used.
std::expected<ResolvedBuild, ResolveError> reopenBuild(HttpClient& http,
                                                       const ResolveOptions& options,
                                                       const BuildKeys& keys,
                                                       const std::vector<PinList>& pins);

/// Run the command and return its exit code.
int runResolve(const std::vector<std::string_view>& args, HttpClient& http,
               const std::vector<PinList>& pins, std::ostream& out, std::ostream& err);

/// `<server>/<path>/<kind>/ab/cd/<key><suffix>` for every server, those without https last.
std::vector<std::string> cdnUrls(const Cdn& cdn, std::string_view kind, std::string_view key,
                                 std::string_view suffix = "");

} // namespace casckit
