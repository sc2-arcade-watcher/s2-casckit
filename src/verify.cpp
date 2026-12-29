// SPDX-License-Identifier: BSD-3-Clause
#include "verify.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <ostream>
#include <system_error>

#include "build_files.h"
#include "install_folder.h"
#include "output.h"
#include "product.h"

namespace casckit {
namespace {

namespace fs = std::filesystem;
namespace casc = whiteout::storages::casc;

constexpr std::string_view kHelp = R"(usage: casckit verify <folder> [options]

Check the game data in an install folder: that every file its index lists is
there and matches its checksum, and that all is laid out the way the client
needs it. Files that the index does not list are not noticed as missing.
Nothing is changed or downloaded, and all of the data is read, which can take
minutes. The program files (Versions, Support64, Support) are not checked.

Do not run it while the game is running: the client changes the data.

  --json    print JSON
  --help    print this text

exit codes: 0 ok, 2 usage, 5 no game data in this folder, 6 damaged,
            7 not checked in full, because something could not be read
)";

/// Problems to print. A store can have one for each of its files.
constexpr std::size_t kMaxPrinted = 1000;

/// Fixed words: scripts may rely on them.
std::string_view wordFor(casc::StoreProblemKind kind) {
    using enum casc::StoreProblemKind;
    switch (kind) {
    case Unreadable:
        return "unreadable";
    case BuildInfo:
        return "build-info";
    case ConfigMissing:
        return "config-missing";
    case ConfigDamaged:
        return "config-damaged";
    case IndexMissing:
        return "index-missing";
    case IndexDamaged:
        return "index-damaged";
    case BucketMissing:
        return "bucket-missing";
    case UnfinishedIdx:
        return "unfinished-idx";
    case IdxDamaged:
        return "idx-damaged";
    case IdxLayout:
        return "idx-layout";
    case WrongBucket:
        return "wrong-bucket";
    case Journal:
        return "journal";
    case OutOfSegment:
        return "out-of-segment";
    case SegmentMissing:
        return "segment-missing";
    case RepairMarker:
        return "repair-marker";
    case LocalHeader:
        return "local-header";
    case RecordMismatch:
        return "record-mismatch";
    case Overlap:
        return "overlap";
    case DamagedBlob:
        return "damaged-blob";
    }
    return "other";
}

void printJson(const casc::StoreVerifyReport& report, ExitCode code, std::size_t printed,
               std::ostream& out) {
    out << "{\"result\":"
        << (code == ExitOk        ? "\"ok\""
            : code == ExitDamaged ? "\"damaged\""
                                  : "\"not-checked\"")
        << ",\"program_files_checked\":false,\"configs\":" << report.configs
        << ",\"indexes\":" << report.indices << ",\"idx_files\":" << report.idxFiles
        << ",\"records\":" << report.records << ",\"journal_slots\":" << report.journalSlots
        << ",\"blobs\":" << report.blobs << ",\"raw_blobs\":" << report.rawBlobs
        << ",\"partial_blobs\":" << report.partialBlobs
        << ",\"problem_count\":" << report.problems.size() << ",\"problems\":[";
    for (std::size_t i = 0; i < printed; ++i) {
        const casc::StoreProblem& problem = report.problems[i];
        out << (i > 0 ? "," : "") << "{\"kind\":" << jsonString(wordFor(problem.kind))
            << ",\"file\":" << jsonString(problem.file) << ",\"text\":" << jsonString(problem.text)
            << "}";
    }
    out << "]}\n";
}

/// The library does not look at this file, but the client does not start without it. For an install
/// of casckit only.
void checkPatchConfig(const fs::path& folder, const std::string& dataFolder,
                      casc::StoreVerifyReport& report) {
    const auto installed = readInstalled(folder);
    if (!installed)
        return;
    const auto build = readLocalConfig(folder, installed->buildConfig);
    if (!build || build->words("patch-config").empty())
        return;
    if (const auto key = missingPatchConfig(folder, *build))
        report.problems.push_back({casc::StoreProblemKind::ConfigMissing,
                                   dataFolder + "/config/" + key->substr(0, 2) + "/" +
                                       key->substr(2, 2) + "/" + *key,
                                   "the patch config is missing or damaged; 'casckit update' "
                                   "with the installed build brings it back"});
    else
        ++report.configs;
}

} // namespace

