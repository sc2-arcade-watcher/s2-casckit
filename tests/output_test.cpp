// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <sstream>

#include "output.h"

using namespace casckit;

TEST_CASE("JSON strings are escaped") {
    CHECK(jsonString("a\"b\\c\nd") == "\"a\\\"b\\\\c\\u000ad\"");
}

TEST_CASE("the progress line is written at most once a second") {
    using namespace std::chrono_literals;
    std::ostringstream out;
    const ProgressLine::Clock::time_point start{};
    {
        ProgressLine line("checked", &out);
        line.update(1'000'000, 20'000'000, start);
        CHECK(out.str() == "\rchecked 1.0 MB of 20.0 MB");
        line.update(2'000'000, 20'000'000, start + 999ms);
        CHECK(out.str() == "\rchecked 1.0 MB of 20.0 MB");
        out.str("");
        line.update(3'000'000, 20'000'000, start + 1s);
        CHECK(out.str() == "\rchecked 3.0 MB of 20.0 MB");
        out.str("");
        // A shorter text covers the longer one before it.
        line.update(3'000'000, 9'000'000, start + 2s);
        CHECK(out.str() == "\rchecked 3.0 MB of 9.0 MB ");
        out.str("");
    }
    CHECK(out.str() == "\r" + std::string(24, ' ') + "\r");
}

TEST_CASE("without a terminal there is no progress line") {
    ProgressLine line("checked", nullptr);
    line.update(1, 2);
    line.clear();
}
