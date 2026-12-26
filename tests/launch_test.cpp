// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "fixtures.h"
#include "folder_lock.h"
#include "install_folder.h"
#include "launch.h"
#include "resolve.h"

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using casckit::LauncherMemory;

namespace {

void put(const fs::path& path) {
    fs::create_directories(path.parent_path());
    std::ofstream(path) << "x";
}

/// A client that does its side of the handshake while the launcher waits.
struct FakeSystem final : casckit::ClientSystem {
    std::vector<std::uint32_t> block = std::vector<std::uint32_t>(LauncherMemory::extent);
    std::string memoryProblem;
    std::string startProblem;
    std::chrono::milliseconds answersAt = 300ms;
    std::optional<std::chrono::milliseconds> endsAt;
    bool finishes = true;

    std::optional<casckit::ClientProgram> started;
    std::chrono::milliseconds now = 0ms;
    bool goesOn = false;

    std::uint32_t ownProcessId() override { return 77; }
    std::expected<LauncherMemory, std::string> createMemory() override {
        if (!memoryProblem.empty())
            return std::unexpected(memoryProblem);
        return LauncherMemory(block);
    }
    std::string start(const casckit::ClientProgram& client) override {
        // The request must be complete when the client starts.
        CHECK(block[0x20 / 4] == 4);
        CHECK(block[0x28 / 4] == 77);
        if (startProblem.empty())
            started = client;
        return startProblem;
    }
    std::optional<std::uint32_t> exitCode() override {
        return endsAt && now >= *endsAt ? std::optional(47u) : std::nullopt;
    }
    void wait(std::chrono::milliseconds time) override {
        now += time;
        std::uint32_t& state = block[0x20 / 4];
        std::uint32_t& answer = block[0x24 / 4];
        if (state == 4 && now >= answersAt) {
            answer = 1;
            state = 5;
        } else if (state == 5 && answer == 0) {
            goesOn = true;
            if (finishes)
                state = 0;
        }
    }
};

struct Install {
    TempFolder temporary;
    fs::path folder = temporary.path / "Star Craft";
    FakeSystem system;
    std::ostringstream out, err;

    explicit Install(std::uint32_t build = 300) {
        put(folder / "Support64/a.dll");
        put(folder / "Versions/Base300/SC2_x64.exe");
        install(build);
    }
    void install(std::uint32_t build) {
        const casckit::InstallMarker marker{build,
                                            "5.0.1." + std::to_string(build),
                                            "0123456789abcdef0123456789abcdef",
                                            "fedcba9876543210fedcba9876543210",
                                            "plPL",
                                            "enUS"};
        REQUIRE(casckit::writeMarker(folder, marker).empty());
        std::ofstream(folder / ".build.info", std::ios::binary)
            << casckit::buildInfoText(marker, "tpr/sc2", casckit::offlineServers());
    }
    int launch() { return casckit::runLaunch({folder.string()}, &system, out, err); }
    bool says(const std::string& text) const { return err.str().find(text) != std::string::npos; }
};

} // namespace

TEST_CASE("launch options") {
    CHECK(casckit::parseLaunchArgs({"a"})->folder == "a");
    CHECK(casckit::parseLaunchArgs({"--help"})->help);
    for (const std::vector<std::string_view>& bad :
         std::vector<std::vector<std::string_view>>{{}, {""}, {"a", "b"}, {"a", "--map"}})
        CHECK_FALSE(casckit::parseLaunchArgs(bad));
}

TEST_CASE("launch starts the client with its languages and ends") {
    Install i;
    REQUIRE(i.launch() == casckit::ExitOk);
    REQUIRE(i.system.started);
    CHECK(i.system.started->program == i.folder / "Versions/Base300/SC2_x64.exe");
    CHECK(i.system.started->workingFolder == i.folder / "Support64");
    CHECK(i.system.started->arguments == "-LocaleIdData plPL -LocaleIdAssets enUS");
    CHECK(i.system.goesOn);
    CHECK(i.system.now == 300ms + 10s);
    CHECK(i.out.str() == "build         5.0.1.300\n"
                         "locales       plPL texts, enUS voices\n"
                         "program       " +
                             fs::path("Versions/Base300/SC2_x64.exe").make_preferred().string() +
                             "\n"
                         "started\n");
    CHECK(i.err.str().empty());
}

