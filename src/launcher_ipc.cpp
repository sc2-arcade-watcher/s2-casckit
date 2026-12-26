// SPDX-License-Identifier: BSD-3-Clause
#include "launcher_ipc.h"

#include <atomic>

namespace casckit {
namespace {

// Offsets in bytes. What is not named here stays zero.
constexpr std::size_t kState = 0x20;
constexpr std::size_t kAnswer = 0x24;
constexpr std::size_t kLauncherPid = 0x28;
constexpr std::size_t kProtocol = 0x2c;
constexpr std::size_t kLaunchMode = 0x48;
constexpr std::size_t kCapability = 0x4c;
constexpr std::size_t kUnnamed = 0x54;

constexpr std::uint32_t kStateIdle = 0;
constexpr std::uint32_t kStateLauncherActive = 4;
constexpr std::uint32_t kMinusOne = 0xffffffff;

/// The client reads and writes the same memory.
/// https://en.cppreference.com/w/cpp/atomic/atomic_ref
std::atomic_ref<std::uint32_t> at(LauncherMemory memory, std::size_t offset) {
    return std::atomic_ref<std::uint32_t>(memory[offset / sizeof(std::uint32_t)]);
}

} // namespace

void requestStart(LauncherMemory memory, std::uint32_t launcherPid) {
    at(memory, kLauncherPid).store(launcherPid);
    at(memory, kProtocol).store(1);
    at(memory, kLaunchMode).store(0);
    at(memory, kCapability).store(kMinusOne); // With another value the client ends or restarts.
    at(memory, kUnnamed).store(kMinusOne);
    // Last: the client reads the rest when it sees this.
    at(memory, kState).store(kStateLauncherActive);
}

bool clientHasAnswered(LauncherMemory memory) {
    return at(memory, kAnswer).load() == 1;
}

void letClientGoOn(LauncherMemory memory) {
    at(memory, kAnswer).store(0);
}

bool handshakeIsOver(LauncherMemory memory) {
    return at(memory, kState).load() == kStateIdle;
}

} // namespace casckit
