// SPDX-License-Identifier: BSD-3-Clause
#include "made_up_build.h"

#include <whiteout/storages/casc/blte_decoder.h>
#include <whiteout/storages/casc/encoding_editor.h>
#include <whiteout/storages/casc/store_verify.h>

#include "folder_lock.h"
#include "launch.h"
#include "ngdp_text.h"
#include "overlay.h"
#include "store_read.h"
#include "update.h"

namespace {

const std::string kUnits = "mods/a.sc2mod/base.sc2data/units.xml";

/// An install, and a folder with files to put over it.
struct Install {
    World w{kEnough};
    TempFolder temporary;
    fs::path folder = temporary.path / "game";
    fs::path files = temporary.path / "files";

    Install() {
        REQUIRE(w.run({folder.string(), "--no-verify"}) == ExitOk);
        fs::create_directory(files);
    }
    void put(const std::string& path, const std::string& content) {
        fs::create_directories((files / path).parent_path());
        std::ofstream(files / path, std::ios::binary) << content;
    }
    int overlay(std::vector<std::string> more = {}) {
        const std::string install = folder.string();
        if (more.empty())
            more.push_back(files.string());
        Args args{install};
        args.insert(args.end(), more.begin(), more.end());
        w.out.str("");
        w.err.str("");
        return runOverlay(args, w.out, w.err, w.environment);
    }
    bool says(const std::string& text) const {
        return contains(w.out.str() + w.err.str(), text);
    }
    std::string info() const { return textOf(readFile(folder / ".build.info")); }
    std::string buildConfig() const { return readInstalled(folder)->buildConfig; }
    bool verifies() const {
        return casc::verifyStore(folder.string()).ok();
    }
};

/// The tables that the client would use, read as it does.
struct Active {
    StoreReader store;
    ConfigText config;
    Bytes table;
    casc::EncodingEditor encoding;
    casc::MndxCatalog root;

    static Bytes read(const StoreReader& store, const Key& eKey) {
        const auto blob = store.read(eKey);
        REQUIRE(blob);
        return *casc::decodeBlte(*blob);
    }
    static Active open(const fs::path& folder) {
        StoreReader store = *StoreReader::open(folder);
        const std::string key = readInstalled(folder)->buildConfig;
        const Bytes text =
            readFile(folder / "SC2Data/config" / key.substr(0, 2) / key.substr(2, 2) / key);
        REQUIRE(md5Hex(text) == key);
        ConfigText config = ConfigText::parse(textOf(text));
        const auto keys = config.words("encoding");
        const auto sizes = config.words("encoding-size");
        const Bytes table = read(store, *keyFromHex(keys[1]));
        CHECK(md5Hex(table) == keys[0]);
        CHECK(std::to_string(table.size()) == sizes[0]);
        CHECK(std::to_string(store.read(*keyFromHex(keys[1]))->size()) == sizes[1]);
        auto encoding = casc::EncodingEditor::open(table);
        REQUIRE(encoding);
        CHECK(encoding->validate());
        const Key rootKey = *keyFromHex(config.value("root").value());
        const Bytes root = read(store, encoding->findFile(rootKey)->blobs.front().eKey);
        CHECK(md5(root) == rootKey);
        auto catalog = casc::MndxCatalog::open(root, {});
        REQUIRE(catalog);
        return {std::move(store), std::move(config), table, std::move(*encoding),
                std::move(*catalog)};
    }
    /// The content of a file, or "" if the root does not have it.
    std::string content(const std::string& path) const {
        for (const casc::MndxRecord& record : root.records())
            if (record.path == path) {
                const auto file = encoding.findFile(record.cKey);
                REQUIRE(file);
                CHECK(file->fileSize == record.size);
                const Bytes bytes = read(store, file->blobs.front().eKey);
                CHECK(md5(bytes) == record.cKey);
                return textOf(bytes);
            }
        return "";
    }
};

/// The number of entries in each page of one half of an encoding table with 1 KiB pages.
struct Pages {
    std::size_t count = 0;
    std::size_t partlyFilled = 0; ///< Of those before the last one.
};
Pages pagesOf(const Bytes& table, std::size_t at, std::size_t count, std::size_t row) {
    Pages pages{count, 0};
    for (std::size_t page = 0; page + 1 < count; ++page) {
        const std::size_t lastRow = at + page * 1024 + (1024 / row - 1) * row;
        if (std::all_of(table.begin() + static_cast<std::ptrdiff_t>(lastRow),
                        table.begin() + static_cast<std::ptrdiff_t>(lastRow + row),
                        [](std::uint8_t byte) { return byte == 0; }))
            ++pages.partlyFilled;
    }
    return pages;
}

} // namespace

