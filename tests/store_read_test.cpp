// SPDX-License-Identifier: BSD-3-Clause
#include "made_up_build.h"
#include "store_read.h"

namespace {

fs::path anIdx(const fs::path& folder) {
    for (const auto& entry : fs::directory_iterator(folder / "SC2Data/data"))
        if (entry.path().extension() == ".idx")
            return entry.path();
    return {};
}

} // namespace

TEST_CASE("StoreReader reads every blob of a store") {
    World w(kEnough);
    const TempFolder folder;
    REQUIRE(w.run({folder.path.string(), "--no-verify"}) == ExitOk);
    const auto store = StoreReader::open(folder.path);
    REQUIRE(store);
    int read = 0;
    for (const auto& [content, eKey] : w.eKeyOf) {
        if (!store->has(eKey))
            continue;
        ++read;
        const auto blob = store->read(eKey);
        REQUIRE(blob);
        CHECK(*blob == makeBlob({content}).bytes);
    }
    CHECK(read >= kEnough);
    CHECK_FALSE(store->has(keyNumber(9)));
    CHECK_FALSE(store->read(keyNumber(9)));

    // The same first nine bytes are all that the index can tell.
    Key similar = w.eKeyOf["units.xml"];
    similar[15] ^= 1;
    CHECK(store->has(similar));
    CHECK_FALSE(store->read(similar));

    SECTION("but not a cut off data file") {
        fs::resize_file(folder.path / "SC2Data/data/data.000", 600);
        CHECK_FALSE(store->read(w.eKeyOf["units.xml"]));
    }
    SECTION("only the newest index counts, and it must be good") {
        const fs::path idx = anIdx(folder.path);
        std::string newer = idx.filename().string();
        newer.replace(2, 8, "000000ff");
        std::ofstream(idx.parent_path() / newer) << "x";
        CHECK_FALSE(StoreReader::open(folder.path));
    }
    SECTION("a missing index file") {
        fs::remove(anIdx(folder.path));
        CHECK_FALSE(StoreReader::open(folder.path));
    }
    SECTION("a record count beyond the file") {
        const fs::path idx = anIdx(folder.path);
        std::fstream file(idx, std::ios::binary | std::ios::in | std::ios::out);
        file.seekp(35);
        file.put('\x7f');
        file.close();
        CHECK_FALSE(StoreReader::open(folder.path));
    }
}

TEST_CASE("StoreReader needs a store") {
    const TempFolder folder;
    CHECK_FALSE(StoreReader::open(folder.path));
}
