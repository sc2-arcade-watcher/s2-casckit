// SPDX-License-Identifier: BSD-3-Clause
#include "install_folder.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <optional>
#include <ranges>
#include <string_view>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <io.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

#include "ngdp_text.h"
#include "output.h"
#include "product.h"

namespace casckit {

namespace fs = std::filesystem;

namespace {

constexpr const char* markerName = "casckit-install.txt";
constexpr const char* temporaryName = "casckit-install.txt.tmp";

std::string utf8(const fs::path& path) {
    const std::u8string text = path.generic_u8string();
    return std::string(text.begin(), text.end());
}

bool isVersion(std::string_view text) {
    return !text.empty() && text.find_first_not_of("0123456789.") == std::string_view::npos;
}

bool isLocale(std::string_view text) {
    return text.size() == 4 && std::ranges::all_of(text, [](char c) {
               return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
           });
}

std::string markerText(const InstallMarker& marker) {
    return "# casckit: the install in this folder. A later run goes on with this build.\n"
           "product = " + marker.product + "\n" +
           "version = " + marker.version + "\n" +
           "build = " + std::to_string(marker.build) + "\n" +
           "build-config = " + marker.buildConfig + "\n" +
           "cdn-config = " + marker.cdnConfig + "\n" +
           "text-locale = " + marker.textLocale + "\n" +
           "asset-locale = " + marker.assetLocale + "\n" +
           (marker.leftOut.empty() ? "" : "left-out = " + marker.leftOut + "\n") +
           (marker.ownBuildConfig.empty() ? ""
                                          : "own-build-config = " + marker.ownBuildConfig + "\n");
}

/// Fields that BuildFiles::lost() can have, and paths.
bool isLeftOut(std::string_view text) {
    return !text.empty() && std::ranges::all_of(splitWords(text), [](std::string_view word) {
        return word == "size" || word == "patch-index" || word == "download" ||
               word == "patch-config" || word == "patch" ||
               (word.contains('/') && !word.contains(".."));
    });
}

std::expected<InstallMarker, std::string> parseMarker(std::string_view text) {
    const ConfigText config = ConfigText::parse(text);
    std::string problem;
    const auto countOf = [&](std::string_view key) {
        int count = 0;
        for (const auto part : std::views::split(text, '\n')) {
            const std::string_view line(part.begin(), part.end());
            count += ConfigText::parse(line).value(key) ? 1 : 0;
        }
        return count;
    };
    // The value of @p key, which must be there once and pass @p isGood.
    const auto field = [&](std::string_view key, const auto& isGood) -> std::string {
        const int count = countOf(key);
        const std::string_view value = config.value(key).value_or("");
        if (problem.empty()) {
            if (count == 0)
                problem = "it has no '" + std::string(key) + "' line";
            else if (count > 1)
                problem = "it has more than one '" + std::string(key) + "' line";
            else if (!isGood(value))
                problem = "its '" + std::string(key) + "' is not valid";
        }
        return std::string(value);
    };

    InstallMarker marker;
    if (countOf("product") > 0)
        marker.product =
            field("product", [](std::string_view value) { return findProduct(value) != nullptr; });
    marker.version = field("version", isVersion);
    field("build", [&](std::string_view value) {
        const char* end = value.data() + value.size();
        const auto [at, error] = std::from_chars(value.data(), end, marker.build);
        return error == std::errc() && at == end;
    });
    marker.buildConfig = field("build-config", isHexKey);
    marker.cdnConfig = field("cdn-config", isHexKey);
    marker.textLocale = field("text-locale", isLocale);
    marker.assetLocale = field("asset-locale", isLocale);
    if (countOf("left-out") > 0)
        marker.leftOut = field("left-out", isLeftOut);
    if (countOf("own-build-config") > 0)
        marker.ownBuildConfig = field("own-build-config", isHexKey);
    if (!problem.empty())
        return std::unexpected(problem);
    return marker;
}

/// Write a new file and have it on the disk before returning.
bool writeFlushed(const fs::path& path, std::string_view text) {
#ifdef _WIN32
    std::FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"wb") != 0)
        return false;
#else
    std::FILE* file = std::fopen(path.c_str(), "wb");
#endif
    if (!file)
        return false;
    bool good = std::fwrite(text.data(), 1, text.size(), file) == text.size() &&
                std::fflush(file) == 0;
#ifdef _WIN32
    // https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/commit
    good = good && _commit(_fileno(file)) == 0;
#else
    good = good && fsync(fileno(file)) == 0;
#endif
    return std::fclose(file) == 0 && good;
}

/// Have the new names in @p folder on the disk. Windows has no such call for a folder.
bool flushFolder([[maybe_unused]] const fs::path& folder) {
#ifdef _WIN32
    return true;
#else
    const int file = open(folder.c_str(), O_RDONLY | O_DIRECTORY);
    if (file < 0)
        return false;
    // Some file systems cannot flush a folder and say EINVAL.
    const bool good = fsync(file) == 0 || errno == EINVAL;
    close(file);
    return good;
#endif
}

