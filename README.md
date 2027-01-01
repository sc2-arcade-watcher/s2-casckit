# s2-casckit

An unofficial command-line tool that installs the StarCraft II client as a local CASC store from Blizzard's public content
delivery network, adds custom mods or replaces shipped files in that store, verifies it, and starts the client. It installs
Heroes of the Storm too.

> **Status: early development.** All commands below work. Packages for Windows and Linux are on the
> [Releases page](https://github.com/sc2-arcade-watcher/s2-casckit/releases).
> The format rules it relies on are published in
> [sc2-file-format-docs](https://github.com/sc2-arcade-watcher/sc2-file-format-docs) (`casc-local-store.md`, `ngdp-casc.md`,
> `encoding-table.md`, `blte.md`, `mndx-root.md`).

## What it is — and is not

- **Three products.** casckit installs the global client (`s2`, the default), the one that Blizzard publishes for China (`s2c`)
  or the one of the public test (`s2t`), each in any language. Logging in with the unmodified client has not been tested with
  any of them; an English client of the China product does not offer the China region.
- **Heroes of the Storm as well.** It has the same engine and formats: `hero` is the global product, `herot` the public test.
  `overlay` and `launch --map` are only for StarCraft II. An install has been checked with `verify`, but its client has not
  been started yet.
- **Unofficial.** Not affiliated with, endorsed by or supported by Blizzard Entertainment. StarCraft, Heroes of the
  Storm and Battle.net are trademarks of Blizzard Entertainment, Inc.
- **Ships no game files.** Every game file, the client executable included, is downloaded by its content hash from
  Blizzard's own CDN and checked against that hash. This repository and its releases contain no Blizzard data or code.
- **Does not modify the client.** The signed executable is used as downloaded: no patching, no injection, no anti-tamper
  or protection bypass. Custom content is delivered only through the store's own data files.
- **Your account, your licence.** Using the game remains subject to Blizzard's End User License Agreement and terms of
  use; online play needs your own Battle.net account. Offline use is limited to what the client itself allows.

## Commands

| Command | Does | Status |
|---|---|---|
| `casckit builds` | list the builds that can be installed, of all products | works |
| `casckit resolve` | ask the version server for the live build (pinned builds as fallback) | works |
| `casckit install` | download the executable and the client's offline required file set into a new store | works |
| `casckit update` | bring an install to another build, downloading only what it lacks | works |
| `casckit overlay` | add new mod packages or replace shipped files (new root manifest, ENCODING entries, build config) | works |
| `casckit verify` | check a store against the client's format rules | works |
| `casckit launch` | start the client the way the Battle.net app does, or directly into a map (Windows only) | works |

### `casckit builds`

```
$ casckit builds --product s2t
s2t (public test)
  5.0.17.98274  live
  5.0.16.97337
  5.0.16.97172
  ...
```

Lists the builds that `install` and `update` take with `--product` and `--build`: the live ones, and older ones that Blizzard
still offered at the end of 2026. The oldest of StarCraft II is 5.0.2.81102, and 4.13.0.80669 of the test client, both from
2020. `--json` prints JSON.

`--all` adds the builds that Blizzard no longer offers, as far as they are known (more than 600), and says how it stands with
each: *needs a mirror* (`install --mirror`, for those who have copies of its files), *needs a mirror, incomplete* (the same, but
the map editor or another file that the game may do without is gone), *not available* (no copy of something it needs is known),
*encrypted* or *older format* (from before StarCraft II 3.0; casckit cannot install those). The lists are
[`pins/sc2-known.txt`](pins/sc2-known.txt) and [`pins/hero-known.txt`](pins/hero-known.txt), as of December 2026. They hold keys
only; casckit neither offers the files nor says where they are, and an install checks what is really there.

### `casckit resolve`

```
$ casckit resolve
product       s2 (global)
build         5.0.17.98745 (live)
build config  7a5f5cc89bdea88ce578d43e6834dd26
CDN config    de36748846d0782e2463277e452e8e1b (149 archives)
server        https://level3.ssl.blizzard.com/tpr/sc2
server        https://us.cdn.blizzard.com/tpr/sc2
```

Both config files are downloaded and checked against their keys; no game data is. If the version server does not answer, or
the live configs fail the check, the newest build listed in [`pins/sc2.json`](pins/sc2.json) is used and the reason is
printed. `--check-pin` asks whether the listed builds are still offered. `--json` prints JSON, and `casckit resolve --help`
lists the other options and the exit codes.

### `casckit install`

```
$ casckit install --dry-run
product       s2 (global)
build         5.0.17.98745 (live)
locales       enUS texts, enUS voices
game data     189659 files of 1100 packages, 26245.5 MB
programs      124 files, 343.0 MB
to download   26986.3 MB
```

`casckit install <folder>` downloads the client into a new or empty folder: the programs, that is `Versions`, `Support64` and
`Support/BlizzardBrowser`, and the game data that the client needs to start offline, for one language of texts and one of
voices (`--text-locale`, `--asset-locale`). `--product s2c` takes the client for China instead of the global one, and `--build`
an older [build](#casckit-builds). `--dry-run` only shows what that is; the download includes small gaps between files in
Blizzard's archives. At least 1 GiB must stay free.

If it is interrupted, run it again with the same folder. It goes on with the same build and languages, which it keeps in
`casckit-install.txt`, and downloads only what is missing. A finished install is never changed; `casckit update` does that.

- Every download is checked against its key, and all game data is read again at the end (`--no-verify` leaves that out). What
  Blizzard's https servers no longer have is asked for over plain http, but only if it can be checked this way.
- Files that Blizzard has dropped can come from folders on your computer: `--mirror <folder>`, also more than once. Such a
  folder is laid out like Blizzard's servers below `tpr/sc2` (`data/ab/cd/<key>`, `config`, `patch`), and is tried first; its
  files are checked like downloads. `--dry-run` shows how much comes from there. casckit does not offer such files.
- Parts of an old build may be nowhere any more. If the game needs them, the install stops before it writes anything and names
  them. It goes on, says so, and notes it in `casckit-install.txt` if only the map editor, a shader cache or one of the lists
  `size`, `patch-index` and `patch` is missing. Four old builds from such a folder have been started offline: 4.11.3.77661,
  5.0.13.92440 and 5.0.15.95248 up to the login screen and into a map, and 3.0.5.39117 up to its login screen. Others have
  not been started yet. The `download` list counts as needed: 4.8.4.73286 without it hung before its login screen.
- Without its patch config the client does not start, and for some builds, such as 5.0.15.95248, no server has that file any
  more. casckit then writes a build config of its own next to Blizzard's: a copy without the lines for the missing files.
  The client uses it; all other files are Blizzard's. `casckit-install.txt` names both. Presumably such an install works only
  offline, like one with an overlay.
- The client is given no server to download from, so what is not installed, such as other languages, is missing in the game.
  With `--servers blizzard` it can fetch missing files itself, but it then contacts Blizzard at every start, and can hang
  there if a firewall drops the connection.
- The client starts offline up to its login screen, which is bound to Battle.net services by default: the login form is a web
  page shown by `Support/BlizzardBrowser`, and "Play Offline" asks for an earlier login. Logging in on an install made by
  casckit has not been tested yet. A single map can be played without it, with [`launch --map`](#casckit-launch). A later
  change is meant to support third-party servers, and to go directly to the offline menus; how is still to be decided.
- Other program files, such as the rest of `Support`, are left out; what needs them has not been tested.
- A slow connection only takes longer: a request is given up when nothing has arrived for about a minute.

`--client-files-only` downloads only the programs. Run again, it fetches what is missing or damaged. The game data cannot be
added to such a folder later.

### `casckit update`

`casckit update <folder>` brings an install that casckit made to the live build, or to the one named with `--build`, which
can also be an older one. It downloads only what the install lacks; languages, product and `--servers` stay as they were.
With `--product` it changes the product: most files are the same in all of them. An install made by casckit 0.1.0, which
had China as the default, stays with China until then. Close the game first: only on Windows does casckit notice that it is
running.

`.build.info`, which names the build, is replaced last. If the update is interrupted, the install still has its old build;
run the command again to go on. Data of the old build is not deleted, so the folder grows with every update.

If the install already has that build, its program files are checked, and those that are missing or damaged are downloaded
again. Game data that an older casckit left out is added, but damaged game data is not repaired;
[`casckit verify`](#casckit-verify) finds it. `--mirror` works as for `install`. Installs of casckit 0.1.0 with a build up to
5.0.15.95841 lack a small file, the patch config, without which the client does not start:
`casckit update <folder> --build <n>` with the installed build adds it.

Installs of the Battle.net app are refused, and so are installs whose game data somebody has changed.

### `casckit overlay`

```
$ casckit overlay "StarCraft II" my-files
installed     5.0.17.98370
replaced      mods/liberty.sc2mod/base.sc2data/GameData/UnitData.xml
added         mods/my.sc2mod/base.sc2data/GameData/UnitData.xml
added         mods/my.sc2mod/DocumentInfo
to write      60.9 MB
new mod       only maps and mods that depend on file:mods\my.sc2mod load it
done; this install now works only offline
```

Copies the files of a folder into the game data of an install that casckit made. Each file must have its path in the game: one
that the game has is replaced, every other one is added. New files must be inside a mod, as a folder: packed `.SC2Mod` files
have to be unpacked. `--dry-run` only shows what would be added and replaced. Close the game first.

- Each run starts from Blizzard's files and takes the place of the overlay of an earlier run. `--remove` goes back to
  Blizzard's files, which are never changed.
- An install with an overlay works only offline: Blizzard's servers end the session just after the login.
- `casckit update` refuses such an install; remove the overlay first, and add it again after the update.
- Each run with changed files takes about 61 MB more, for new copies of the game's file tables. It is not freed
  again, and after about 230 such runs the store has no room for another.
- Replacing files has been tested in the game with GameData XML, game texts, a screen layout (`.SC2Layout`), and textures of
  the same size and format as the original. New textures of other sizes, used by that layout, work too. Files that Blizzard
  has encrypted, a part of the Nova missions, cannot be replaced.

### `casckit verify`

```
$ casckit verify "StarCraft II"
good          2 configs, 152 indexes, 189771 files
listed        189773 records in 16 .idx files, 0 journal slots
no checksum   1 patch manifests
not checked   the program files (Versions, Support64, Support)
damaged-blob: SC2Data/data/data.023: ef4f0878fecf26fd93 at 173619300: chunk 1 does not match its MD5
result        damaged, 1 problem
```

Reads all game data in an install folder and checks that every file its index lists is there and matches its checksum, and
that all is laid out the way the client needs it. A file that the index does not list is not noticed as missing, and the
program files are not checked. Nothing is changed, but do not run it while the game is running.
`--json` prints JSON; the exit code is 0 for a good store, 6 for a damaged one and 7 if something could not be read.

### `casckit launch`

```
> casckit launch "StarCraft II"
build         5.0.17.98370
locales       enUS texts, enUS voices
program       Versions\Base98370\SC2_x64.exe
started
```

Starts the client of an install that casckit made, without the Battle.net app and in the installed languages. It gets as far as
the login screen, see [above](#casckit-install). The command ends when the client has run for ten seconds and
shows its window; the client goes on. If it does not start, or shows only a message box, the exit code is 8 and the reason is
printed.

Only the Windows program can do this. It needs a desktop session with graphics: started over SSH or from a service, the client
ends at once. Starting the real client inside Wine has not been tested.

```
> casckit launch "StarCraft II" --map "maps\My Map.SC2Map" --race zerg --level 5
```

Starts a match on that map against one computer opponent, without a login; the command ends when the match runs. Levels go
from 1, very easy, to 10; 8 and more cheat. The map must be one `.SC2Map` file, not a folder. It can use mods that were added
with `casckit overlay`. If the client says that dependencies "are no longer available", such a mod is not in the install.

- It uses the client's own interface for programs, which Blizzard has [published](https://github.com/Blizzard/s2client-proto)
  and which only programs on the same computer can reach. It stays open while the client runs.
- 3.0.5.39117 does not have that interface yet, so `--map` is refused there. All builds from 4.1.2 on that were looked at have
  it.
- The screen can stay black after a match, instead of the score screen: close the client with Alt+F4.
- Do not use Restart in the menu of the game, which crashes the client. Run the command again.
- The menus, the campaign, lobbies of custom games and everything online are not reached this way.

## Build

Needs CMake 3.25, a C++23 compiler (tested: GCC 13 and 16, Visual Studio 2022 and 2026) and, on Linux, the libcurl headers.

```
git clone --recursive https://github.com/sc2-arcade-watcher/s2-casckit
cd s2-casckit
cmake --preset release
cmake --build --preset release
ctest --preset release
```

The program is `build/release/casckit` (`build\release\Release\casckit.exe` with the Visual Studio generator). The tests
download Catch2; `-DCASCKIT_BUILD_TESTS=OFF` leaves them out.

With the preset `standalone` instead of `release`, the program also runs on computers without the compiler's runtime; on
Linux it then loads the system's libcurl when it needs it. `cmake --install build/standalone --prefix <folder>` puts it into
a folder together with the license texts that must go with it.

## License

BSD-3-Clause, see [LICENSE](LICENSE). The library it uses, WhiteoutLib, is BSD-3-Clause too; its notices are in
[THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

Game files, and names, paths, hashes and build numbers quoted from them, belong to their owners and are not covered by this
license.
