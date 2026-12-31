// SPDX-License-Identifier: BSD-3-Clause
#include "launch.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <ostream>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <windows.h>

#include <winhttp.h>
#endif

#include "build_files.h"
#include "client_files.h"
#include "folder_lock.h"
#include "product.h"
#include "resolve.h"
#include "store_fill.h"

namespace casckit {
namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;

constexpr std::string_view kHelp = R"(usage: casckit launch <folder>
       casckit launch <folder> --map <file> [--race <r>] [--level <n>]

Start the client in an install folder, without the Battle.net app, in the
languages that are installed. The command ends when the client has run for ten
seconds and shows its window; the client goes on.

The client starts up to its login screen. With --map it starts a match on that
map instead, against the computer and without a login, and the command ends when
the match runs. Only the Windows program can do this.

  --map <file>   a map of StarCraft II, as one .SC2Map file
  --race <r>     your race: terran, zerg, protoss or random (default: random)
  --level <n>    how strong the computer is, 1 to 10; 8 and more cheat
                 (default: 3)
  --help         print this text

exit codes: 0 ok, 2 usage, or not the Windows program, 4 the map cannot be used,
            5 folder not usable, 8 the client did not start, ended at once, or
            shows only a message
)";

constexpr auto kStep = 100ms;
constexpr auto kAnswerTime = 60s;
/// A client that does not like the handshake answers it, and ends some seconds later.
constexpr auto kWatchTime = 10s;
constexpr auto kConnectStep = 500ms;
constexpr auto kListenTime = 3min;
constexpr auto kWindowTime = 60s;
/// A message box that is gone after this time does not count.
constexpr auto kMessageTime = 2s;

/// In the order of the client's numbers for them, which start at 1.
constexpr std::array<std::string_view, 4> kRaces = {"terran", "zerg", "protoss", "random"};
/// The client's limit for a path, with its end mark.
constexpr std::size_t kMapPathSize = 260;

/// All of @p text as a number.
std::optional<std::uint32_t> number(std::string_view text) {
    std::uint32_t value = 0;
    const char* const end = text.data() + text.size();
    const auto [stop, error] = std::from_chars(text.data(), end, value);
    if (error != std::errc() || stop != end)
        return std::nullopt;
    return value;
}

std::string endedText(std::uint32_t code) {
    return "the client ended with code " + std::to_string(static_cast<std::int32_t>(code));
}

/// The problem if a message box is all that the client shows. That is how old clients say that game
/// data is missing, and they go on running.
std::string messageProblem(ClientSystem& system) {
    if (system.window().kind != ClientWindow::Kind::Message)
        return {};
    system.wait(kMessageTime);
    const ClientWindow window = system.window();
    return window.kind == ClientWindow::Kind::Message
               ? "the client shows only a message: " + window.message
               : "";
}

/// Whether the client in @p program has the interface that --map needs, which 3.0.5 did not have.
/// The name of its messages is in the program then.
bool canLoadMaps(const fs::path& program) {
    constexpr std::string_view kName = "SC2APIProtocol";
    std::ifstream in(program, std::ios::binary);
    std::string text;
    std::string part(1 << 20, '\0');
    while (in.read(part.data(), static_cast<std::streamsize>(part.size())), in.gcount() > 0) {
        text.append(part, 0, static_cast<std::size_t>(in.gcount()));
        if (text.contains(kName))
            return true;
        text.erase(0, text.size() - std::min(text.size(), kName.size() - 1));
    }
    return false;
}

