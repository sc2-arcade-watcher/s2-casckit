// SPDX-License-Identifier: BSD-3-Clause
#include "output.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <ostream>

namespace casckit {

std::string jsonString(std::string_view text) {
    std::string json = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            json += '\\';
            json += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            json += "\\u00";
            json += "0123456789abcdef"[c >> 4];
            json += "0123456789abcdef"[c & 15];
        } else {
            json += c;
        }
    }
    return json + '"';
}

std::string megabytes(std::uint64_t bytes) {
    std::array<char, 32> text{};
    std::snprintf(text.data(), text.size(), "%.1f MB", static_cast<double>(bytes) / 1e6);
    return text.data();
}

void ProgressLine::update(std::uint64_t done, std::uint64_t total, Clock::time_point now) {
    if (!out_ || (last_ && now - *last_ < std::chrono::seconds(1)))
        return;
    last_ = now;
    std::string line = what_ + " " + megabytes(done) + " of " + megabytes(total);
    const std::size_t length = line.size();
    line.resize(std::max(length, width_), ' ');
    width_ = length;
    *out_ << '\r' << line << std::flush;
}

void ProgressLine::clear() {
    if (width_ > 0)
        *out_ << '\r' << std::string(width_, ' ') << '\r' << std::flush;
    width_ = 0;
}

} // namespace casckit
