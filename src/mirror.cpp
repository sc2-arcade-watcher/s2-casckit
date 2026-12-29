// SPDX-License-Identifier: BSD-3-Clause
#include "mirror.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <fstream>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

namespace casckit {

namespace fs = std::filesystem;

namespace {

/// Listing a network drive is mostly waiting.
constexpr int kThreads = 16;

struct Name {
    Key key{};
    bool index = false;
};

/// `<key>` or `<key>.index`
std::optional<Name> parseName(std::string_view text) {
    constexpr std::string_view ending = ".index";
    const bool index = text.ends_with(ending);
    if (index)
        text.remove_suffix(ending.size());
    const auto key = keyFromHex(text);
    return key ? std::optional(Name{*key, index}) : std::nullopt;
}

/// `ab/cd/<name>`
fs::path placeOf(const std::string& name) {
    return fs::path(name.substr(0, 2)) / name.substr(2, 2) / name;
}

/// Add the files in the folders of @p top to @p names.
std::error_code listBelow(const fs::path& top, std::vector<Name>& names) {
    std::error_code error;
    fs::directory_iterator folder(top, error);
    if (error == std::errc::no_such_file_or_directory)
        return {};
    for (; !error && folder != fs::directory_iterator(); folder.increment(error)) {
        if (!folder->is_directory(error))
            continue;
        fs::directory_iterator file(folder->path(), error);
        for (; !error && file != fs::directory_iterator(); file.increment(error))
            if (const auto name = parseName(file->path().filename().string()))
                names.push_back(*name);
        if (error)
            return error;
    }
    return error;
}

/// The files below @p data, or why they cannot be listed.
std::expected<std::vector<Name>, std::string> listFiles(const fs::path& data) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::vector<Name> names;
    std::string problem;
    std::mutex mutex; // Guards both.
    std::atomic<std::size_t> next = 0;
    const auto run = [&] {
        for (std::size_t i = next++; i < 256; i = next++) {
            const fs::path top = data / std::string{digits[i / 16], digits[i % 16]};
            std::vector<Name> found;
            const std::error_code error = listBelow(top, found);
            const std::scoped_lock lock(mutex);
            if (error)
                problem = top.string() + ": " + error.message();
            names.insert(names.end(), found.begin(), found.end());
        }
    };
    {
        std::vector<std::jthread> threads;
        for (int i = 0; i < kThreads; ++i)
            threads.emplace_back(run);
    } // Joins.
    if (!problem.empty())
        return std::unexpected("cannot list " + problem);
    return names;
}

} // namespace

std::expected<Mirror, std::string> Mirror::open(const std::vector<fs::path>& folders) {
    Mirror mirror;
    for (const fs::path& folder : folders) {
        std::error_code error;
        if (folder.empty() || !fs::is_directory(folder, error))
            return std::unexpected("the mirror '" + folder.string() + "' is not a folder");
        const bool named =
            std::ranges::any_of(std::array{"data", "config", "patch"}, [&](const char* name) {
                std::error_code ignored;
                return fs::is_directory(folder / name, ignored);
            });
        const fs::path data = named ? folder / "data" : folder;
        const auto names = listFiles(data);
        if (!names)
            return std::unexpected(names.error());
        if (!named && names->empty())
            return std::unexpected("'" + folder.string() +
                                   "' is not a mirror: it has none of the folders data, config and "
                                   "patch that Blizzard's servers have");
        const auto root = static_cast<std::uint32_t>(mirror.roots_.size());
        mirror.roots_.push_back({folder, data});
        for (const Name& name : *names)
            (name.index ? mirror.indexes_ : mirror.files_).emplace(name.key, root);
    }
    return mirror;
}

std::optional<fs::path> Mirror::find(std::string_view url) const {
    const std::size_t slash = url.rfind('/');
    // In front of the name is `<kind>/ab/cd`.
    if (slash == std::string_view::npos || slash < 6)
        return std::nullopt;
    const std::string file(url.substr(slash + 1));
    const auto name = parseName(file);
    if (!name)
        return std::nullopt;
    std::string_view kind = url.substr(0, slash - 6);
    kind.remove_prefix(kind.rfind('/') + 1); // npos + 1 is 0.
    if (kind == "data") {
        const Files& files = name->index ? indexes_ : files_;
        const auto at = files.find(name->key);
        if (at == files.end())
            return std::nullopt;
        return roots_[at->second].data / placeOf(file);
    }
    if (kind != "config" && kind != "patch")
        return std::nullopt;
    for (const Root& root : roots_) {
        std::error_code error;
        if (fs::path path = root.folder / kind / placeOf(file); fs::is_regular_file(path, error))
            return path;
    }
    return std::nullopt;
}

std::optional<Body> Mirror::read(std::string_view url, std::optional<ByteRange> range) const {
    const auto path = find(url);
    if (!path)
        return std::nullopt;
    std::error_code error;
    const std::uint64_t size = fs::file_size(*path, error);
    if (error)
        return std::nullopt;
    const ByteRange part = range.value_or(ByteRange{0, size});
    if (part.start > part.end || part.end > size)
        return std::nullopt;
    Body body(static_cast<std::size_t>(part.end - part.start));
    std::ifstream in(*path, std::ios::binary);
    in.seekg(static_cast<std::streamoff>(part.start));
    in.read(reinterpret_cast<char*>(body.data()), static_cast<std::streamsize>(body.size()));
    return in ? std::optional(std::move(body)) : std::nullopt;
}

std::vector<std::string> Mirror::archives() const {
    std::vector<std::string> keys;
    for (const auto& [key, root] : indexes_)
        if (files_.contains(key))
            keys.push_back(toHex(key));
    std::ranges::sort(keys);
    return keys;
}

} // namespace casckit