/// Start @p client, take it through the handshake, and wait for its window.
/// @return An empty string, or why it does not run.
std::string startClient(const ClientProgram& client, LauncherMemory memory, ClientSystem& system,
                        std::ostream& err) {
    requestStart(memory, system.ownProcessId());
    if (std::string problem = system.start(client); !problem.empty())
        return problem;

    for (auto waited = 0ms; !clientHasAnswered(memory); waited += kStep) {
        if (const auto code = system.exitCode())
            return endedText(*code) + " before it answered";
        if (waited >= kAnswerTime)
            return "the client has not answered for a minute; it may still be running";
        system.wait(kStep);
    }
    letClientGoOn(memory);

    bool over = false;
    for (auto waited = 0ms; waited < kWatchTime; waited += kStep) {
        system.wait(kStep);
        over = over || handshakeIsOver(memory);
        if (const auto code = system.exitCode())
            return endedText(*code) + " soon after its start; it may have started itself again";
    }
    if (!over)
        err << "casckit: warning: the client runs, but did not finish the handshake\n";

    for (auto waited = 0ms; system.window().kind != ClientWindow::Kind::Game; waited += kStep) {
        if (std::string problem = messageProblem(system); !problem.empty())
            return problem;
        if (const auto code = system.exitCode())
            return endedText(*code) + " before it opened a window";
        if (waited >= kWindowTime) {
            err << "casckit: warning: the client runs, but has not opened a window for a minute\n";
            break;
        }
        system.wait(kStep);
    }
    return {};
}

/// The path of @p map as the client wants it, or why it cannot be used. The client looks into the
/// file itself.
std::expected<std::string, std::string> mapPath(const fs::path& map) {
    std::error_code error;
    const fs::file_status status = fs::status(map, error);
    if (status.type() == fs::file_type::not_found)
        return std::unexpected("there is no such file");
    if (fs::is_directory(status))
        return std::unexpected("it is a folder; save the map as one .SC2Map file");
    if (!fs::is_regular_file(status))
        return std::unexpected("it is not a file that can be read");
    fs::path whole = fs::absolute(map, error).lexically_normal();
    if (error)
        return std::unexpected(error.message());
    std::string path = utf8(whole.make_preferred());
    if (path.size() >= kMapPathSize)
        return std::unexpected("its path is too long for the client");
    return path;
}

/// Start @p client, let it load @p match, and leave it alone.
std::expected<void, ResolveError> startMatch(ClientProgram client, const Match& match,
                                             ClientSystem& system, std::ostream& out) {
    const auto notStarted = [](std::string problem) {
        return std::unexpected(ResolveError{ExitNotStarted, std::move(problem)});
    };
    const auto port = system.freePort();
    if (!port)
        return notStarted(port.error());
    client.arguments = "-listen 127.0.0.1:" + std::to_string(*port) + " " + client.arguments;
    if (std::string problem = system.start(client); !problem.empty())
        return notStarted(std::move(problem));

    for (auto waited = 0ms; !system.connect(*port); waited += kConnectStep) {
        if (const auto code = system.exitCode())
            return notStarted(endedText(*code) + " before it could load the map");
        if (std::string problem = messageProblem(system); !problem.empty())
            return notStarted(std::move(problem));
        if (waited >= kListenTime)
            return notStarted("the client takes no requests; it may still be running");
        system.wait(kConnectStep);
    }
    out << "loading       the map; this can take a minute" << std::endl;

    for (const auto& [request, problemOf] :
         {std::pair(createGameRequest(match), &createGameProblem),
          std::pair(joinGameRequest(match), &joinGameProblem)}) {
        const auto answer = system.ask(request);
        if (!answer) {
            system.wait(kConnectStep); // The connection of a client that crashes ends first.
            const auto code = system.exitCode();
            return notStarted((code ? endedText(*code) : answer.error()) +
                              " while it loaded the map");
        }
        if (const std::string problem = problemOf(*answer); !problem.empty()) {
            (void)system.ask(quitRequest()); // It would show a black window.
            system.disconnect();
            return std::unexpected(
                ResolveError{ExitBuildNotUsable, "the client refuses the map: " + problem});
        }
    }
    system.disconnect();
    return {};
}

} // namespace