std::expected<VerifyOptions, std::string> parseVerifyArgs(
    const std::vector<std::string_view>& args) {
    VerifyOptions options;
    for (const std::string_view arg : args) {
        const std::string name(arg);
        if (name == "--json")
            options.json = true;
        else if (name == "--help" || name == "-h")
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

ExitCode verdict(const casc::StoreVerifyReport& report) {
    if (report.ok())
        return ExitOk;
    const bool damaged = std::ranges::any_of(report.problems, [](const casc::StoreProblem& p) {
        return p.kind != casc::StoreProblemKind::Unreadable;
    });
    return damaged ? ExitDamaged : ExitNotChecked;
}

void printReport(const casc::StoreVerifyReport& report, ExitCode code, bool json,
                 std::ostream& out) {
    const std::size_t count = report.problems.size();
    const std::size_t printed = std::min(count, kMaxPrinted);
    if (json)
        return printJson(report, code, printed, out);

    out << "good          " << report.configs << " configs, " << report.indices << " indexes, "
        << report.blobs << " files\n"
        << "listed        " << report.records << " records in " << report.idxFiles
        << " .idx files, " << report.journalSlots << " journal slots\n";
    if (report.rawBlobs > 0)
        out << "no checksum   " << report.rawBlobs << " patch manifests\n";
    if (report.partialBlobs > 0)
        out << "in part       " << report.partialBlobs
            << " files the client has not loaded in full; what is there was checked\n";
    out << "not checked   the program files (Versions, Support64, Support)\n";
    for (std::size_t i = 0; i < printed; ++i) {
        const casc::StoreProblem& problem = report.problems[i];
        out << wordFor(problem.kind) << ": " << problem.file << ": " << problem.text << "\n";
    }
    if (count > printed)
        out << "and " << count - printed << " more problems\n";
    if (code == ExitOk)
        out << "result        ok\n";
    else if (code == ExitDamaged)
        out << "result        damaged, " << count << (count == 1 ? " problem\n" : " problems\n");
    else
        out << "result        could not be checked in full; no damage found in the rest\n";
}

ExitCode verifyFolder(const fs::path& folder, bool json, bool progress, std::ostream& out,
                      std::ostream& err) {
    casc::StoreVerifyOptions how;
    how.dataFolder = dataFolderIn(folder);
    std::error_code error;
    const fs::path store = folder / how.dataFolder;
    if (!fs::is_directory(store, error)) {
        std::error_code ignored;
        const bool absent =
            !error || fs::status(store, ignored).type() == fs::file_type::not_found;
        err << "casckit: " << folder << ": "
            << (absent ? "there is no " + how.dataFolder + " folder in it" : error.message())
            << "\n";
        return ExitFolder;
    }

    // All of them, because the result depends on the kinds.
    how.maxProblems = std::numeric_limits<std::size_t>::max();
    ProgressLine line("checked", progress ? &err : nullptr);
    how.progress = [&line](std::uint64_t done, std::uint64_t total) {
        line.update(done, total);
        return true;
    };
    const std::u8string name = folder.u8string();
    casc::StoreVerifyReport report =
        casc::verifyStore(std::string(name.begin(), name.end()), how);
    line.clear();
    checkPatchConfig(folder, how.dataFolder, report);

    ExitCode code = verdict(report);
    // The library calls a store without this folder unreadable.
    if (code == ExitNotChecked && fs::status(store / "data", error).type() ==
                                      fs::file_type::not_found)
        code = ExitDamaged;
    printReport(report, code, json, out);
    return code;
}

int runVerify(const std::vector<std::string_view>& args, bool progress, std::ostream& out,
              std::ostream& err) {
    const auto options = parseVerifyArgs(args);
    if (!options) {
        err << "casckit: " << options.error() << "\nTry 'casckit verify --help'.\n";
        return ExitUsage;
    }
    if (options->help) {
        out << kHelp;
        return ExitOk;
    }
    return verifyFolder(options->folder, options->json, progress, out, err);
}

} // namespace casckit
