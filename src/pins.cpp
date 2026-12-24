// SPDX-License-Identifier: BSD-3-Clause
#include "pins.h"

#include <algorithm>

namespace casckit {

const Pin* PinList::find(std::uint32_t build) const {
    const auto it = std::ranges::find(builds, build, &Pin::build);
    return it == builds.end() ? nullptr : &*it;
}

const Cdn* PinList::findCdn(std::string_view region) const {
    const auto it = std::ranges::find(cdns, region, &PinnedCdn::region);
    return it == cdns.end() ? nullptr : &it->cdn;
}

const std::vector<PinList>& builtInPins() {
    static const std::vector<PinList> lists = {
#include "pins_data.inc"
    };
    return lists;
}

} // namespace casckit
