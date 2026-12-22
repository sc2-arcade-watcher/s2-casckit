# s2-casckit

An unofficial command-line tool that installs the StarCraft II client as a local CASC store from Blizzard's public content
delivery network, adds custom mods or replaces shipped files in that store, verifies it, and starts the client.

> **Status: planning.** No release yet. The format rules it relies on are published in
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

## Planned commands

| Command | Does |
|---|---|
| `casckit resolve` | ask the version server for the live build (pinned builds as fallback) |
| `casckit install` | download the executable and the client's offline required file set into a new store |
| `casckit overlay` | add new mod packages or replace shipped files (new root manifest, ENCODING entries, build config) |
| `casckit verify` | check a store against the client's format rules |
| `casckit launch` | start the client the way the Battle.net app does (local launcher handshake; Windows, or inside Wine) |

Built in C++ on [WhiteoutLib](https://github.com/FernandoS27/WhiteoutLib) (BSD-3-Clause; its notices will ship with the
binaries).

## License

BSD-3-Clause, see [LICENSE](LICENSE).