std::expected<LaunchOptions, std::string> parseLaunchArgs(
    const std::vector<std::string_view>& args) {
    LaunchOptions options;
    bool forMap = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string name(args[i]);
        if (name == "--map" || name == "--race" || name == "--level") {
            if (++i == args.size() || args[i].empty())
                return std::unexpected(name + " needs a value");
            const std::string_view value = args[i];
            forMap |= name != "--map";
            if (name == "--map") {
                options.map = value;
            } else if (name == "--race") {
                const auto race = std::ranges::find(kRaces, value);
                if (race == kRaces.end())
                    return std::unexpected("--race is terran, zerg, protoss or random, not '" +
                                           std::string(value) + "'");
                options.match.race = static_cast<std::uint32_t>(race - kRaces.begin()) + 1;
            } else {
                const auto level = number(value);
                if (!level || *level < 1 || *level > 10)
                    return std::unexpected("--level is a number from 1 to 10, not '" +
                                           std::string(value) + "'");
                options.match.level = *level;
            }
        } else if (name == "--help" || name == "-h") {
            options.help = true;
        } else if (name.empty() || name.starts_with('-')) {
            return std::unexpected("unknown argument '" + name + "'");
        } else if (!options.folder.empty()) {
            return std::unexpected("more than one folder given");
        } else {
            options.folder = name;
        }
    }
    if (options.help)
        return options;
    if (options.folder.empty())
        return std::unexpected("which folder?");
    if (forMap && options.map.empty())
        return std::unexpected("--race and --level are only for --map");
    return options;
}

std::expected<ClientProgram, std::string> findClient(const fs::path& folder,
                                                     const InstalledBuild& installed) {
    const std::string build = installed.version.substr(installed.version.rfind('.') + 1);
    if (!number(build))
        return std::unexpected("its .build.info has an unknown version");

    const std::string getBack = "; 'casckit update' downloads missing program files again";
    std::error_code error;
    const fs::path root = fs::absolute(folder, error);
    if (error)
        return std::unexpected(error.message());
    const Game& game = *findProduct(installed.marker.product)->game;
    ClientProgram client;
    client.workingFolder = root / "Support64";
    if (!fs::is_directory(client.workingFolder, error))
        return std::unexpected("it has no Support64 folder" + getBack);

    client.program = root / "Versions" / ("Base" + build) / game.program;
    if (fs::is_regular_file(client.program, error))
        return client;
    // Some builds have their program in the folder of an older one, for example build 70326 in
    // Base70154: https://github.com/Blizzard/s2client-proto/blob/master/buildinfo/versions.json
    if (const auto config = readLocalConfig(folder, installed.buildConfig))
        if (const auto programs = installedPrograms(folder, *config))
            for (const ClientFile& file : *programs) {
                client.program = clientFilePath(root, file);
                if (isClientProgram(file) && fs::is_regular_file(client.program, error))
                    return client;
            }
    return std::unexpected("it has no " + std::string(game.program) + " for build " + build +
                           getBack);
}

int runLaunch(const std::vector<std::string_view>& args, ClientSystem* system, std::ostream& out,
              std::ostream& err) {
    const auto options = parseLaunchArgs(args);
    if (!options) {
        err << "casckit: " << options.error() << "\nTry 'casckit launch --help'.\n";
        return ExitUsage;
    }
    if (options->help) {
        out << kHelp;
        return ExitOk;
    }
    if (!system) {
        err << "casckit: only the Windows program of casckit can start the client\n";
        return ExitUsage;
    }

    Match match = options->match;
    if (!options->map.empty()) {
        auto path = mapPath(options->map);
        if (!path) {
            err << "casckit: " << options->map << ": " << path.error() << "\n";
            return ExitBuildNotUsable;
        }
        match.map = std::move(*path);
    }

    const auto badFolder = [&](const std::string& problem) {
        err << "casckit: " << options->folder << ": " << problem << "\n";
        return ExitFolder;
    };
    // Held until the command ends. By then the client has opened its game data, and a run that would
    // change that sees that the client is running.
    const auto lock = lockFolder(options->folder);
    if (!lock)
        return badFolder(lock.error());
    const auto installed = readInstalled(options->folder);
    if (!installed)
        return badFolder(installed.error());
    const Game& game = *findProduct(installed->marker.product)->game;
    if (!match.map.empty() && !game.hasGameApi) {
        err << "casckit: --map is only for StarCraft II\n";
        return ExitUsage;
    }
    auto client = findClient(options->folder, *installed);
    if (!client)
        return badFolder(client.error());
    if (!match.map.empty() && !canLoadMaps(client->program)) {
        err << "casckit: " << installed->version
            << " cannot load a map by itself, as its client is too old for --map\n";
        return ExitBuildNotUsable;
    }
    // Always both: without them the client chooses by itself.
    client->arguments = "-LocaleIdData " + installed->marker.textLocale + " -LocaleIdAssets " +
                        installed->marker.assetLocale;

    out << "build         " << installed->version << "\n"
        << "locales       " << installed->marker.textLocale << " texts, "
        << installed->marker.assetLocale << " voices\n"
        << "program       " << utf8(client->program.lexically_relative(
                                   client->workingFolder.parent_path()))
        << std::endl;

    if (hasOverlay(*installed))
        out << "overlay       this install works only offline" << std::endl;

    if (!match.map.empty()) {
        out << "map           " << match.map << std::endl;
        if (const auto started = startMatch(*client, match, *system, out); !started) {
            err << "casckit: " << started.error().message << "\n";
            return started.error().code;
        }
        out << "started\n"
               "If the screen stays black after the match, close the client with Alt+F4. Do not use\n"
               "Restart in the menu of the game, which crashes the client; run this command again."
            << std::endl;
        return ExitOk;
    }

    const auto memory = system->createMemory(std::string(game.launcherMemory));
    const std::string problem =
        memory ? startClient(*client, *memory, *system, err) : memory.error();
    if (!problem.empty()) {
        err << "casckit: " << problem << "\n";
        return ExitNotStarted;
    }
    out << "started" << std::endl;
    return ExitOk;
}