TEST_CASE("launch starts the program of the installed build") {
    Install i;
    put(i.folder / "Versions/Base250/SC2_x64.exe");
    put(i.folder / "Versions/Base301/SC2_x64.exe");
    fs::create_directories(i.folder / "Versions/Base302");
    put(i.folder / "Versions/Base30x/SC2_x64.exe");
    put(i.folder / "Versions/Shared/SC2_x64.exe");
    const auto startedBuild = [&](std::uint32_t installed) {
        i.install(installed);
        i.system = {};
        i.err.str("");
        CHECK(i.launch() == casckit::ExitOk);
        return i.system.started ? i.system.started->build : 0;
    };
    CHECK(startedBuild(300) == 300);
    CHECK(startedBuild(301) == 301);
    CHECK(i.err.str().empty());
    // The program can be from an older build than the game data.
    CHECK(startedBuild(302) == 301);
    CHECK(i.says("the program is from build 301"));
}

TEST_CASE("launch says that an install with an overlay works only offline") {
    Install i;
    CHECK(i.launch() == casckit::ExitOk);
    CHECK(i.out.str().find("only offline") == std::string::npos);
    std::ifstream in(i.folder / ".build.info", std::ios::binary);
    std::string info{std::istreambuf_iterator<char>(in), {}};
    in.close();
    info.replace(info.find("0123456789abcdef"), 4, "ffff");
    std::ofstream(i.folder / ".build.info", std::ios::binary) << info;
    i.system = {};
    CHECK(i.launch() == casckit::ExitOk);
    CHECK(i.out.str().find("only offline") != std::string::npos);
}

TEST_CASE("launch refuses a folder without a whole install") {
    Install i;
    SECTION("no install") { fs::remove_all(i.folder); }
    SECTION("unfinished") {
        fs::remove(i.folder / ".build.info");
        CHECK(i.launch() == casckit::ExitFolder);
        CHECK(i.says("not finished"));
    }
    SECTION("no program") { fs::remove(i.folder / "Versions/Base300/SC2_x64.exe"); }
    SECTION("only a newer program") { i.install(299); }
    SECTION("no Versions") { fs::remove_all(i.folder / "Versions"); }
    SECTION("no Support64") { fs::remove_all(i.folder / "Support64"); }
    CHECK(i.launch() == casckit::ExitFolder);
    CHECK_FALSE(i.system.started);
}

TEST_CASE("launch waits for no other casckit") {
    Install i;
    {
        const auto lock = casckit::lockFolder(i.folder);
        CHECK(i.launch() == casckit::ExitFolder);
        CHECK(i.says("another casckit"));
        CHECK_FALSE(i.system.started);
    }
    CHECK(i.launch() == casckit::ExitOk);
}

TEST_CASE("launch says why the client does not run") {
    Install i;
    SECTION("it runs already") {
        i.system.memoryProblem = "is already running";
        CHECK(i.launch() == casckit::ExitNotStarted);
        CHECK(i.says("is already running"));
        CHECK_FALSE(i.system.started);
    }
    SECTION("it cannot be started") {
        i.system.startProblem = "not allowed";
        CHECK(i.launch() == casckit::ExitNotStarted);
        CHECK(i.says("not allowed"));
    }
    SECTION("it ends before the handshake") {
        i.system.endsAt = 200ms;
        CHECK(i.launch() == casckit::ExitNotStarted);
        CHECK(i.says("ended with code 47 before it answered"));
    }
    SECTION("it never answers") {
        i.system.answersAt = 1h;
        CHECK(i.launch() == casckit::ExitNotStarted);
        CHECK(i.says("has not answered for a minute"));
        CHECK(i.system.now == 60s);
    }
    SECTION("it answers and ends") {
        i.system.endsAt = 5s;
        CHECK(i.launch() == casckit::ExitNotStarted);
        CHECK(i.says("ended with code 47 soon after its start"));
    }
    CHECK(i.out.str().find("started") == std::string::npos);
}

TEST_CASE("launch warns if the client leaves the handshake open") {
    Install i;
    i.system.finishes = false;
    CHECK(i.launch() == casckit::ExitOk);
    CHECK(i.says("warning"));
}

TEST_CASE("launch without Windows") {
    std::ostringstream out, err;
    CHECK(casckit::runLaunch({"folder"}, nullptr, out, err) == casckit::ExitUsage);
    CHECK(err.str().find("only the Windows program") != std::string::npos);
    CHECK(casckit::runLaunch({"--help"}, nullptr, out, err) == casckit::ExitOk);
}
