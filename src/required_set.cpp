// SPDX-License-Identifier: BSD-3-Clause
#include "required_set.h"

#include <algorithm>

namespace casckit {

namespace {

/// Sort by CKey and keep one file for each content.
void onePerContent(std::vector<RequiredFile>& files) {
    std::ranges::sort(files, {}, &RequiredFile::cKey);
    const auto repeated = std::ranges::unique(files, {}, &RequiredFile::cKey);
    files.erase(repeated.begin(), repeated.end());
}

/// Lower case, and '/' between folders.
std::string normalized(std::string_view path) {
    std::string result(path);
    for (char& c : result) {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
        else if (c == '\\')
            c = '/';
    }
    return result;
}

} // namespace

bool isRequiredPackage(std::string_view package, const Locales& locales) {
    const std::string path = normalized(package);
    if (!path.starts_with("mods/") && !path.starts_with("campaigns/"))
        return false;
    const std::string_view name = std::string_view(path).substr(path.rfind('/') + 1);
    const std::size_t dot = name.rfind('.');
    const std::string_view stem = name.substr(0, dot);
    const std::string_view extension =
        dot == std::string_view::npos ? std::string_view{} : name.substr(dot + 1);
    return extension == "sc2mod" || extension == "sc2campaign" || extension == "stormmod" ||
           stem.starts_with("base") || stem.starts_with("teen") || stem == normalized(locales.text) ||
           stem == normalized(locales.assets);
}

std::expected<RequiredSet, std::string> selectRequired(
    const std::vector<std::string>& packages,
    std::span<const whiteout::storages::casc::MndxRecord> records, const Locales& locales) {
    RequiredSet result;
    std::vector<bool> required;
    for (const std::string& package : packages) {
        required.push_back(isRequiredPackage(package, locales));
        result.packages += required.back();
    }
    for (const auto& record : records) {
        if (record.packageIndex >= required.size() || record.nameOffset > record.path.size())
            return std::unexpected("the root manifest is damaged at " + record.path);
        if (!required[record.packageIndex])
            continue;
        const std::string file =
            normalized(std::string_view(record.path).substr(record.nameOffset));
        if (record.eKey == Key{})
            return std::unexpected("the encoding table lacks " + record.path);
        if (file.starts_with("versions/") || file.starts_with("shaders/")) {
            result.unchecked.push_back({record.cKey, record.eKey, record.path});
            continue;
        }
        ++result.records;
        result.files.push_back({record.cKey, record.eKey});
    }
    onePerContent(result.files);
    onePerContent(result.unchecked);
    std::erase_if(result.unchecked, [&](const RequiredFile& file) {
        return std::ranges::binary_search(result.files, file.cKey, {}, &RequiredFile::cKey);
    });
    return result;
}

} // namespace casckit
