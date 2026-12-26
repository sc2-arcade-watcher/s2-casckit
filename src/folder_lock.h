// SPDX-License-Identifier: BSD-3-Clause
//
// Keeps two runs of casckit from changing the same install folder at once: each would take the new
// data files of the other for its own.
#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <utility>

namespace casckit {

/// Holds the lock on a folder as long as it lives. The system frees it if the program dies.
class FolderLock {
public:
    FolderLock() = default;
    explicit FolderLock(std::intptr_t handle) : handle_(handle) {}
    FolderLock(FolderLock&& other) noexcept : handle_(std::exchange(other.handle_, kNone)) {}
    FolderLock& operator=(FolderLock&& other) noexcept {
        std::swap(handle_, other.handle_);
        return *this;
    }
    ~FolderLock();

private:
    static constexpr std::intptr_t kNone = -1;
    std::intptr_t handle_ = kNone;
};

/// Lock @p folder, without waiting. Nothing is written into it. A folder that is missing, or that is
/// on a file system without locks, gives an object that holds nothing.
/// @return The lock, or a message for the user if another run has it.
std::expected<FolderLock, std::string> lockFolder(const std::filesystem::path& folder);

} // namespace casckit