struct Tree {
    std::vector<fs::path> folders;   ///< Each one before those inside it.
    std::optional<fs::path> content; ///< Something that is not a folder.
};

/// What is below @p top. Symbolic links are not followed.
std::expected<Tree, std::error_code> readTree(const fs::path& top) {
    Tree tree;
    std::error_code error;
    fs::recursive_directory_iterator entry(top, error);
    for (; !error && entry != fs::recursive_directory_iterator(); entry.increment(error)) {
        const fs::file_status status = entry->symlink_status(error);
        if (error)
            break;
        if (fs::is_directory(status))
            tree.folders.push_back(entry->path());
        else if (!tree.content)
            tree.content = entry->path();
    }
    if (error)
        return std::unexpected(error);
    return tree;
}

std::unexpected<std::string> unreadable(const std::error_code& error) {
    return std::unexpected("cannot read the folder: " + error.message());
}

} // namespace

std::string writeConfig(const fs::path& folder, const std::string& dataFolder,
                        const std::string& key, std::string_view text) {
    const fs::path parent =
        folder / dataFolder / "config" / key.substr(0, 2) / key.substr(2, 2);
    const fs::path temporary = parent / (key + ".tmp");
    std::error_code error;
    fs::create_directories(parent, error);
    if (!error)
        fs::remove(temporary, error);
    if (error || !writeFlushed(temporary, text))
        return "cannot write config " + key;
    fs::rename(temporary, parent / key, error);
    if (error || !flushFolder(parent))
        return "cannot write config " + key;
    return {};
}

std::string writeMarker(const fs::path& folder, const InstallMarker& marker) {
    const std::string text = markerText(marker);
    if (const auto checked = parseMarker(text); !checked)
        return std::string("cannot write ") + markerName + ": " + checked.error();
    const fs::path temporary = folder / temporaryName;
    std::error_code error;
    fs::remove(temporary, error); // A link with this name must not be written through.
    if (error || !writeFlushed(temporary, text))
        return std::string("cannot write ") + temporaryName;
    fs::rename(temporary, folder / markerName, error); // Replaces an existing file.
    if (error)
        return std::string("cannot write ") + markerName + ": " + error.message();
    if (!flushFolder(folder))
        return std::string("cannot write ") + markerName + ": cannot flush the folder";
    return {};
}

std::expected<InstallMarker, std::string> readMarker(const fs::path& folder) {
    const std::string cannot = std::string("cannot read ") + markerName;
    const fs::path path = folder / markerName;
    std::error_code error;
    if (!fs::is_regular_file(fs::symlink_status(path, error)))
        return std::unexpected(cannot + ": there is no such file");
    std::ifstream in(path, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), {}};
    if (!in)
        return std::unexpected(cannot);
    auto marker = parseMarker(text);
    if (!marker)
        return std::unexpected(cannot + ": " + marker.error());
    return marker;
}

std::expected<FolderKind, std::string> inspectFolder(const fs::path& folder) {
    std::error_code error;
    const fs::file_status status = fs::status(folder, error);
    if (status.type() == fs::file_type::not_found) {
        // A link to nothing is in the way as much as a file.
        if (fs::is_symlink(fs::symlink_status(folder, error)))
            return std::unexpected("it is not a folder");
        return FolderKind::New;
    }
    if (error)
        return unreadable(error);
    if (!fs::is_directory(status))
        return std::unexpected("it is not a folder");

    bool finished = false;
    bool marker = false;
    bool temporary = false;
    bool store = false;
    std::optional<fs::path> programs;
    std::optional<fs::path> other;
    fs::directory_iterator entry(folder, error);
    for (; !error && entry != fs::directory_iterator(); entry.increment(error)) {
        const fs::path name = entry->path().filename();
        const fs::file_status type = entry->symlink_status(error);
        if (error)
            break;
        if (name == ".build.info") {
            finished = true;
        } else if (name == markerName && fs::is_regular_file(type)) {
            marker = true;
        } else if (name == temporaryName && fs::is_regular_file(type)) {
            temporary = true;
        } else if ((name == "Versions" || name == "Support64" || name == "Support") &&
                   fs::is_directory(type)) {
            programs = name;
        } else if ((name == "SC2Data" || name == "HeroesData") && fs::is_directory(type)) {
            const auto tree = readTree(entry->path());
            if (!tree)
                return unreadable(tree.error());
            store = true;
            if (tree->content)
                other = tree->content->lexically_relative(folder);
        } else {
            other = name;
        }
    }
    if (error)
        return unreadable(error);

    if (finished)
        return std::unexpected("it holds a finished install; 'casckit verify' checks it, and "
                               "'casckit update' brings it to another build");
    if (marker)
        return FolderKind::Unfinished;
    if (programs && !other && !store && !temporary)
        return std::unexpected("it holds only program files, from --client-files-only; "
                               "choose a new or empty folder");
    if (programs && !other)
        other = programs;
    if (other)
        return std::unexpected("it has other files, such as '" + utf8(*other) +
                               "'; choose a new or empty folder");
    return FolderKind::New;
}