TEST_CASE("overlay options") {
    const auto good = parseOverlayArgs({"game", "files", "--dry-run"});
    REQUIRE(good);
    CHECK(good->folder == "game");
    CHECK(good->files == "files");
    CHECK(good->dryRun);
    CHECK(parseOverlayArgs({"game", "--remove"})->remove);
    CHECK(parseOverlayArgs({"--help"})->help);
    for (const Args& bad : std::vector<Args>{{},
                                             {"game"},
                                             {"--remove"},
                                             {"game", "files", "--remove"},
                                             {"game", "--remove", "--dry-run"},
                                             {"a", "b", "c"},
                                             {"a", "b", "--force"},
                                             {"a", ""}})
        CHECK_FALSE(parseOverlayArgs(bad));
}

TEST_CASE("the package of a new file is its last folder with a game extension") {
    CHECK(packageOf("mods/x.sc2mod/DocumentInfo") == "mods/x.sc2mod");
    CHECK(packageOf("Mods/X.SC2Mod/Base.SC2Data/GameData/A.xml") == "Mods/X.SC2Mod/Base.SC2Data");
    CHECK(packageOf("mods/x.y.sc2mod/a.xml") == "mods/x.y.sc2mod");
    CHECK(packageOf("mods/x.sc2mod").empty()); // A packed mod.
    CHECK(packageOf("mods/x/a.xml").empty());
    CHECK(packageOf("mods/x.sc2/a.xml").empty());
    CHECK(packageOf("mods/x.sc2mod2/a.xml").empty());
    CHECK(packageOf("a.xml").empty());
}

TEST_CASE("overlay replaces and adds files") {
    Install i;
    const std::string before = i.info();
    const std::string original = i.buildConfig();
    // Another case than in the game. On Windows, folders that differ only in that are one.
    i.put("mods/A.sc2mod/Base.SC2Data/UNITS.xml", "stronger units");
    i.put("mods/new.sc2mod/DocumentInfo", "about the mod");
    i.put("mods/new.sc2mod/base.sc2data/GameData/Unit.xml", "a new unit");
    i.put("mods/new.sc2mod/base.sc2data/copy.xml", "a new unit");
    i.put("mods/A.sc2mod/Base.SC2Data/same.txt", "file7");
    const int code = i.overlay();
    INFO(i.w.out.str() << i.w.err.str());
    REQUIRE(code == ExitOk);
    CHECK(i.says("replaced      mods/A.sc2mod/Base.SC2Data/UNITS.xml\n"));
    CHECK(i.says("added         mods/new.sc2mod/DocumentInfo\n"));
    CHECK(i.says("depend on file:mods\\new.sc2mod load it"));
    CHECK_FALSE(i.says("file:mods\\A.sc2mod"));
    CHECK(i.says("only offline"));
    CHECK(i.verifies());

    {
        const Active active = Active::open(i.folder);
        CHECK(active.content(kUnits) == "stronger units");
        CHECK(active.content("mods/new.sc2mod/documentinfo") == "about the mod");
        CHECK(active.content("mods/new.sc2mod/base.sc2data/gamedata/unit.xml") == "a new unit");
        CHECK(active.content("mods/new.sc2mod/base.sc2data/copy.xml") == "a new unit");
        CHECK(active.content("mods/a.sc2mod/base.sc2data/same.txt") == "file7");
        CHECK(active.content("mods/a.sc2mod/base.sc2data/file8") == "file8");
        CHECK(active.root.findPackage("mods/new.sc2mod"));
        CHECK(active.root.findPackage("mods/new.sc2mod/base.sc2data"));
        // All else in the config is Blizzard's.
        ConfigText config = active.config;
        const ConfigText old = ConfigText::parse(textOf(
            readFile(i.folder / "SC2Data/config" / original.substr(0, 2) / original.substr(2, 2) /
                     original)));
        for (const char* key : {"root", "encoding", "encoding-size"})
            REQUIRE(config.set(key, *old.value(key)));
        CHECK(config.text() == old.text());
    }
    std::string info = i.info();
    const std::string changed = i.buildConfig();
    CHECK(changed != original);
    info.replace(info.find(changed), 32, original);
    CHECK(info == before);

    SECTION("a second run writes nothing") {
        const auto size = [&] {
            std::uintmax_t total = 0;
            for (const auto& entry : fs::recursive_directory_iterator(i.folder / "SC2Data"))
                total += entry.is_regular_file() ? entry.file_size() : 0;
            return total;
        };
        const auto once = size();
        CHECK(i.overlay() == ExitOk);
        CHECK(i.says("to write      0.0 MB"));
        CHECK(size() == once);
    }
    SECTION("another overlay takes its place") {
        fs::remove_all(i.files);
        i.put("mods/a.sc2mod/base.sc2data/file8", "eight");
        REQUIRE(i.overlay() == ExitOk);
        const Active active = Active::open(i.folder);
        CHECK(active.content(kUnits) == "units.xml");
        CHECK(active.content("mods/a.sc2mod/base.sc2data/file8") == "eight");
        CHECK(active.content("mods/new.sc2mod/documentinfo").empty());
        CHECK(i.verifies());
    }
    SECTION("it can be removed") {
        REQUIRE(i.overlay({"--remove"}) == ExitOk);
        CHECK(i.says("removed"));
        CHECK(i.info() == before);
        CHECK(Active::open(i.folder).content(kUnits) == "units.xml");
        CHECK(i.verifies());
        CHECK(i.overlay({"--remove"}) == ExitOk);
        CHECK(i.says("there is no overlay"));
        // And put back.
        REQUIRE(i.overlay() == ExitOk);
        CHECK(i.buildConfig() == changed);
        CHECK(i.verifies());
    }
    SECTION("update refuses the install and says how to go on") {
        i.w.addProgram("Versions/Base301/SC2_x64.exe", "newer program", World::Place::Loose);
        i.w.addGameFile("mods/a.sc2mod/base.sc2data", "new in 301.xml", World::Place::Loose);
        i.w.publish(301);
        i.w.setLive(301);
        CHECK(i.w.run({i.folder.string()}, runUpdate) == ExitFolder);
        CHECK(i.says("overlay --remove"));
        REQUIRE(i.overlay({"--remove"}) == ExitOk);
        CHECK(i.w.run({i.folder.string()}, runUpdate) == ExitOk);
        // The new build can have an overlay as well.
        CHECK(i.overlay() == ExitOk);
        CHECK(Active::open(i.folder).content(kUnits) == "stronger units");
    }
}