#ifdef _WIN32
namespace {

std::string lastError(const std::string& what) {
    const DWORD code = GetLastError();
    return what + ": " + std::system_category().message(static_cast<int>(code));
}

struct CloseInternet {
    void operator()(void* handle) const { WinHttpCloseHandle(handle); }
};
using InternetHandle = std::unique_ptr<void, CloseInternet>;

class WindowsClientSystem final : public ClientSystem {
public:
    WindowsClientSystem() = default;
    WindowsClientSystem(const WindowsClientSystem&) = delete;
    WindowsClientSystem& operator=(const WindowsClientSystem&) = delete;

    /// The client has its own handle to the memory by then, so it stays there for the client.
    ~WindowsClientSystem() override {
        if (view_)
            UnmapViewOfFile(view_);
        if (mapping_)
            CloseHandle(mapping_);
        if (process_)
            CloseHandle(process_);
    }

    std::uint32_t ownProcessId() override { return GetCurrentProcessId(); }

    std::expected<LauncherMemory, std::string> createMemory(const std::string& name) override {
        // https://learn.microsoft.com/windows/win32/api/winbase/nf-winbase-createfilemappinga
        // New pages are zero. If the name is taken, the existing memory is opened instead.
        mapping_ = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                      static_cast<DWORD>(kLauncherMemoryBytes), name.c_str());
        const bool taken = GetLastError() == ERROR_ALREADY_EXISTS;
        if (!mapping_)
            return std::unexpected(lastError("cannot create the memory for the handshake"));
        if (taken)
            return std::unexpected("the game, or another program that starts it, is already "
                                   "running");
        // https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-mapviewoffile
        view_ = MapViewOfFile(mapping_, FILE_MAP_WRITE, 0, 0, kLauncherMemoryBytes);
        if (!view_)
            return std::unexpected(lastError("cannot use the memory for the handshake"));
        return LauncherMemory(static_cast<std::uint32_t*>(view_), LauncherMemory::extent);
    }

    std::string start(const ClientProgram& client) override {
        std::wstring commandLine = L"\"" + client.program.wstring() + L"\" ";
        commandLine.append(client.arguments.begin(), client.arguments.end());
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        // https://learn.microsoft.com/windows/win32/api/processthreadsapi/nf-processthreadsapi-createprocessw
        // The function may write to the command line. No handle is inherited.
        if (!CreateProcessW(client.program.c_str(), commandLine.data(), nullptr, nullptr, FALSE, 0,
                            nullptr, client.workingFolder.c_str(), &startup, &process))
            return lastError("cannot start the client");
        CloseHandle(process.hThread);
        process_ = process.hProcess;
        return {};
    }

