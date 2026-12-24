// SPDX-License-Identifier: BSD-3-Clause
//
// Texts that several commands print.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <string_view>

namespace casckit {

/// @p text in quotes, escaped for JSON.
std::string jsonString(std::string_view text);

/// Such as "26246.5 MB".
std::string megabytes(std::uint64_t bytes);

/// One line on a terminal that is written over at most once a second.
class ProgressLine {
public:
    using Clock = std::chrono::steady_clock;

    /// @p what is the word in front of the numbers. Nothing is printed if @p out is null.
    ProgressLine(std::string what, std::ostream* out) : what_(std::move(what)), out_(out) {}
    ~ProgressLine() { clear(); }
    ProgressLine(const ProgressLine&) = delete;
    ProgressLine& operator=(const ProgressLine&) = delete;

    void update(std::uint64_t done, std::uint64_t total, Clock::time_point now = Clock::now());
    /// Remove the line, so that other text can follow.
    void clear();

private:
    std::string what_;
    std::ostream* out_;
    std::optional<Clock::time_point> last_;
    std::size_t width_ = 0;
};

} // namespace casckit
