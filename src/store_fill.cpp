// SPDX-License-Identifier: BSD-3-Clause
#include "store_fill.h"

#include <algorithm>
#include <map>
#include <memory>
#include <ostream>
#include <utility>

#include <whiteout/storages/casc/mndx_catalog.h>

#include "mirror.h"
#include "output.h"
#include "product.h"
#include "verify.h"

namespace casckit {

namespace fs = std::filesystem;
namespace casc = whiteout::storages::casc;

namespace {

std::uint64_t totalSize(const WantedBlobs& blobs) {
    std::uint64_t bytes = 0;
    for (const auto& [key, size] : blobs)
        bytes += size;
    return bytes;
}

std::uint64_t totalSize(const std::vector<ClientFile>& list) {
    std::uint64_t bytes = 0;
    for (const ClientFile& file : list)
        bytes += file.size;
    return bytes;
}

std::span<const std::uint8_t> bytesOf(const std::string& text) {
    return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}

} // namespace

std::unexpected<ResolveError> badFolder(std::string message) {
    return std::unexpected(ResolveError{ExitFolder, std::move(message)});
}

std::string utf8(const fs::path& path) {
    const std::u8string text = path.u8string();
    return {text.begin(), text.end()};
}

std::expected<Needed, ResolveError> findNeeded(BuildFiles& files, const ResolvedBuild& build,
                                               const Locales& locales) {
    const auto root = files.fetchManifest(build.buildText, "root");
    if (!root)
        return std::unexpected(root.error());
    const auto catalog = casc::MndxCatalog::open(*root, files.encodingBlob());
    if (!catalog)
        return unusable("the root manifest has an unknown format");
    const auto game = selectRequired(catalog->packages(), catalog->records(), locales);
    if (!game)
        return unusable(game.error());

    Needed needed;
    needed.gameFiles = game->files.size();
    needed.packages = game->packages;
    for (const RequiredFile& file : game->files)
        needed.store.emplace(file.eKey, files.encodedSize(file.eKey));
    needed.gameBytes = totalSize(needed.store);
    for (const RequiredFile& file : game->unchecked)
        if (needed.store.emplace(file.eKey, files.encodedSize(file.eKey)).second)
            needed.unchecked.emplace(file.eKey, file.path);
    auto manifests = files.configBlobs(build.buildText);
    if (!manifests)
        return std::unexpected(manifests.error());
    if (const auto dropped = files.dropLost(build.buildText, *manifests); !dropped)
        return std::unexpected(dropped.error());
    needed.store.merge(*manifests);

    auto programs = fetchClientFileList(files, build.buildText);
    if (!programs)
        return std::unexpected(programs.error());
    needed.programs = std::move(*programs);
    return needed;
}

void printNeeded(const Needed& needed, const Locales& locales, std::ostream& out) {
    out << "locales       " << locales.text << " texts, " << locales.assets << " voices\n"
        << "game data     " << needed.gameFiles << " files of " << needed.packages
        << " packages, " << megabytes(needed.gameBytes) << "\n"
        << "programs      " << needed.programs.size() << " files, "
        << megabytes(totalSize(needed.programs)) << std::endl;
}

std::expected<NewBuild, ResolveError> fetchNewBuild(HttpClient& http, const ResolvedBuild& build,
                                                    const Locales& locales) {
    auto files = BuildFiles::open(http, build);
    if (!files)
        return std::unexpected(files.error());
    auto needed = findNeeded(*files, build, locales);
    if (!needed)
        return std::unexpected(needed.error());
    auto patchIndexes = files->fetchPatchIndexes(build.cdnText);
    if (!patchIndexes)
        return std::unexpected(patchIndexes.error());
    auto patchConfig = files->fetchPatchConfig(build.buildText);
    if (!patchConfig)
        return std::unexpected(patchConfig.error());
    auto patchManifest = files->fetchPatchManifest(build.buildText);
    if (!patchManifest)
        return std::unexpected(patchManifest.error());
    std::optional<RawFile> ownConfig;
    if (needsOwnConfig(files->lost()))
        ownConfig = makeOwnConfig(build.buildText, files->lost());
    return NewBuild{std::move(*files),       std::move(*needed),        std::move(*patchIndexes),
                    std::move(*patchConfig), std::move(*patchManifest), std::move(ownConfig)};
}

std::expected<void, ResolveError> useMirrors(HttpClient& http, const std::vector<fs::path>& folders,
                                             std::ostream& out) {
    http.useMirror(nullptr);
    if (folders.empty())
        return {};
    auto mirror = Mirror::open(folders);
    if (!mirror)
        return std::unexpected(ResolveError{ExitUsage, mirror.error()});
    out << "mirror        " << mirror->fileCount() << " files" << std::endl;
    http.useMirror(std::make_shared<Mirror>(std::move(*mirror)));
    return {};
}

std::expected<std::vector<std::string>, ResolveError> dropMissing(
    HttpClient& http, const BuildFiles& files, Needed& needed, const fs::path& folder,
    const casc::RawStoreWriter* writer) {
    WantedBlobs wanted = needed.store;
    std::erase_if(wanted, [&](const auto& blob) { return writer && writer->hasBlob(blob.first); });
    std::multimap<Key, const ClientFile*> programs;
    for (const ClientFile& file : needed.programs) {
        if (!folder.empty() && hasClientFile(folder, file))
            continue;
        const auto blob = files.blobOf(file.path, file.cKey);
        if (!blob)
            return std::unexpected(blob.error());
        programs.emplace(blob->first, &file);
        wanted.insert(*blob);
    }

    const BlobPlan plan = files.plan(wanted);
    std::vector<std::size_t> gone = plan.unlisted;
    for (int round = 0; round < 2; ++round) { // Twice, as in BuildFiles::dropLost().
        std::vector<std::vector<std::string>> urls;
        for (const std::size_t i : gone)
            urls.push_back(plan.downloads[i].urls);
        const auto there = http.probeAll(urls);
        std::vector<std::size_t> still;
        for (std::size_t i = 0; i < there.size(); ++i) {
            if (there[i])
                continue;
            if (there[i].error().failure != FetchFailure::Missing)
                return std::unexpected(toError("a needed file", there[i].error()));
            still.push_back(gone[i]);
        }
        gone = std::move(still);
    }

    std::vector<std::string> dropped;
    std::vector<std::string> missing;
    for (const std::size_t i : gone) {
        const Key& key = plan.blobs[i].front().eKey;
        const auto [first, last] = programs.equal_range(key);
        for (auto at = first; at != last; ++at)
            (isOptionalProgram(*at->second) ? dropped : missing).push_back(at->second->path);
        if (const auto at = needed.unchecked.find(key); at != needed.unchecked.end()) {
            dropped.push_back(at->second);
            needed.store.erase(key);
        } else if (needed.store.contains(key)) {
            missing.push_back("game file " + toHex(key));
        }
    }
    if (!missing.empty()) {
        constexpr std::size_t kMost = 5;
        std::string text = "no server has " + std::to_string(missing.size()) + " needed file" +
                           (missing.size() > 1 ? "s" : "") + " of this build any more: ";
        for (std::size_t i = 0; i < std::min(missing.size(), kMost); ++i)
            text += (i > 0 ? ", " : "") + missing[i];
        if (missing.size() > kMost)
            text += " and others";
        if (!http.mirror())
            text += ". A folder with copies can be given with --mirror";
        return std::unexpected(ResolveError{ExitBuildNotUsable, std::move(text)});
    }
    std::erase_if(needed.programs, [&](const ClientFile& file) {
        return std::ranges::find(dropped, file.path) != dropped.end();
    });
    return dropped;
}

std::string leftOut(const BuildFiles& files, const std::vector<std::string>& dropped,
                    std::ostream& err) {
    std::string words;
    std::string text;
    for (const std::vector<std::string>* const list : {&files.lost(), &dropped})
        for (const std::string& name : *list) {
            words += (words.empty() ? "" : " ") + name;
            text += (text.empty() ? "" : ", ") + name;
        }
    if (!words.empty())
        err << "casckit: no server has these parts of the build any more, so they are left out: "
            << text << "\n";
    if (needsOwnConfig(files.lost()))
        err << "casckit: the client gets a build config of its own that does not name them; all "
               "other files are Blizzard's\n";
    return words;
}

std::string spaceProblem(const NewBuild& newBuild, const casc::RawStoreWriter* writer,
                         const fs::path& folder, const FreeSpace& query) {
    std::uint64_t space = kSpareSpace + totalSize(newBuild.needed.programs);
    for (const std::vector<RawFile>* const list :
         {&newBuild.files.indexFiles(), &newBuild.patchIndexes})
        for (const RawFile& index : *list)
            space += index.bytes.size();
    for (const auto& [key, size] : newBuild.needed.store)
        space += writer && writer->hasBlob(key) ? 0 : size;
    return spaceProblem(folder, space, query);
}

std::expected<void, ResolveError> stageClientFiles(HttpClient& http, const BuildFiles& files,
                                                   std::vector<ClientFile> list,
                                                   const fs::path& folder, std::ostream& out) {
    const std::size_t total = list.size();
    std::erase_if(list, [&](const ClientFile& file) {
        return hasClientFile(folder, file) || hasStagedFile(folder, file);
    });
    const auto wanted = blobsOf(files, list);
    if (!wanted)
        return std::unexpected(wanted.error());
    const BlobPlan plan = files.plan(*wanted);
    out << "programs      " << total << " files, " << total - list.size()
        << " there already, " << megabytes(plan.bytes) << " to download" << std::endl;

    std::multimap<Key, const ClientFile*> filesOf;
    for (const ClientFile& file : list)
        filesOf.emplace(files.blobOf(file.path, file.cKey)->first, &file);
    const auto done = fetchBlobs(
        http, plan, "program files",
        [&](const Key& eKey, std::span<const std::uint8_t> blob) -> std::optional<ResolveError> {
            const auto [first, last] = filesOf.equal_range(eKey);
            for (auto it = first; it != last; ++it) {
                const ClientFile& file = *it->second;
                const auto content = decodeBlob(file.path, file.cKey, blob);
                if (!content)
                    return content.error();
                const std::string problem = stageClientFile(folder, file, *content);
                if (!problem.empty())
                    return ResolveError{ExitFolder, problem};
            }
            return std::nullopt;
        });
    if (!done)
        return done;
    for (const ClientFile& file : list)
        if (!hasStagedFile(folder, file))
            return badFolder(file.path + " is not on the disk as it was written");
    return {};
}

std::expected<void, ResolveError> placeClientFiles(const std::vector<ClientFile>& list,
                                                   const fs::path& folder) {
    for (const ClientFile& file : list)
        if (!hasClientFile(folder, file))
            if (const std::string problem = placeClientFile(folder, file); !problem.empty())
                return badFolder(problem);
    return {};
}

std::expected<casc::RawStoreWriter, ResolveError> openStore(const fs::path& folder) {
    casc::RawAppendError why = casc::RawAppendError::None;
    auto writer = casc::RawStoreWriter::append(
        utf8(folder), {.dataFolder = dataFolderIn(folder)}, &why);
    if (writer)
        return std::move(*writer);
    switch (why) {
    case casc::RawAppendError::Damaged:
        return std::unexpected(ResolveError{
            ExitDamaged, "its game data is damaged; 'casckit verify' lists the problems. Install "
                         "into a new folder"});
    case casc::RawAppendError::InUse:
        return badFolder("the game is running; close it first");
    case casc::RawAppendError::Inaccessible:
        return badFolder("its game data cannot be read or changed");
    default:
        return badFolder("its game data is in a state that casckit cannot add to; install into a "
                         "new folder");
    }
}

std::expected<void, ResolveError> fillStore(HttpClient& http, const NewBuild& newBuild,
                                            const ResolvedBuild& build,
                                            const std::string& buildInfo,
                                            casc::RawStoreWriter& writer, const fs::path& folder,
                                            const InstallEnvironment& environment,
                                            std::ostream& out, std::ostream& err) {
    const BuildFiles& files = newBuild.files;
    const Needed& needed = newBuild.needed;
    const auto failed = [&](const std::string& what) {
        // The client's index has a record of this file that a new one cannot replace.
        const std::string hint =
            writer.error() == casc::RawStoreError::KeyBlocked ? "; install into a new folder" : "";
        return ResolveError{ExitFolder, "cannot write " + what + ": " + writer.detail() + hint};
    };
    // Already here, and one of the largest.
    if (const auto eKey = keyFromHex(build.buildText.words("encoding")[1]);
        !writer.hasBlob(*eKey) && !writer.addBlob(*eKey, files.encodingBlob()))
        return std::unexpected(failed("the encoding table"));

    WantedBlobs missing = needed.store;
    std::erase_if(missing, [&](const auto& blob) { return writer.hasBlob(blob.first); });
    const std::uint64_t total = totalSize(missing);
    out << "game data     " << needed.store.size() - missing.size() << " of "
        << needed.store.size() << " files there, " << megabytes(total) << " to download"
        << std::endl;
    {
        ProgressLine line("downloaded", environment.progress ? &err : nullptr);
        std::uint64_t done = 0;
        const auto fetched = fetchBlobs(
            http, files.plan(missing), "game data",
            [&](const Key& eKey,
                std::span<const std::uint8_t> blob) -> std::optional<ResolveError> {
                if (!writer.addBlob(eKey, blob))
                    return failed("the game data");
                line.update(done += blob.size(), total);
                return std::nullopt;
            });
        if (!fetched)
            return fetched;
    }
    if (newBuild.patchManifest) {
        const auto eKey = keyFromHex(newBuild.patchManifest->key);
        if (!writer.hasBlob(*eKey) && !writer.addRawBlob(*eKey, newBuild.patchManifest->bytes))
            return std::unexpected(failed("the patch manifest"));
    }

    if (const auto staged = stageClientFiles(http, files, needed.programs, folder, out); !staged)
        return staged;

    for (const auto& [key, config] : {std::pair(build.buildConfig, build.buildText.text()),
                                      std::pair(build.cdnConfig, build.cdnText.text())})
        if (!writer.addConfig(key, bytesOf(config)))
            return std::unexpected(failed("config " + key));
    for (const std::optional<RawFile>& config : {newBuild.patchConfig, newBuild.ownConfig})
        if (config && !writer.addConfig(config->key, config->bytes))
            return std::unexpected(failed("config " + config->key));
    for (const std::vector<RawFile>* const list : {&files.indexFiles(), &newBuild.patchIndexes})
        for (const RawFile& index : *list)
            if (!writer.addArchiveIndex(index.key, index.bytes))
                return std::unexpected(failed("index " + index.key));
    if (const auto placed = placeClientFiles(needed.programs, folder); !placed)
        return placed;
    if (!writer.finish(bytesOf(buildInfo)))
        return std::unexpected(failed("the store's index"));
    return {};
}

ExitCode verifyAtEnd(const fs::path& folder, const InstallEnvironment& environment,
                     std::ostream& out, std::ostream& err) {
    out << "reading all game data again to check it" << std::endl;
    const ExitCode code = verifyFolder(folder, false, environment.progress, out, err);
    if (code != ExitOk)
        err << "casckit: " << folder
            << (code == ExitNotChecked
                    ? ": some game data could not be read; run 'casckit verify' on it\n"
                    : ": the install is damaged and cannot be repaired; nothing was deleted. "
                      "Install into another folder, and check the disk\n");
    return code;
}

int report(const ResolveError& error, const fs::path& folder, std::ostream& err) {
    err << "casckit: ";
    if (error.code == ExitFolder || error.code == ExitDamaged)
        err << folder << ": ";
    err << error.message << "\n";
    return error.code;
}

} // namespace casckit
