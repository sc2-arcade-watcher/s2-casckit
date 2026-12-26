// SPDX-License-Identifier: BSD-3-Clause
//
// The launcher's side of the handshake that the client expects at its start. It goes through a
// block of shared memory that the client looks for by name. This is only what is written into and
// read from that block; launch.cpp gets the memory from Windows. The format is described in
// https://github.com/sc2-arcade-watcher/sc2-file-format-docs (launcher-ipc.md).
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace casckit {

inline constexpr std::size_t kLauncherMemoryBytes = 0x10000;

/// The whole block, which starts with zeros, as numbers in the byte order of the computer.
using LauncherMemory = std::span<std::uint32_t, kLauncherMemoryBytes / sizeof(std::uint32_t)>;

/// Ask for a plain start, without a map or mods. @p launcherPid is the calling process.
void requestStart(LauncherMemory memory, std::uint32_t launcherPid);

/// Whether the client has read the request. It then waits for letClientGoOn().
bool clientHasAnswered(LauncherMemory memory);

void letClientGoOn(LauncherMemory memory);

/// Whether the client is done with the handshake, after letClientGoOn().
bool handshakeIsOver(LauncherMemory memory);

} // namespace casckit
