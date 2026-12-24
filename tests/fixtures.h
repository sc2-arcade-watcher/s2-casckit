// SPDX-License-Identifier: BSD-3-Clause
//
// Made-up blobs and indexes in the content network's formats.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "archive_index.h"
#include "md5.h"

using Bytes = std::vector<std::uint8_t>;

inline Bytes bytesOf(std::string_view text) {
    return {text.begin(), text.end()};
}

inline void append(Bytes& to, std::span<const std::uint8_t> bytes) {
    to.insert(to.end(), bytes.begin(), bytes.end());
}

inline void appendBE(Bytes& to, std::uint64_t value, int width) {
    for (int i = width - 1; i >= 0; --i)
        to.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

/// A key that is easy to recognise: @p n in the first byte.
inline casckit::Key keyNumber(std::uint8_t n) {
    casckit::Key key{};
    key[0] = n;
    key[15] = 0xee;
    return key;
}

struct Blob {
    casckit::Key eKey{};
    Bytes bytes;
};

/// A BLTE blob whose chunks hold @p chunks uncompressed.
inline Blob makeBlob(const std::vector<std::string_view>& chunks) {
    Bytes header = bytesOf("BLTE");
    appendBE(header, 12 + 24 * chunks.size(), 4);
    header.push_back(0x0f);
    appendBE(header, chunks.size(), 3);
    Bytes body;
    for (const std::string_view text : chunks) {
        const Bytes chunk = bytesOf("N" + std::string(text));
        appendBE(header, chunk.size(), 4);
        appendBE(header, text.size(), 4);
        append(header, casckit::md5(chunk));
        append(body, chunk);
    }
    Blob blob{casckit::md5(header), header};
    append(blob.bytes, body);
    return blob;
}

/// A BLTE blob without a chunk table.
inline Blob makePlainBlob(std::string_view text) {
    Bytes bytes = bytesOf("BLTE");
    appendBE(bytes, 0, 4);
    append(bytes, bytesOf("N" + std::string(text)));
    return {casckit::md5(bytes), bytes};
}

struct IndexFile {
    casckit::Key name{};
    Bytes bytes;
};

/// An archive index, or a file index if @p offsetWidth is 0, with 4 KiB blocks. @p count replaces
/// the entry count in the footer.
inline IndexFile makeIndex(std::vector<casckit::IndexEntry> entries, int offsetWidth = 4,
                           std::int64_t count = -1) {
    constexpr std::size_t kBlock = 4096;
    std::ranges::sort(entries, {}, &casckit::IndexEntry::eKey);
    const std::size_t perBlock = kBlock / static_cast<std::size_t>(20 + offsetWidth);
    const auto hash8 = [](Bytes& to, std::span<const std::uint8_t> data) {
        const casckit::Key hash = casckit::md5(data);
        append(to, std::span(hash).first(8));
    };

    Bytes blocks;
    Bytes lastKeys;
    Bytes hashes;
    for (std::size_t at = 0; at < entries.size(); at += perBlock) {
        const auto part = std::span(entries).subspan(at, std::min(perBlock, entries.size() - at));
        Bytes block;
        for (const casckit::IndexEntry& entry : part) {
            append(block, entry.eKey);
            appendBE(block, entry.size, 4);
            appendBE(block, entry.offset, offsetWidth);
        }
        block.resize(kBlock);
        append(blocks, block);
        append(lastKeys, part.back().eKey);
        hash8(hashes, block);
    }
    Bytes table = lastKeys;
    append(table, hashes);

    Bytes footer;
    hash8(footer, table);
    append(footer, Bytes{1, 0, 0, kBlock >> 10, static_cast<std::uint8_t>(offsetWidth), 4, 16, 8});
    const auto stored =
        static_cast<std::uint32_t>(count < 0 ? static_cast<std::int64_t>(entries.size()) : count);
    for (int i = 0; i < 4; ++i)
        footer.push_back(static_cast<std::uint8_t>(stored >> (8 * i)));
    Bytes hashed(footer.begin() + 8, footer.end());
    hashed.resize(20);
    hash8(footer, hashed);

    IndexFile file{casckit::md5(footer), blocks};
    append(file.bytes, table);
    append(file.bytes, footer);
    return file;
}

struct InstallFile {
    std::string path;
    casckit::Key cKey{};
    std::uint32_t size = 0;
    bool windows = true; ///< Tagged Windows, otherwise OSX.
};

/// A version 1 install manifest: tags with a bit for each file, then the files.
inline Bytes makeInstallManifest(const std::vector<InstallFile>& files) {
    Bytes bytes = {'I', 'N', 1, 16};
    appendBE(bytes, 2, 2);
    appendBE(bytes, files.size(), 4);
    for (const bool windows : {false, true}) {
        append(bytes, bytesOf(windows ? "Windows" : "OSX"));
        appendBE(bytes, 0, 1);
        appendBE(bytes, 1, 2);
        Bytes mask((files.size() + 7) / 8);
        for (std::size_t i = 0; i < files.size(); ++i)
            if (files[i].windows == windows)
                mask[i / 8] |= static_cast<std::uint8_t>(0x80 >> (i % 8));
        append(bytes, mask);
    }
    for (const InstallFile& file : files) {
        append(bytes, bytesOf(file.path));
        appendBE(bytes, 0, 1);
        append(bytes, file.cKey);
        appendBE(bytes, file.size, 4);
    }
    return bytes;
}

/// A new empty folder that is deleted at the end.
struct TempFolder {
    std::filesystem::path path;

    TempFolder() {
        std::random_device random;
        do
            path = std::filesystem::temp_directory_path() /
                   ("casckit-test-" + std::to_string(random()));
        while (!std::filesystem::create_directory(path));
    }
    ~TempFolder() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
    TempFolder(const TempFolder&) = delete;
    TempFolder& operator=(const TempFolder&) = delete;
};
