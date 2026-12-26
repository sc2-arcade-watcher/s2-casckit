// SPDX-License-Identifier: BSD-3-Clause
#include "folder_lock.h"

#include <system_error>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "md5.h"
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace casckit {
namespace {

std::unexpected<std::string> locked() {
    return std::unexpected<std::string>("another casckit is working on it; wait until it is done");
}

} // namespace

#ifdef _WIN32

FolderLock::~FolderLock() {
    if (handle_ != kNone)
        CloseHandle(reinterpret_cast<HANDLE>(handle_));
}

std::expected<FolderLock, std::string> lockFolder(const std::filesystem::path& folder) {
    std::error_code error;
    const std::filesystem::path path = std::filesystem::canonical(folder, error);
    if (error)
        return FolderLock();
    // A name cannot have a '\' in it.
    const std::u8string text = path.u8string();
    const std::string hash = md5Hex(std::vector<std::uint8_t>(text.begin(), text.end()));
    const std::wstring name = L"Global\\casckit-" + std::wstring(hash.begin(), hash.end());
    // https://learn.microsoft.com/windows/win32/api/synchapi/nf-synchapi-createmutexw
    // It is locked while the name exists. Nobody has to own the mutex.
    const HANDLE mutex = CreateMutexW(nullptr, FALSE, name.c_str());
    const DWORD result = GetLastError();
    if (!mutex) {
        if (result == ERROR_ACCESS_DENIED) // Another user has it.
            return locked();
        return FolderLock();
    }
    if (result == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return locked();
    }
    return FolderLock(reinterpret_cast<std::intptr_t>(mutex));
}

#else

FolderLock::~FolderLock() {
    if (handle_ != kNone)
        close(static_cast<int>(handle_));
}

std::expected<FolderLock, std::string> lockFolder(const std::filesystem::path& folder) {
    const int file = open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (file < 0)
        return FolderLock();
    // https://man7.org/linux/man-pages/man2/flock.2.html
    if (flock(file, LOCK_EX | LOCK_NB) != 0) {
        const bool taken = errno == EWOULDBLOCK;
        close(file);
        if (taken)
            return locked();
        return FolderLock();
    }
    return FolderLock(file);
}

#endif

} // namespace casckit
