// SPDX-License-Identifier: BSD-3-Clause
//
// Builds that Blizzard still offers, compiled in from pins/*.json, and all others that are known,
// from pins/*-known.txt. Keys only: no game data.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace casckit {

/// Where a region's files are: `<server>/<path>/<config|data>/ab/cd/<key>`.
struct Cdn {
    std::string path;
    std::vector<std::string> servers; ///< `https://host`, no trailing slash.
    /// The same servers as the client wants them in .build.info: host names, and `http://` URLs with
    /// their options. Empty if the version server did not say.
    std::string clientHosts = {};
    std::string clientServers = {};
    /// `http://host`, no trailing slash. They still have some files that the others dropped, but are
    /// only good for files that can be checked.
    std::vector<std::string> plainServers = {};
};

struct Pin {
    std::uint32_t build = 0;
    std::string version;
    std::string buildConfig;
};

/// What was found out about a build that Blizzard no longer offers. The files decide in the end.
enum class KnownState {
    NeedsMirror, ///< A mirror can have all that the game needs.
    Incomplete,  ///< The same, without some file that the game may do without.
    Gone,        ///< No copy is known of something it needs.
    Encrypted,   ///< Its build config cannot be read.
    OldFormat,   ///< From before CASC, which came with StarCraft II 3.0.
};

struct KnownBuild {
    std::uint32_t build = 0;
    std::string version;
    KnownState state = KnownState::Gone;
    std::vector<std::string> buildConfigs; ///< Keys, more likely ones first. Can be empty.
    std::string product; ///< Blizzard's name, also of one that has no list of its own.
};

/// The word for @p state in pins/*-known.txt and in JSON.
std::string_view wordFor(KnownState state);

struct PinnedCdn {
    std::string region;
    Cdn cdn;
};

struct PinList {
    std::string product;
    /// Of a recent build. It names all archives, so older builds are found with it as well. Their
    /// own CDN configs name archives that are gone.
    std::string cdnConfig;
    std::vector<Pin> builds; ///< Newest first.
    std::vector<PinnedCdn> cdns;
    std::vector<KnownBuild> known = {}; ///< None of `builds`. Newest first.

    const Pin* find(std::uint32_t build) const;
    const KnownBuild* findKnown(std::uint32_t build) const;
    const Cdn* findCdn(std::string_view region) const;
};

/// The lists compiled into this binary.
const std::vector<PinList>& builtInPins();

} // namespace casckit
