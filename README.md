# s2-casckit

An unofficial command-line tool that installs the StarCraft II client as a local CASC store from Blizzard's public content
delivery network, adds custom mods or replaces shipped files in that store, verifies it, and starts the client.

> **Status: early development.** `casckit resolve` works; the other commands are planned. No release yet.
> The format rules it relies on are published in
> [sc2-file-format-docs](https://github.com/sc2-arcade-watcher/sc2-file-format-docs) (`casc-local-store.md`, `ngdp-casc.md`,
> `encoding-table.md`, `blte.md`, `mndx-root.md`).

## What it is — and is not

- **Unofficial.** Not affiliated with, endorsed by or supported by Blizzard Entertainment. StarCraft and Battle.net are
  trademarks of Blizzard Entertainment, Inc.
- **Ships no game files.** Every game file, the client executable included, is downloaded by its content hash from
  Blizzard's own CDN and checked against that hash. This repository and its releases contain no Blizzard data or code.
- **Does not modify the client.** The signed executable is used as downloaded: no patching, no injection, no anti-tamper
  or protection bypass. Custom content is delivered only through the store's own data files.
- **Your account, your licence.** Using the game remains subject to Blizzard's End User License Agreement and terms of
  use; online play needs your own Battle.net account. Offline use is limited to what the client itself allows.

## Commands

| Command | Does | Status |
|---|---|---|
| `casckit resolve` | ask the version server for the live build (pinned builds as fallback) | works |
| `casckit install` | download the executable and the client's offline required file set into a new store | planned |
| `casckit overlay` | add new mod packages or replace shipped files (new root manifest, ENCODING entries, build config) | planned |
| `casckit verify` | check a store against the client's format rules | planned |
| `casckit launch` | start the client the way the Battle.net app does (local launcher handshake; Windows, or inside Wine) | planned |

### `casckit resolve`

```
$ casckit resolve
build         5.0.17.98370 (live)
build config  bb10ee62e9cf3678dfa74233d5657757
CDN config    de36748846d0782e2463277e452e8e1b (149 archives)
server        https://level3.ssl.blizzard.com/tpr/sc2
server        https://us.cdn.blizzard.com/tpr/sc2
```

Both config files are downloaded and checked against their keys; no game data is. If the version server does not answer, or
the live configs fail the check, the newest build pinned in [`pins/s2c.json`](pins/s2c.json) is used and the reason is
printed. `--check-pin` asks whether every file the pinned builds need is still offered. `--json` prints JSON, and
`casckit resolve --help` lists the other options and the exit codes.

## Build

Needs CMake 3.25, a C++23 compiler (tested: GCC 16, Visual Studio 2022 and 2026) and, on Linux, the libcurl headers.

```
git clone --recursive https://github.com/sc2-arcade-watcher/s2-casckit
cd s2-casckit
cmake --preset release
cmake --build --preset release
ctest --preset release
```

The program is `build/release/casckit` (`build\release\Release\casckit.exe` with the Visual Studio generator). The tests
download Catch2; `-DCASCKIT_BUILD_TESTS=OFF` leaves them out.

Built in C++ on [WhiteoutLib](https://github.com/FernandoS27/WhiteoutLib) (BSD-3-Clause; its notices will ship with the
binaries).

## License

BSD-3-Clause, see [LICENSE](LICENSE).
