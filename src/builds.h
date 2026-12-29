// SPDX-License-Identifier: BSD-3-Clause
//
// `casckit builds`: the builds that can be installed.
#pragma once

#include <iosfwd>
#include <string_view>
#include <vector>

#include "http.h"
#include "pins.h"

namespace casckit {

/// Run the command and return its exit code. The version server is only asked which builds are live;
/// without its answer the list is printed as it is in @p pins.
int runBuilds(const std::vector<std::string_view>& args, HttpClient& http,
              const std::vector<PinList>& pins, std::ostream& out, std::ostream& err);

} // namespace casckit
