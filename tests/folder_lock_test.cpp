// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <string>
#include <utility>

#include "fixtures.h"
#include "folder_lock.h"

namespace fs = std::filesystem;
using casckit::lockFolder;

TEST_CASE("a folder is locked as long as the lock lives") {
    const TempFolder temporary;
    const fs::path folder = temporary.path / "a";
    fs::create_directory(folder);
    fs::create_directory(temporary.path / "b");

    casckit::FolderLock kept;
    {
        auto lock = lockFolder(folder);
        REQUIRE(lock);
        const auto second = lockFolder(folder);
        REQUIRE_FALSE(second);
        CHECK(second.error().find("another casckit") != std::string::npos);
        CHECK_FALSE(lockFolder(temporary.path / "b" / ".." / "a"));
        CHECK(lockFolder(temporary.path / "b"));
        CHECK(fs::is_empty(folder));
        kept = std::move(*lock);
    }
    CHECK_FALSE(lockFolder(folder));
    kept = {};
    CHECK(lockFolder(folder));
}

TEST_CASE("a missing folder is not locked") {
    const TempFolder temporary;
    const auto lock = lockFolder(temporary.path / "missing");
    CHECK(lock);
    CHECK(lockFolder(temporary.path / "missing"));
}