std::string clearLeftovers(const fs::path& folder) {
    const auto kind = inspectFolder(folder);
    if (!kind)
        return kind.error();
    if (*kind != FolderKind::New)
        return "it holds an unfinished install";

    // fs::remove() deletes no folder that has something in it.
    std::error_code error;
    const fs::path store = folder / dataFolderIn(folder);
    if (fs::is_directory(fs::symlink_status(store, error))) {
        auto tree = readTree(store);
        if (!tree)
            return "cannot read the folder: " + tree.error().message();
        tree->folders.insert(tree->folders.begin(), store);
        for (const fs::path& empty : tree->folders | std::views::reverse) {
            // A file that has taken its place is left alone.
            if (!fs::is_directory(fs::symlink_status(empty, error)))
                return "the folder changed while it was being emptied";
            fs::remove(empty, error);
            if (error)
                return "cannot remove '" + utf8(empty.lexically_relative(folder)) +
                       "': " + error.message();
        }
    }
    const fs::path temporary = folder / temporaryName;
    if (fs::is_regular_file(fs::symlink_status(temporary, error))) {
        fs::remove(temporary, error);
        if (error)
            return std::string("cannot remove ") + temporaryName + ": " + error.message();
    }
    return {};
}

std::expected<std::uint64_t, std::string> freeSpace(const fs::path& folder) {
    std::error_code error;
    fs::path path = fs::absolute(folder, error);
    while (!error) {
        const fs::file_status status = fs::status(path, error);
        if (status.type() != fs::file_type::not_found)
            break;
        error.clear();
        if (path.parent_path() == path)
            break;
        path = path.parent_path();
    }
    if (error)
        return std::unexpected(error.message());
    const fs::space_info space = fs::space(path, error);
    if (error)
        return std::unexpected(error.message());
    return static_cast<std::uint64_t>(space.available);
}

std::string spaceProblem(const fs::path& folder, std::uint64_t needed, const FreeSpace& query) {
    const auto available = query(folder);
    if (!available)
        return "cannot tell if there is room for " + megabytes(needed) + ": " + available.error();
    if (*available < needed)
        return "not enough free space: " + megabytes(needed) + " needed, " +
               megabytes(*available) + " free";
    return {};
}

std::expected<InstalledBuild, std::string> readInstalled(const fs::path& folder) {
    std::error_code error;
    const fs::path path = folder / ".build.info";
    const bool hasMarker = fs::exists(fs::symlink_status(folder / markerName, error));
    const fs::file_status status = fs::symlink_status(path, error);
    if (!fs::exists(status) && status.type() != fs::file_type::none)
        return std::unexpected(hasMarker ? "its install is not finished; run 'casckit install' on it"
                                         : "it has no install");
    if (!hasMarker)
        return std::unexpected("its install was not made by casckit, or its casckit-install.txt is "
                               "gone");
    auto marker = readMarker(folder);
    if (!marker)
        return std::unexpected(marker.error());

    std::ifstream in(path, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), {}};
    if (!in)
        return std::unexpected("cannot read .build.info");
    const auto table = VersionTable::parse(text);
    if (!table || table->rowCount() != 1)
        return std::unexpected("its .build.info is not one that casckit wrote");
    const auto cell = [&](std::string_view column) {
        return std::string(table->cell(0, column).value_or(""));
    };
    InstalledBuild installed{std::move(*marker), cell("Version"), cell("Build Key"),
                             cell("CDN Key"),    {cell("CDN Hosts"), cell("CDN Servers")},
                             cell("CDN Path")};
    if (!isVersion(installed.version) || !isHexKey(installed.buildConfig) ||
        !isHexKey(installed.cdnConfig) || cell("Active") != "1")
        return std::unexpected("its .build.info is not one that casckit wrote");
    return installed;
}

std::string buildInfoText(const InstallMarker& build, const std::string& cdnPath,
                          const BuildInfoServers& servers) {
    return "Branch!STRING:0|Active!DEC:1|Build Key!HEX:16|CDN Key!HEX:16|Install Key!HEX:16|"
           "IM Size!DEC:4|CDN Path!STRING:0|CDN Hosts!STRING:0|CDN Servers!STRING:0|"
           "Tags!STRING:0|Armadillo!STRING:0|Last Activated!STRING:0|Version!STRING:0|"
           "KeyRing!HEX:16|Product!STRING:0\n"
           "us|1|" +
           clientConfigOf(build) + "|" + build.cdnConfig + "|||" + cdnPath + "|" +
           servers.hosts + "|" + servers.servers + "|Windows US? " + build.assetLocale + " speech?:Windows US? " +
           build.textLocale + " text?|||" + build.version + "||\n";
}

} // namespace casckit