TEST_CASE("overlay replaces a file whose encoding it cannot write") {
    Install i;
    i.put("mods/a.sc2mod/base.sc2data/file1", "one");
    REQUIRE(i.overlay() == ExitOk);
    const Active active = Active::open(i.folder);
    CHECK(active.content("mods/a.sc2mod/base.sc2data/file1") == "one");
    const auto blob = active.encoding.findFile(md5(bytesOf("one")))->blobs.front();
    CHECK(active.encoding.eSpec(blob.eSpec) == "n");
    CHECK(i.verifies());
}

TEST_CASE("overlay leaves no partly filled page in the encoding table") {
    Install i;
    // Spread over the whole table by their hashes.
    for (int n = 0; n < 60; ++n)
        i.put("mods/new.sc2mod/file" + std::to_string(n), "content " + std::to_string(n));
    REQUIRE(i.overlay() == ExitOk);
    const Active active = Active::open(i.folder);
    const Bytes& table = active.table;
    const auto number = [&](std::size_t at) {
        return std::size_t{table[at]} << 24 | std::size_t{table[at + 1]} << 16 |
               std::size_t{table[at + 2]} << 8 | table[at + 3];
    };
    const std::size_t cPages = number(9);
    const std::size_t ePages = number(13);
    const std::size_t specs = number(18);
    const std::size_t cAt = 22 + specs + 32 * cPages;
    const std::size_t eAt = cAt + 1024 * cPages + 32 * ePages;
    // Rows of 38 and 25 bytes: a page is full if it has 26 or 40 of them.
    const Pages byCKey = pagesOf(table, cAt, cPages, 38);
    const Pages byEKey = pagesOf(table, eAt, ePages, 25);
    CHECK(byCKey.count > 10);
    CHECK(byCKey.partlyFilled == 0);
    CHECK(byEKey.count > 5);
    CHECK(byEKey.partlyFilled == 0);
    // The description of the table's own parts has their new sizes.
    const std::string end = textOf(Bytes(
        table.begin() + static_cast<std::ptrdiff_t>(eAt + 1024 * ePages), table.end()));
    CHECK(end == "b:{22=n," + std::to_string(specs) + "=n," + std::to_string(32 * cPages) + "=n," +
                     std::to_string(1024 * cPages) + "=n," + std::to_string(32 * ePages) + "=n," +
                     std::to_string(1024 * ePages) + "=n,*=n}");
}

