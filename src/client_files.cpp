// SPDX-License-Identifier: BSD-3-Clause
#include "client_files.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <optional>
#include <string_view>
#include <system_error>

#include "product.h"

namespace casckit {

namespace fs = std::filesystem;

namespace {

std::string lower(std::string text) {
    for (char& c : text)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return text;
}

/// Whether every part of @p path is a plain file name, on Windows as well.
bool isSafePath(std::string_view path) {
    while (true) {
        const std::size_t end = path.find('/');
        const std::string_view name = path.substr(0, end);
        // Windows drops dots and spaces at the end of a name, so this covers "." and ".." too.
        if (name.empty() || name.ends_with('.') || name.ends_with(' '))
            return false;
        for (const char c : name)
            if (static_cast<unsigned char>(c) < 0x20 || std::string_view("<>:\"|?*\\").contains(c))
                return false;
        if (end == std::string_view::npos)
            return true;
        path.remove_prefix(end + 1);
    }
}

bool isContentOf(const ClientFile& file, std::span<const std::uint8_t> content) {
    return content.size() == file.size && md5(content) == file.cKey;
}

fs::path stagedPath(const fs::path& root, const ClientFile& file) {
    fs::path path = clientFilePath(root, file);
    path += ".part";
    return path;
}

bool isFileAt(const fs::path& path, const ClientFile& file) {
    std::error_code error;
    if (fs::file_size(path, error) != file.size || error)
        return false;
    std::ifstream in(path, std::ios::binary);
    const std::vector<std::uint8_t> content{std::istreambuf_iterator<char>(in), {}};
    return isContentOf(file, content);
}

} // namespace

bool isClientProgram(const ClientFile& file) {
    const std::string path = lower(file.path);
    return path.starts_with("versions/") &&
           std::ranges::any_of(products(), [&](const Product& product) {
               return path.ends_with("/" + lower(std::string(product.game->program)));
           });
}

fs::path clientFilePath(const fs::path& root, const ClientFile& file) {
    return root / fs::path(std::u8string(file.path.begin(), file.path.end()));
}

bool isOptionalProgram(const ClientFile& file) {
    const std::string path = lower(file.path);
    const std::string_view name = std::string_view(path).substr(path.rfind('/') + 1);
    return name.starts_with("sc2editor") || name.starts_with("sc2switcher");
}

std::expected<std::vector<ClientFile>, std::string> selectClientFiles(
    const whiteout::storages::casc::InstallManifest& manifest) {
    std::optional<std::uint32_t> windows;
    const auto tags = manifest.tags();
    for (std::uint32_t i = 0; i < tags.size(); ++i)
        if (tags[i].name == "Windows")
            windows = i;
    if (!windows)
        return std::unexpected("the install manifest has no Windows files");

    std::vector<ClientFile> files;
    bool hasClient = false;
    for (std::uint32_t i = 0; i < manifest.entryCount(); ++i) {
        if (!manifest.hasTag(i, *windows))
            continue;
        const auto entry = manifest.entry(i);
        std::string path = entry->name;
        std::ranges::replace(path, '\\', '/');
        const std::string key = lower(path);
        if (!key.starts_with("versions/") && !key.starts_with("support64/") &&
            !key.starts_with("support/blizzardbrowser/"))
            continue;
        if (!isSafePath(path))
            return std::unexpected("the install manifest has an unsafe path: " + entry->name);
        files.push_back({std::move(path), entry->cKey, entry->size});
        hasClient |= isClientProgram(files.back());
    }
    if (!hasClient)
        return std::unexpected("the install manifest has no 64-bit client");
    return files;
}

bool hasClientFile(const fs::path& root, const ClientFile& file) {
    return isFileAt(clientFilePath(root, file), file);
}

bool hasStagedFile(const fs::path& root, const ClientFile& file) {
    return isFileAt(stagedPath(root, file), file);
}

std::string stageClientFile(const fs::path& root, const ClientFile& file,
                            std::span<const std::uint8_t> content) {
    if (!isContentOf(file, content))
        return file.path + ": the content does not match its key";
    const fs::path part = stagedPath(root, file);
    std::error_code error;
    fs::create_directories(part.parent_path(), error);
    if (error)
        return file.path + ": cannot create its folder: " + error.message();
    std::ofstream out(part, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(content.data()),
              static_cast<std::streamsize>(content.size()));
    out.close();
    if (!out)
        return file.path + ": cannot write it";
    return {};
}

std::string placeClientFile(const fs::path& root, const ClientFile& file) {
    std::error_code error;
    fs::rename(stagedPath(root, file), clientFilePath(root, file), error); // Replaces a file.
    return error ? file.path + ": cannot replace it: " + error.message() : "";
}

} // namespace casckit
