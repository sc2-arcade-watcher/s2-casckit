// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include "fixtures.h"
#include "required_set.h"

using casckit::isRequiredPackage;
using casckit::Locales;
using casckit::selectRequired;
using whiteout::storages::casc::MndxRecord;

TEST_CASE("isRequiredPackage") {
    const Locales english;
    for (const char* package :
         {"mods/a.sc2mod", "campaigns/b.sc2campaign", "mods/a.sc2mod/base.sc2data",
          "campaigns/b.sc2campaign/base.sc2maps", "mods/a.sc2mod/basefoo.sc2data",
          "mods/a.sc2mod/teen.sc2assets", "mods/a.sc2mod/enus.sc2data",
          "Mods\\A.SC2Mod\\enUS.SC2Assets", "mods/folder/a.sc2mod", "mods/base",
          "mods/a.stormmod", "mods/x/a.stormmod/base.stormdata", "mods/a.stormmod/enus.stormdata"}) {
        INFO(package);
        CHECK(isRequiredPackage(package, english));
    }
    for (const char* package :
         {"mods/a.sc2mod/dede.sc2data", "mods/a.stormmod/dede.stormdata", "campaigns/b.sc2campaign/frfr.sc2assets",
          "mods/a.sc2mod/xbase.sc2data", "mods/a.sc2mod/enus2.sc2data", "battle.net/base.sc2data",
          "versions.winarchive", "mods", "modsx/a.sc2mod", ""}) {
        INFO(package);
        CHECK_FALSE(isRequiredPackage(package, english));
    }
}

TEST_CASE("isRequiredPackage takes both locales") {
    const Locales mixed{"zhCN", "enUS"};
    CHECK(isRequiredPackage("mods/a.sc2mod/zhcn.sc2data", mixed));
    CHECK(isRequiredPackage("mods/a.sc2mod/enus.sc2data", mixed));
    CHECK_FALSE(isRequiredPackage("mods/a.sc2mod/dede.sc2data", mixed));
}

TEST_CASE("selectRequired takes more packages of a build with Battle.net/Battle.net.mpq") {
    std::vector<std::string> packages = {"mods/a.sc2mod/base.sc2data", "Mods/A.SC2Mod/Team.SC2Assets",
                                         "campaigns/b.sc2campaign/team.sc2assets",
                                         "mods/a.sc2mod/teams.sc2data", "versions.winarchive",
                                         "Battle.net\\Battle.net.mpq"};
    std::vector<MndxRecord> records;
    for (std::uint32_t i = 0; i < packages.size(); ++i) {
        MndxRecord r;
        r.cKey = keyNumber(static_cast<std::uint8_t>(i));
        r.eKey = keyNumber(static_cast<std::uint8_t>(100 + i));
        r.path = packages[i] + "/x";
        r.packageIndex = i;
        r.nameOffset = static_cast<std::uint32_t>(packages[i].size() + 1);
        records.push_back(r);
    }
    const auto contents = [&] {
        const auto set = selectRequired(packages, records, {});
        REQUIRE(set);
        CHECK(set->packages == set->files.size());
        std::vector<casckit::Key> keys;
        for (const auto& file : set->files)
            keys.push_back(file.cKey);
        return keys;
    };
    CHECK(contents() == std::vector{keyNumber(0), keyNumber(1), keyNumber(2), keyNumber(5)});
    packages.back() = "battle.net/other.mpq";
    CHECK(contents() == std::vector{keyNumber(0)});
}

static const std::vector<std::string> kPackages = {
    "mods/a.sc2mod", "mods/a.sc2mod/base.sc2data", "mods/a.sc2mod/enus.sc2data",
    "mods/a.sc2mod/dede.sc2data"};

