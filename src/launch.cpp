// SPDX-License-Identifier: BSD-3-Clause
#include "launch.h"

#include <charconv>
#include <ostream>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "folder_lock.h"
#include "install_folder.h"
#include "resolve.h"
#include "store_fill.h"

namespace casckit {
namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;

constexpr std::string_view kHelp = R"(usage: casckit launch <folder>

Start the client in an install folder, without the Battle.net app, in the
languages that are installed. The command ends when the client has run for ten
seconds; the client goes on.

The client starts up to its login screen. Only the Windows program can do this.

  --help    print this text

exit codes: 0 ok, 2 usage, or not the Windows program, 5 folder not usable,
            8 the client did not start, or ended at once
)";

constexpr auto kStep = 100ms;
constexpr auto kAnswerTime = 60s;
/// A client that does not like the handshake answers it, and ends some seconds later.
constexpr auto kWatchTime = 10s;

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

/// Start @p client and take it through the handshake.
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
    return {};
}

} // namespace

std::expected<LaunchOptions, std::string> parseLaunchArgs(
    const std::vector<std::string_view>& args) {
    LaunchOptions options;
    for (const std::string_view arg : args) {
        const std::string name(arg);
        if (name == "--help" || name == "-h")
            options.help = true;
        else if (name.empty() || name.starts_with('-'))
            return std::unexpected("unknown argument '" + name + "'");
        else if (!options.folder.empty())
            return std::unexpected("more than one folder given");
        else
            options.folder = name;
    }
    if (!options.help && options.folder.empty())
        return std::unexpected("which folder?");
    return options;
}

std::expected<ClientProgram, std::string> findClient(const fs::path& folder,
                                                     const std::string& version) {
    const auto installed = number(std::string_view(version).substr(version.rfind('.') + 1));
    if (!installed)
        return std::unexpected("its .build.info has an unknown version");

    std::error_code error;
    const fs::path root = fs::absolute(folder, error);
    if (error)
        return std::unexpected(error.message());
    ClientProgram client;
    client.workingFolder = root / "Support64";
    if (!fs::is_directory(client.workingFolder, error))
        return std::unexpected("it has no Support64 folder");

    // Left from other builds, or newer than the installed one after an update to an older build.
    fs::directory_iterator entry(root / "Versions", error);
    for (; !error && entry != fs::directory_iterator(); entry.increment(error)) {
        const std::string name = utf8(entry->path().filename());
        if (!name.starts_with("Base"))
            continue;
        const auto build = number(std::string_view(name).substr(4));
        const fs::path program = entry->path() / "SC2_x64.exe";
        std::error_code ignored;
        if (build && *build <= *installed && *build >= client.build &&
            fs::is_regular_file(program, ignored)) {
            client.build = *build;
            client.program = program;
        }
    }
    if (error)
        return std::unexpected("cannot read its Versions folder: " + error.message());
    if (client.program.empty())
        return std::unexpected("it has no SC2_x64.exe for build " + std::to_string(*installed));
    return client;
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
    auto client = findClient(options->folder, installed->version);
    if (!client)
        return badFolder(client.error());
    // Always both: without them the client chooses by itself.
    client->arguments = "-LocaleIdData " + installed->marker.textLocale + " -LocaleIdAssets " +
                        installed->marker.assetLocale;

    out << "build         " << installed->version << "\n"
        << "locales       " << installed->marker.textLocale << " texts, "
        << installed->marker.assetLocale << " voices\n"
        << "program       " << utf8(client->program.lexically_relative(
                                   client->workingFolder.parent_path()))
        << std::endl;
    if (!installed->version.ends_with("." + std::to_string(client->build)))
        err << "casckit: note: the program is from build " << client->build
            << ", because there is none of the installed build\n";

    if (hasOverlay(*installed))
        out << "overlay       this install works only offline" << std::endl;

    const auto memory = system->createMemory();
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

    std::expected<LauncherMemory, std::string> createMemory() override {
        // https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-createfilemappingw
        // New pages are zero. If the name is taken, the existing memory is opened instead.
        mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                      static_cast<DWORD>(kLauncherMemoryBytes),
                                      L"StarCraft II IPC Mem");
        const bool taken = GetLastError() == ERROR_ALREADY_EXISTS;
        if (!mapping_)
            return std::unexpected(lastError("cannot create the memory for the handshake"));
        if (taken)
            return std::unexpected("StarCraft II, or another program that starts it, is already "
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

private:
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