TEST_CASE("overlay --dry-run writes nothing") {
    Install i;
    const std::string before = i.info();
    const auto count = [&] {
        return std::distance(fs::recursive_directory_iterator(i.folder), {});
    };
    const auto files = count();
    i.put(kUnits, "stronger units");
    CHECK(i.overlay({i.files.string(), "--dry-run"}) == ExitOk);
    CHECK(i.says("replaced      " + kUnits));
    CHECK(i.info() == before);
    CHECK(count() == files);
}

TEST_CASE("overlay refuses files that the game cannot have") {
    Install i;
    const std::string before = i.info();
    std::string reason;
    SECTION("no files") { reason = "it has no files"; }
    SECTION("an empty file") {
        i.put(kUnits, "");
        reason = "it is empty";
    }
    SECTION("outside of a mod") {
        i.put("mods/units.xml", "x");
        reason = "must be inside a mod folder";
    }
    SECTION("a packed mod") {
        i.put("mods/packed.SC2Mod", "MPQ");
        reason = "have to be unpacked";
    }
    SECTION("in place of an encrypted file") {
        i.put("mods/a.sc2mod/base.sc2data/file2", "x");
        reason = "is encrypted";
    }
    SECTION("the content of a file that is not installed") {
        i.put(kUnits, "german, which is longer.txt");
        reason = "same content that is not installed";
    }
#ifndef _WIN32
    SECTION("a path that is too long") { // For Windows too, without a setting.
        std::string path = "mods/new.sc2mod";
        for (int n = 0; n < 6; ++n)
            path += "/" + std::string(50, 'a');
        i.put(path, "x");
        reason = "too long";
    }
    SECTION("the same path twice") {
        i.put("mods/new.sc2mod/A.xml", "x");
        i.put("mods/new.sc2mod/a.xml", "y");
        reason = "the same path";
    }
    SECTION("the same path with a backslash") {
        i.put("mods/new.sc2mod/b/a.xml", "x");
        i.put("mods/new.sc2mod/b\\a.xml", "y");
        reason = "the same path";
    }
    SECTION("a link to a folder") {
        fs::create_directory_symlink(i.folder, i.files / "link");
        reason = "it is not a file";
    }
#endif
    if (reason.empty())
        return;
    CHECK(i.overlay() == ExitBuildNotUsable);
    INFO(i.w.out.str() << i.w.err.str());
    CHECK(i.says(reason));
    CHECK(i.info() == before);
}

TEST_CASE("overlay refuses an install that it cannot work with") {
    Install i;
    i.put(kUnits, "stronger units");
    SECTION("no install") {
        fs::remove_all(i.folder);
        CHECK(i.overlay() == ExitFolder);
    }
    SECTION("no folder with files") {
        CHECK(i.overlay({(i.files / "missing").string()}) == ExitBuildNotUsable);
    }
    SECTION("a stopped update") {
        auto marker = *readMarker(i.folder);
        marker.version = "5.0.0.299";
        REQUIRE(writeMarker(i.folder, marker).empty());
        CHECK(i.overlay() == ExitFolder);
        CHECK(i.says("casckit update"));
    }
    SECTION("a missing build config") {
        const std::string key = i.buildConfig();
        fs::remove(i.folder / "SC2Data/config" / key.substr(0, 2) / key.substr(2, 2) / key);
        CHECK(i.overlay() == ExitDamaged);
    }
    SECTION("damaged game data") {
        for (const auto& entry : fs::directory_iterator(i.folder / "SC2Data/data"))
            if (entry.path().extension() != ".idx")
                fs::resize_file(entry.path(), 600);
        CHECK(i.overlay() == ExitDamaged);
    }
    SECTION("one that another casckit works on") {
        const std::string before = i.info();
        const auto lock = lockFolder(i.folder);
        CHECK(i.overlay() == ExitFolder);
        CHECK(i.says("another casckit"));
        CHECK(i.overlay({"--remove"}) == ExitFolder);
        CHECK(i.info() == before);
        CHECK(i.overlay({i.files.string(), "--dry-run"}) == ExitOk);
    }
    SECTION("a full disk") {
        i.w.environment.space = [](const fs::path&) { return 1000; };
        const std::string before = i.info();
        CHECK(i.overlay() == ExitFolder);
        CHECK(i.says("not enough free space"));
        CHECK(i.info() == before);
    }
}
