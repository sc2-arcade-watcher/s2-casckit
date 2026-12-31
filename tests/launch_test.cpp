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
#include "made_up_build.h"
#include "resolve.h"

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using casckit::LauncherMemory;

namespace {

void put(const fs::path& path, const std::string& content = "x") {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << content;
}

/// A program that can load maps has this in it.
const std::string kWithApi = "x SC2APIProtocol x";

/// A client that does its side of the handshake while the launcher waits.
struct FakeSystem final : casckit::ClientSystem {
    std::vector<std::uint32_t> block = std::vector<std::uint32_t>(LauncherMemory::extent);
    std::string memoryProblem;
    std::string startProblem;
    std::chrono::milliseconds answersAt = 300ms;
    std::optional<std::chrono::milliseconds> endsAt;
    bool finishes = true;
    std::chrono::milliseconds windowAt = 0ms;
    std::optional<std::chrono::milliseconds> messageAt;
    std::chrono::milliseconds messageUntil = 24h;

    std::optional<casckit::ClientProgram> started;
    std::chrono::milliseconds now = 0ms;
    bool goesOn = false;

    /// For a start into a map.
    std::string portProblem;
    std::chrono::milliseconds listensAt = 700ms;
    /// What it answers to each request. After these the connection is broken.
    std::vector<std::string> answers = {std::string("\x0a\x00\x98\x06\x02", 5),
                                        "\x12\x02\x08\x01\x98\x06\x03"};
    std::vector<std::string> requests;
    bool connected = false;

    std::uint32_t ownProcessId() override { return 77; }
    std::string memoryName;
    std::expected<LauncherMemory, std::string> createMemory(const std::string& name) override {
        memoryName = name;
        if (!memoryProblem.empty())
            return std::unexpected(memoryProblem);
        return LauncherMemory(block);
    }
    std::string start(const casckit::ClientProgram& client) override {
        // The request must be complete when the client starts. For a map there is none.
        const bool map = client.arguments.starts_with("-listen");
        CHECK(block[0x20 / 4] == (map ? 0u : 4u));
        CHECK(block[0x28 / 4] == (map ? 0u : 77u));
        if (startProblem.empty())
            started = client;
        return startProblem;
    }
    std::optional<std::uint32_t> exitCode() override {
        return endsAt && now >= *endsAt ? std::optional(47u) : std::nullopt;
    }
    casckit::ClientWindow window() override {
        if (now >= windowAt)
            return {casckit::ClientWindow::Kind::Game, ""};
        if (messageAt && now >= *messageAt && now < messageUntil)
            return {casckit::ClientWindow::Kind::Message, "no data"};
        return {};
    }
    std::expected<std::uint16_t, std::string> freePort() override {
        if (!portProblem.empty())
            return std::unexpected(portProblem);
        return std::uint16_t{4711};
    }
    bool connect(std::uint16_t port) override {
        CHECK(port == 4711);
        return connected = now >= listensAt && !exitCode();
    }
    std::expected<std::string, std::string> ask(const std::string& request) override {
        CHECK(connected);
        requests.push_back(request);
        if (requests.size() > answers.size())
            return std::unexpected("the connection broke");
        return answers[requests.size() - 1];
    }
    void disconnect() override { connected = false; }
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
        put(folder / "Versions/Base300/SC2_x64.exe", kWithApi);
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
    int launch(const std::vector<std::string>& more = {}) {
        const std::string install = folder.string();
        std::vector<std::string_view> args{install};
        args.insert(args.end(), more.begin(), more.end());
        return casckit::runLaunch(args, &system, out, err);
    }
    bool says(const std::string& text) const { return err.str().find(text) != std::string::npos; }
};

} // namespace