    std::optional<std::uint32_t> exitCode() override {
        DWORD code = 0;
        // Asked first, because a running program has a code too.
        // https://learn.microsoft.com/windows/win32/api/processthreadsapi/nf-processthreadsapi-getexitcodeprocess
        if (WaitForSingleObject(process_, 0) != WAIT_OBJECT_0 ||
            !GetExitCodeProcess(process_, &code))
            return std::nullopt;
        return code;
    }

    void wait(std::chrono::milliseconds time) override { Sleep(static_cast<DWORD>(time.count())); }

    ClientWindow window() override {
        // https://learn.microsoft.com/windows/win32/api/winuser/nf-winuser-enumwindows
        Search search{GetProcessId(process_), {}};
        EnumWindows(&lookAt, reinterpret_cast<LPARAM>(&search));
        return search.found;
    }

    std::expected<std::uint16_t, std::string> freePort() override {
        // https://learn.microsoft.com/windows/win32/api/winsock/nf-winsock-bind
        // Port 0 stands for any free one. The client gets it, so it is not kept here.
        WSADATA data{};
        if (const int code = WSAStartup(MAKEWORD(2, 2), &data); code != 0)
            return std::unexpected("cannot use the network: " +
                                   std::system_category().message(code));
        std::expected<std::uint16_t, std::string> port =
            std::unexpected<std::string>("there is no free port for the client");
        const SOCKET probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (probe != INVALID_SOCKET) {
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            int size = sizeof(address);
            auto* const where = reinterpret_cast<sockaddr*>(&address);
            if (bind(probe, where, size) == 0 && getsockname(probe, where, &size) == 0)
                port = ntohs(address.sin_port);
            closesocket(probe);
        }
        WSACleanup();
        return port;
    }

