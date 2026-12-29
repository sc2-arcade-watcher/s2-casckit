// SPDX-License-Identifier: BSD-3-Clause
#include "store_read.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <span>
#include <system_error>

#include "blob_check.h"
#include "bytes.h"
#include "product.h"

namespace casckit {
namespace {

namespace fs = std::filesystem;

// An .idx file: a header of 40 bytes, then the records, of nine bytes of the key, five bytes with
// the place (big-endian) and four with the size (little-endian).
constexpr std::size_t kIdxHeader = 40;
constexpr std::size_t kRecord = 18;
constexpr std::size_t kKeyBytes = 9;
constexpr int kOffsetBits = 30;
constexpr std::size_t kBlobHeader = 30; ///< In a data file: the reversed key, the size and hashes.

std::size_t bucketOf(const Key& eKey) {
    unsigned x = 0;
    for (std::size_t i = 0; i < kKeyBytes; ++i)
        x ^= eKey[i];
    return (x ^ (x >> 4)) & 0xf;
}

struct IdxName {
    std::size_t bucket = 0;
    std::uint32_t generation = 0;
};

/// "<two hex digits, the bucket><eight hex digits, the generation>.idx".
std::optional<IdxName> parseIdxName(const fs::path& path) {
    const std::u8string whole = path.filename().u8string();
    const std::string name(whole.begin(), whole.end());
    if (name.size() != 14 || !name.ends_with(".idx"))
        return std::nullopt;
    IdxName parsed;
    const char* const text = name.data();
    const auto bucket = std::from_chars(text, text + 2, parsed.bucket, 16);
    const auto generation = std::from_chars(text + 2, text + 10, parsed.generation, 16);
    if (bucket.ptr != text + 2 || generation.ptr != text + 10 || parsed.bucket >= 16)
        return std::nullopt;
    return parsed;
}

} // namespace

std::expected<StoreReader, std::string> StoreReader::open(const fs::path& folder) {
    StoreReader reader;
    reader.data_ = folder / dataFolderIn(folder) / "data";
    std::array<std::optional<std::uint32_t>, 16> generations;
    std::array<fs::path, 16> newest;
    std::error_code error;
    fs::directory_iterator entry(reader.data_, error);
    for (; !error && entry != fs::directory_iterator(); entry.increment(error)) {
        const auto name = parseIdxName(entry->path());
        if (name && (!generations[name->bucket] || *generations[name->bucket] < name->generation)) {
            generations[name->bucket] = name->generation;
            newest[name->bucket] = entry->path();
        }
    }
    if (error)
        return std::unexpected("cannot read its game data: " + error.message());

    for (std::size_t i = 0; i < newest.size(); ++i) {
        const auto damaged = std::unexpected(
            "the index of its game data is damaged; 'casckit verify' lists the problems");
        if (newest[i].empty())
            return damaged;
        std::ifstream in(newest[i], std::ios::binary);
        const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};
        const std::span<const std::uint8_t> all(bytes);
        // Version 7, this bucket, and the widths of the fields.
        const std::array<std::uint8_t, 8> expected{
            7, 0, static_cast<std::uint8_t>(i), 0, 4, 5, kKeyBytes, kOffsetBits};
        if (all.size() < kIdxHeader || !std::ranges::equal(all.subspan(8, 8), expected))
            return damaged;
        const std::uint64_t size = readLE(all.subspan(32, 4));
        if (size % kRecord != 0 || size > all.size() - kIdxHeader)
            return damaged;
        const auto records = all.subspan(kIdxHeader, static_cast<std::size_t>(size));
        reader.buckets_[i].assign(records.begin(), records.end());
    }
    return reader;
}

std::optional<StoreReader::Place> StoreReader::find(const Key& eKey) const {
    const std::span<const std::uint8_t> records(buckets_[bucketOf(eKey)]);
    const auto wanted = std::span<const std::uint8_t>(eKey).first(kKeyBytes);
    std::size_t low = 0;
    std::size_t high = records.size() / kRecord;
    while (low < high) {
        const std::size_t middle = low + (high - low) / 2;
        const auto key = records.subspan(middle * kRecord, kKeyBytes);
        if (std::ranges::lexicographical_compare(key, wanted))
            low = middle + 1;
        else
            high = middle;
    }
    if (low == records.size() / kRecord)
        return std::nullopt;
    const auto record = records.subspan(low * kRecord, kRecord);
    if (!std::ranges::equal(record.first(kKeyBytes), wanted))
        return std::nullopt;
    const std::uint64_t place = readBE(record.subspan(kKeyBytes, 5));
    return Place{static_cast<std::uint32_t>(place >> kOffsetBits),
                 static_cast<std::uint32_t>(place & ((1u << kOffsetBits) - 1)),
                 static_cast<std::uint32_t>(readLE(record.subspan(kKeyBytes + 5, 4)))};
}

std::expected<std::vector<std::uint8_t>, std::string> StoreReader::read(const Key& eKey) const {
    const auto place = find(eKey);
    if (!place)
        return std::unexpected("blob " + toHex(eKey) + " is not in the game data");
    char name[16];
    std::snprintf(name, sizeof(name), "data.%03u", static_cast<unsigned>(place->segment));
    const auto damaged =
        std::unexpected("blob " + toHex(eKey) + " in " + name + " is damaged or cut off");
    if (place->size <= kBlobHeader || place->size > (1u << kOffsetBits))
        return damaged;
    std::ifstream in(data_ / name, std::ios::binary);
    in.seekg(static_cast<std::streamoff>(place->offset) +
             static_cast<std::streamoff>(kBlobHeader));
    std::vector<std::uint8_t> blob(place->size - kBlobHeader);
    // https://en.cppreference.com/w/cpp/language/reinterpret_cast: char may alias.
    if (!in.read(reinterpret_cast<char*>(blob.data()), static_cast<std::streamsize>(blob.size())) ||
        !blobDefect(eKey, blob).empty())
        return damaged;
    return blob;
}

} // namespace casckit