TEST_CASE("launch options") {
    CHECK(casckit::parseLaunchArgs({"a"})->folder == "a");
    CHECK(casckit::parseLaunchArgs({"--help"})->help);
    for (const std::vector<std::string_view>& bad :
         std::vector<std::vector<std::string_view>>{{},
                                                    {""},
                                                    {"a", "b"},
                                                    {"a", "--map"},
                                                    {"a", "--map", ""},
                                                    {"--map", "m"},
                                                    {"a", "--race", "zerg"},
                                                    {"a", "--level", "3"},
                                                    {"a", "--map", "m", "--race", "Human"},
                                                    {"a", "--map", "m", "--level", "0"},
                                                    {"a", "--map", "m", "--level", "11"},
                                                    {"a", "--map", "m", "--level", "3x"}})
        CHECK_FALSE(casckit::parseLaunchArgs(bad));
    const auto map =
        casckit::parseLaunchArgs({"--map", "m", "a", "--level", "10", "--race", "protoss"});
    REQUIRE(map);
    CHECK(map->map == "m");
    CHECK(map->folder == "a");
    CHECK(map->match.race == 3);
    CHECK(map->match.level == 10);
}

TEST_CASE("launch starts the client with its languages and ends") {
    Install i;
    REQUIRE(i.launch() == casckit::ExitOk);
    REQUIRE(i.system.started);
    CHECK(i.system.started->program == i.folder / "Versions/Base300/SC2_x64.exe");
    CHECK(i.system.memoryName == "StarCraft II IPC Mem");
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
    for (const std::uint32_t build : {300, 301}) {
        i.install(build);
        i.system = {};
        CHECK(i.launch() == casckit::ExitOk);
        REQUIRE(i.system.started);
        CHECK(i.system.started->program == fs::absolute(i.folder) / "Versions" /
                                               ("Base" + std::to_string(build)) / "SC2_x64.exe");
    }
    CHECK(i.err.str().empty());
}

TEST_CASE("launch never starts the program of another build") {
    Install i;
    i.install(302);
    std::vector<std::string> more;
    SECTION("to the login screen") {}
    SECTION("with a map") {
        put(i.folder / "a.SC2Map");
        more = {"--map", (i.folder / "a.SC2Map").string()};
    }
    CHECK(i.launch(more) == casckit::ExitFolder);
    CHECK(i.says("no SC2_x64.exe for build 302"));
    CHECK(i.says("casckit update"));
    CHECK_FALSE(i.system.started);
}

TEST_CASE("launch finds a program whose folder has another number than the build") {
    World w(kEnough);
    std::erase_if(w.programs, [](const InstallFile& file) { return file.path == kExePath; });
    const std::string path = "Versions/Base299/SC2_x64.exe";
    w.addProgram(path, "the program of 301", World::Place::Loose);
    w.addGameFile("mods/a.sc2mod/base.sc2data", "new in 301.xml", World::Place::Loose);
    w.publish(301);
    const TempFolder temporary;
    const fs::path folder = temporary.path / "game";
    const int code = w.run({folder.string(), "--build", "301", "--no-verify"});
    INFO(w.out.str() << w.err.str());
    REQUIRE(code == ExitOk);
    // Left from an older build, and nearer to the number of the installed one.
    put(folder / kExePath);

    FakeSystem system;
    const auto launch = [&] {
        w.err.str("");
        return runLaunch({folder.string()}, &system, w.out, w.err);
    };
    SECTION("as Blizzard's list says") {
        CHECK(launch() == ExitOk);
        INFO(w.err.str());
        REQUIRE(system.started);
        CHECK(system.started->program == fs::absolute(folder) / path);
    }
    SECTION("but not if it is missing") {
        fs::remove(folder / path);
        CHECK(launch() == ExitFolder);
        CHECK(contains(w.err.str(), "casckit update"));
        CHECK_FALSE(system.started);
    }
}