/// @p file in package number @p package; its content is number @p content.
static MndxRecord record(std::uint32_t package, const std::string& file, std::uint8_t content) {
    MndxRecord r;
    r.cKey = keyNumber(content);
    r.eKey = keyNumber(static_cast<std::uint8_t>(100 + content));
    r.path = kPackages[package] + "/" + file;
    r.packageIndex = package;
    r.nameOffset = static_cast<std::uint32_t>(kPackages[package].size() + 1);
    return r;
}

TEST_CASE("selectRequired takes the files of required packages, each content once") {
    const std::vector<MndxRecord> records = {
        record(2, "text.txt", 5),         record(1, "data/a.xml", 3),
        record(1, "data/same.xml", 3),    record(1, "versions/x.bin", 6),
        record(1, "shaders/x.bin", 7),    record(1, "versions.txt", 4),
        record(1, "data/versions/y", 2),  record(3, "text.txt", 8),
    };
    const auto set = selectRequired(kPackages, records, {});
    REQUIRE(set);
    CHECK(set->packages == 3);
    CHECK(set->records == 5);
    REQUIRE(set->files.size() == 4);
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK(set->files[i].cKey == keyNumber(static_cast<std::uint8_t>(2 + i)));
        CHECK(set->files[i].eKey == keyNumber(static_cast<std::uint8_t>(102 + i)));
    }
}

TEST_CASE("selectRequired lists the unchecked files apart, each content once") {
    const std::vector<MndxRecord> records = {
        record(1, "shaders/b.bin", 7),     record(1, "versions/a.bin", 6),
        record(2, "Versions\\c.bin", 2),   record(2, "SHADERS/D.BIN", 3),
        record(1, "versions/copy.bin", 6), record(1, "shaders/copy.bin", 4),
        record(1, "data/a.xml", 4),        record(3, "versions/e.bin", 8),
        record(3, "shaders/e.bin", 9),
    };
    const auto set = selectRequired(kPackages, records, {});
    REQUIRE(set);
    CHECK(set->records == 1);
    REQUIRE(set->files.size() == 1);
    CHECK(set->files[0].cKey == keyNumber(4));
    const std::vector<std::uint8_t> contents = {2, 3, 6, 7};
    REQUIRE(set->unchecked.size() == contents.size());
    for (std::size_t i = 0; i < contents.size(); ++i) {
        CHECK(set->unchecked[i].cKey == keyNumber(contents[i]));
        CHECK(set->unchecked[i].eKey == keyNumber(static_cast<std::uint8_t>(100 + contents[i])));
    }
}

TEST_CASE("selectRequired reports an unchecked file without an EKey") {
    for (const char* file : {"versions/lost.bin", "shaders/lost.bin"}) {
        MndxRecord lost = record(1, file, 1);
        lost.eKey = {};
        const auto set = selectRequired(kPackages, std::vector{lost}, {});
        REQUIRE_FALSE(set);
        CHECK(set.error().ends_with(file));
    }
    MndxRecord other = record(3, "shaders/lost.bin", 1);
    other.eKey = {};
    CHECK(selectRequired(kPackages, std::vector{other}, {}));
}

TEST_CASE("selectRequired reports a required file without an EKey") {
    MndxRecord lost = record(1, "data/lost.xml", 1);
    lost.eKey = {};
    const auto set = selectRequired(kPackages, std::vector{lost}, {});
    REQUIRE_FALSE(set);
    CHECK(set.error().ends_with("mods/a.sc2mod/base.sc2data/data/lost.xml"));

    MndxRecord other = record(3, "text.txt", 1);
    other.eKey = {};
    CHECK(selectRequired(kPackages, std::vector{other}, {}));
}

TEST_CASE("selectRequired refuses records that do not fit the packages") {
    MndxRecord wrong = record(1, "a", 1);
    wrong.packageIndex = 4;
    CHECK_FALSE(selectRequired(kPackages, std::vector{wrong}, {}));
    wrong = record(1, "a", 1);
    wrong.nameOffset = 999;
    CHECK_FALSE(selectRequired(kPackages, std::vector{wrong}, {}));
}
