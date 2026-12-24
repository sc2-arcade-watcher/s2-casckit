// SPDX-License-Identifier: BSD-3-Clause
//
// Builds known to work, compiled in from pins/*.json. Keys only: no game data.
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
};

struct Pin {
    std::uint32_t build = 0;
    std::string version;
    std::string buildConfig;
    std::string cdnConfig;
    std::string exeEKey; ///< SC2_x64.exe. Finding it otherwise needs the 46 MB ENCODING file.
};

struct PinnedCdn {
    std::string region;
    Cdn cdn;
};

struct PinList {
    std::string product;
    std::vector<Pin> builds; ///< Newest first.
    std::vector<PinnedCdn> cdns;

    const Pin* find(std::uint32_t build) const;
    const Cdn* findCdn(std::string_view region) const;
};

/// The lists compiled into this binary.
const std::vector<PinList>& builtInPins();

} // namespace casckit