TEST_CASE("launch starts Heroes of the Storm, but no maps in it") {
    World w(kEnough);
    w.publishHeroes(301);
    const TempFolder temporary;
    const std::string folder = (temporary.path / "game").string();
    REQUIRE(w.run({folder, "--product", "hero", "--no-verify"}) == ExitOk);
    FakeSystem system;
    CHECK(runLaunch({folder}, &system, w.out, w.err) == ExitOk);
    REQUIRE(system.started);
    CHECK(system.memoryName == "Heroes of the Storm IPC Mem");
    CHECK(system.started->program ==
          fs::absolute(folder) / "Versions/Base301/HeroesOfTheStorm_x64.exe");

    system = {};
    put(temporary.path / "a.SC2Map");
    CHECK(runLaunch({folder, "--map", (temporary.path / "a.SC2Map").string()}, &system, w.out,
                    w.err) == ExitUsage);
    CHECK(contains(w.err.str(), "only for StarCraft II"));
    CHECK_FALSE(system.started);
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
    CHECK(i.launch() == casckit::ExitFolder);
    CHECK_FALSE(i.system.started);
}

TEST_CASE("launch without the program files says how to get them back") {
    Install i;
    SECTION("no program") { fs::remove(i.folder / "Versions/Base300/SC2_x64.exe"); }
    SECTION("only a newer program") { i.install(299); }
    SECTION("no Versions") { fs::remove_all(i.folder / "Versions"); }
    SECTION("no Support64") { fs::remove_all(i.folder / "Support64"); }
    CHECK(i.launch() == casckit::ExitFolder);
    CHECK(i.says("casckit update"));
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

TEST_CASE("launch waits for the client's window") {
    Install i;
    SECTION("it opens late") {
        i.system.windowAt = 25s;
        CHECK(i.launch() == casckit::ExitOk);
        CHECK(i.system.now == 25s);
        CHECK(i.err.str().empty());
    }
    SECTION("a message goes away by itself") {
        i.system.windowAt = 25s;
        i.system.messageAt = 12s;
        i.system.messageUntil = 13s;
        CHECK(i.launch() == casckit::ExitOk);
        CHECK(i.err.str().empty());
    }
    SECTION("it does not open") {
        i.system.windowAt = 1h;
        CHECK(i.launch() == casckit::ExitOk);
        CHECK(i.says("warning: the client runs, but has not opened a window"));
        CHECK(i.system.now < 2min);
    }
    CHECK(i.out.str().ends_with("\nstarted\n"));
}

TEST_CASE("launch reports that the client shows only a message") {
    Install i;
    i.system.windowAt = 1h;
    SECTION("at once") { i.system.messageAt = 1s; }
    SECTION("late") { i.system.messageAt = 30s; }
    CHECK(i.launch() == casckit::ExitNotStarted);
    INFO(i.err.str());
    CHECK(i.says("the client shows only a message: no data"));
    CHECK(i.system.now < 40s);
    CHECK(i.out.str().find("started") == std::string::npos);
}

TEST_CASE("launch reports a client that ends before it opens a window") {
    Install i;
    i.system.windowAt = 1h;
    i.system.endsAt = 20s;
    CHECK(i.launch() == casckit::ExitNotStarted);
    CHECK(i.says("ended with code 47 before it opened a window"));
}

TEST_CASE("launch --map refuses a client that cannot be told to load one") {
    Install i;
    const fs::path map = i.temporary.path / "a.SC2Map";
    put(map);
    const fs::path program = i.folder / "Versions/Base300/SC2_x64.exe";
    put(program, "x SC2APIProtoco");
    CHECK(i.launch({"--map", map.string()}) == casckit::ExitBuildNotUsable);
    CHECK(i.says("5.0.1.300 cannot load a map"));
    CHECK_FALSE(i.system.started);
    CHECK(i.launch() == casckit::ExitOk);

    // Wherever it is in the program.
    for (const std::size_t before : {0, (1 << 20) - 14, (1 << 20) - 5, 1 << 20, 3'000'000}) {
        INFO(before);
        i.system = {};
        put(program, std::string(before, 'x') + "SC2APIProtocol");
        CHECK(i.launch({"--map", map.string()}) == casckit::ExitOk);
    }
}

TEST_CASE("launch --map loads a map and leaves the client alone") {
    Install i;
    const fs::path map = i.temporary.path / "my map.SC2Map";
    put(map);
    fs::create_directory(i.temporary.path / "x");
    const std::string other = (map.parent_path() / "x" / ".." / map.filename()).string();
    REQUIRE(i.launch({"--map", other, "--race", "zerg", "--level", "7"}) == casckit::ExitOk);
    REQUIRE(i.system.started);
    CHECK(i.system.started->arguments ==
          "-listen 127.0.0.1:4711 -LocaleIdData plPL -LocaleIdAssets enUS");
    CHECK(i.system.now == 1s);
    const casckit::Match match{map.string(), 2, 7};
    CHECK(i.system.requests == std::vector{casckit::createGameRequest(match),
                                           casckit::joinGameRequest(match)});
    CHECK_FALSE(i.system.connected);
    CHECK(i.out.str().find("map           " + map.string() + "\n") != std::string::npos);
    CHECK(i.out.str().find("\nstarted\n") != std::string::npos);
    CHECK(i.err.str().empty());
}

TEST_CASE("launch --map refuses what is not a map file before it starts anything") {
    Install i;
    fs::path map = i.temporary.path / "a.SC2Map";
    std::string reason;
    SECTION("nothing") { reason = "there is no such file"; }
    SECTION("a map saved as a folder") {
        fs::create_directory(map);
        reason = "it is a folder";
    }
#ifndef _WIN32
    SECTION("a path that the client cannot take") {
        map = i.temporary.path / std::string(200, 'a') / std::string(60, 'b');
        put(map);
        reason = "too long";
    }
#endif
    CHECK(i.launch({"--map", map.string()}) == casckit::ExitBuildNotUsable);
    CHECK(i.says(reason));
    CHECK_FALSE(i.system.started);
}

TEST_CASE("launch --map says why there is no match") {
    Install i;
    const fs::path map = i.temporary.path / "a.SC2Map";
    put(map);
    int code = casckit::ExitNotStarted;
    std::string reason;
    std::size_t requests = 0;
    SECTION("no port") { reason = i.system.portProblem = "no port"; }
    SECTION("the client does not start") { reason = i.system.startProblem = "not allowed"; }
    SECTION("it ends before it listens") {
        i.system.endsAt = 300ms;
        reason = "ended with code 47 before it could load the map";
    }
    SECTION("it shows only a message") {
        i.system.listensAt = i.system.windowAt = 1h;
        i.system.messageAt = 1s;
        reason = "the client shows only a message: no data";
    }
    SECTION("it never listens") {
        i.system.listensAt = 1h;
        reason = "the client takes no requests";
    }
    SECTION("it refuses the map") {
        i.system.answers = {"\x0a\x0b\x08\x02\x12\x07no file\x98\x06\x01", "", ""};
        code = casckit::ExitBuildNotUsable;
        reason = "the client refuses the map: no file";
        requests = 2;
    }
    SECTION("it cannot open the map") {
        i.system.answers[1] = "\x12\x02\x10\x06\x98\x06\x01";
        code = casckit::ExitBuildNotUsable;
        reason = "the client refuses the map: error 6";
        requests = 3;
    }
    SECTION("the connection breaks") {
        i.system.answers.pop_back();
        reason = "the connection broke while it loaded the map";
        requests = 2;
    }
    SECTION("it crashes") {
        i.system.answers.pop_back();
        i.system.endsAt = 1200ms;
        reason = "ended with code 47 while it loaded the map";
        requests = 2;
    }
    CHECK(i.launch({"--map", map.string()}) == code);
    INFO(i.err.str());
    CHECK(i.says(reason));
    CHECK(i.system.requests.size() == requests);
    // The client is not left with a black window.
    if (code == casckit::ExitBuildNotUsable)
        CHECK(i.system.requests.back() == casckit::quitRequest());
    CHECK(i.out.str().find("started") == std::string::npos);
}

TEST_CASE("launch without Windows") {
    std::ostringstream out, err;
    CHECK(casckit::runLaunch({"folder"}, nullptr, out, err) == casckit::ExitUsage);
    CHECK(err.str().find("only the Windows program") != std::string::npos);
    CHECK(casckit::runLaunch({"--help"}, nullptr, out, err) == casckit::ExitOk);
}