    // https://learn.microsoft.com/windows/win32/winhttp/about-winhttp
    // No proxy, and answers may take five minutes: the one about the map comes when it is loaded.
    bool connect(std::uint16_t port) override {
        constexpr int kConnectTime = 5'000;
        constexpr int kAnswerTimeout = 300'000;
        if (!session_)
            session_.reset(WinHttpOpen(L"casckit", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                       WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
        if (!session_ || !WinHttpSetTimeouts(session_.get(), kConnectTime, kConnectTime,
                                             kAnswerTimeout, kAnswerTimeout))
            return false;
        server_.reset(WinHttpConnect(session_.get(), L"127.0.0.1", port, 0));
        if (!server_)
            return false;
        const InternetHandle request(
            WinHttpOpenRequest(server_.get(), L"GET", L"/sc2api", nullptr, WINHTTP_NO_REFERER,
                               WINHTTP_DEFAULT_ACCEPT_TYPES, 0));
        // https://learn.microsoft.com/windows/win32/api/winhttp/nf-winhttp-winhttpwebsocketcompleteupgrade
        if (!request ||
            !WinHttpSetOption(request.get(), WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0) ||
            !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0,
                                0) ||
            !WinHttpReceiveResponse(request.get(), nullptr))
            return false;
        connection_.reset(WinHttpWebSocketCompleteUpgrade(request.get(), 0));
        if (!connection_)
            return false;
        // Otherwise WinHTTP sends something of its own every 30 seconds, also while the client is
        // busy with loading a map. It is not known what the client makes of that.
        // https://learn.microsoft.com/windows/win32/winhttp/option-flags
        DWORD interval = 600'000;
        WinHttpSetOption(connection_.get(), WINHTTP_OPTION_WEB_SOCKET_KEEPALIVE_INTERVAL,
                         &interval, sizeof(interval));
        return true;
    }

    std::expected<std::string, std::string> ask(const std::string& request) override {
        const auto broken = [](DWORD code) {
            return std::unexpected("the connection to the client broke (error " +
                                   std::to_string(code) + ")");
        };
        // https://learn.microsoft.com/windows/win32/api/winhttp/nf-winhttp-winhttpwebsocketsend
        // It does not change the request, though it takes a pointer to changeable bytes.
        if (const DWORD code = WinHttpWebSocketSend(
                connection_.get(), WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE,
                const_cast<char*>(request.data()), static_cast<DWORD>(request.size()));
            code != NO_ERROR)
            return broken(code);

        constexpr std::size_t kMostBytes = 1 << 20;
        std::string answer;
        std::array<char, 4096> part;
        while (answer.size() < kMostBytes) {
            DWORD size = 0;
            WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
            // https://learn.microsoft.com/windows/win32/api/winhttp/nf-winhttp-winhttpwebsocketreceive
            if (const DWORD code = WinHttpWebSocketReceive(connection_.get(), part.data(),
                                                           static_cast<DWORD>(part.size()), &size,
                                                           &type);
                code != NO_ERROR)
                return broken(code);
            answer.append(part.data(), size);
            if (type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE)
                return answer;
            if (type != WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE)
                break;
        }
        return std::unexpected("the client gave no usable answer");
    }

    void disconnect() override {
        // It says that the connection ends, and does not wait for the client to agree.
        // https://learn.microsoft.com/windows/win32/api/winhttp/nf-winhttp-winhttpwebsocketshutdown
        if (connection_)
            WinHttpWebSocketShutdown(connection_.get(), WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS,
                                     nullptr, 0);
        connection_.reset();
    }

private:
    struct Search {
        DWORD process = 0;
        ClientWindow found;
    };

    static std::wstring className(HWND window) {
        std::array<wchar_t, 64> name{};
        const int size = GetClassNameW(window, name.data(), static_cast<int>(name.size()));
        return {name.data(), static_cast<std::size_t>(size)};
    }

    /// The text of a window of another program. GetWindowText does not give that for a control.
    /// https://learn.microsoft.com/windows/win32/api/winuser/nf-winuser-getwindowtextw
    static std::string textOf(HWND window) {
        constexpr UINT kMostTime = 1'000;
        std::array<wchar_t, 1024> text{};
        DWORD_PTR size = 0;
        // https://learn.microsoft.com/windows/win32/api/winuser/nf-winuser-sendmessagetimeoutw
        if (!SendMessageTimeoutW(window, WM_GETTEXT, text.size(),
                                 reinterpret_cast<LPARAM>(text.data()), SMTO_ABORTIFHUNG, kMostTime,
                                 &size))
            return {};
        std::string result = utf8(fs::path(std::wstring(text.data(), size)));
        std::ranges::replace_if(result, [](char c) { return c == '\r' || c == '\n'; }, ' ');
        return result;
    }

    /// EnumWindows calls this for each window on the desktop until it returns FALSE.
    static BOOL CALLBACK lookAt(HWND window, LPARAM parameter) {
        Search& search = *reinterpret_cast<Search*>(parameter);
        DWORD process = 0;
        GetWindowThreadProcessId(window, &process);
        if (process != search.process || !IsWindowVisible(window))
            return TRUE;
        // The class of all dialog boxes:
        // https://learn.microsoft.com/windows/win32/winmsg/about-window-classes
        if (className(window) != L"#32770") {
            search.found = {ClientWindow::Kind::Game, {}};
            return FALSE;
        }
        search.found = {ClientWindow::Kind::Message, {}};
        EnumChildWindows(window, &addText, reinterpret_cast<LPARAM>(&search.found.message));
        if (search.found.message.empty())
            search.found.message = textOf(window);
        return TRUE;
    }

    static BOOL CALLBACK addText(HWND control, LPARAM parameter) {
        std::string& message = *reinterpret_cast<std::string*>(parameter);
        if (className(control) == L"Static")
            if (const std::string text = textOf(control); !text.empty())
                message += (message.empty() ? "" : " ") + text;
        return TRUE;
    }

    // Closed in the opposite order.
    InternetHandle session_;
    InternetHandle server_;
    InternetHandle connection_;
    HANDLE mapping_ = nullptr;
    void* view_ = nullptr;
    HANDLE process_ = nullptr;
};

} // namespace

std::unique_ptr<ClientSystem> windowsClientSystem() {
    return std::make_unique<WindowsClientSystem>();
}
#else
std::unique_ptr<ClientSystem> windowsClientSystem() {
    return nullptr;
}
#endif

} // namespace casckit
