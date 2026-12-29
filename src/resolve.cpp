// SPDX-License-Identifier: BSD-3-Clause
#include "resolve.h"

#include <algorithm>
#include <charconv>
#include <ostream>
#include <system_error>
#include <utility>

#include "md5.h"
#include "ngdp_text.h"
#include "output.h"
#include "product.h"

namespace casckit {
namespace {

constexpr std::string_view kHelp =
    R"(usage: casckit resolve [options]

Print the build to install: the live one if the version server answers and its
configs match their keys, otherwise the newest build pinned in this program.

  --build <n>             this build; it must be live or pinned
  --cdn-region <r>        content servers to use: us, eu, kr, tw, cn (default: us)
  --product <p>           s2 (global, the default), s2t (public test) or s2c
                          (China); hero or herot (public test) for Heroes of
                          the Storm
  --version-region <r>    row of the version list to read (default: us, and cn
                          for s2c)
  --check-pin             check instead that the configs and archives of the
                          pinned builds are still offered, and that the live
                          build is one of them
  --json                  print JSON
  --help                  print this text

exit codes: 0 ok, 2 usage, 3 server not reachable, 4 build not usable
)";

ExitCode exitCode(FetchFailure failure) {
    return failure == FetchFailure::Network ? ExitNetwork : ExitBuildNotUsable;
}

std::optional<std::uint32_t> parseBuild(std::string_view text) {
    std::uint32_t build = 0;
    const char* const end = text.data() + text.size();
    const auto [stop, error] = std::from_chars(text.data(), end, build);
    if (error != std::errc{} || stop != end)
        return std::nullopt;
    return build;
}

/// Regions are looked up in tables.
bool isName(std::string_view text) {
    return !text.empty() && text.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") ==
                                std::string_view::npos;
}

std::expected<VersionTable, ResolveError> fetchTable(HttpClient& http, const std::string& product,
                                                     const std::string& name) {
    // The same tables are served under every region's host name.
    const std::string url = "https://us.version.battle.net/v2/products/" + product + "/" + name;
    const auto body = http.get({url});
    if (!body)
        return std::unexpected(toError("version server", body.error()));
    auto table = VersionTable::parse({reinterpret_cast<const char*>(body->data()), body->size()});
    if (!table)
        return std::unexpected(
            ResolveError{ExitNetwork, "version server: " + url + ": " + table.error()});
    return std::move(*table);
}

/// Listed with https as well, but without a certificate for its name, so that no request succeeds.
constexpr std::string_view kNoCertificate = "https://blizzard.gcdn.cloudn.co.kr";

/// The servers of a `cdns` row whose address begins with @p scheme.
std::vector<std::string> serversOf(const VersionTable& table, std::size_t row,
                                   std::string_view scheme) {
    std::vector<std::string> servers;
    for (std::string_view server : splitWords(table.cell(row, "Servers").value_or(""))) {
        if (!server.starts_with(scheme) || server.starts_with(kNoCertificate))
            continue;
        server = server.substr(0, server.find('?'));
        while (server.ends_with('/'))
            server.remove_suffix(1);
        servers.emplace_back(server);
    }
    return servers;
}

/// The https servers of a `cdns` row. `Hosts` lists plain-http names, some of which have another
/// name for https, so it is only used when `Servers` has no https entry.
std::vector<std::string> httpsServers(const VersionTable& table, std::size_t row) {
    std::vector<std::string> servers = serversOf(table, row, "https://");
    if (servers.empty())
        for (const std::string_view host : splitWords(table.cell(row, "Hosts").value_or("")))
            servers.push_back("https://" + std::string(host));
    return servers;
}

std::expected<Cdn, ResolveError> findCdn(HttpClient& http, const ResolveOptions& options,
                                         const PinList* pins) {
    const Cdn* const pinned = pins ? pins->findCdn(options.cdnRegion) : nullptr;
    const auto table = fetchTable(http, options.product, "cdns");
    if (table) {
        if (const auto row = table->findRow("Name", options.cdnRegion)) {
            Cdn cdn{std::string(table->cell(*row, "Path").value_or("")),
                    httpsServers(*table, *row)};
            cdn.plainServers = serversOf(*table, *row, "http://");
            cdn.clientHosts = table->cell(*row, "Hosts").value_or("");
            for (const std::string_view server :
                 splitWords(table->cell(*row, "Servers").value_or("")))
                if (server.starts_with("http://"))
                    cdn.clientServers.append(cdn.clientServers.empty() ? "" : " ").append(server);
            if (!cdn.path.empty() && !cdn.servers.empty())
                return cdn;
        }
    }
    if (pinned)
        return *pinned;
    if (!table)
        return std::unexpected(table.error());
    return std::unexpected(
        ResolveError{ExitUsage, "no content servers listed for region " + options.cdnRegion});
}

std::expected<ConfigText, FetchError> fetchConfig(HttpClient& http, const Cdn& cdn,
                                                  const std::string& key) {
    const auto body = http.get(cdnUrls(cdn, "config", key),
                               [&](const Body& bytes) { return md5Hex(bytes) == key; });
    if (!body)
        return std::unexpected(body.error());
    return ConfigText::parse({reinterpret_cast<const char*>(body->data()), body->size()});
}

/// The archive keys of a CDN config, or an empty list if it has none or a malformed one.
std::vector<std::string> archiveKeys(const ConfigText& cdnConfig) {
    std::vector<std::string> keys;
    for (const std::string_view key : cdnConfig.words("archives")) {
        if (!isHexKey(key))
            return {};
        keys.emplace_back(key);
    }
    return keys;
}

struct Configs {
    ConfigText build;
    ConfigText cdn;
    std::size_t archives = 0;
};

/// Download and check both configs.
std::expected<Configs, ResolveError> fetchConfigs(HttpClient& http, const Cdn& cdn,
                                                  const std::string& buildKey,
                                                  const std::string& cdnKey) {
    auto build = fetchConfig(http, cdn, buildKey);
    if (!build)
        return std::unexpected(toError("build config " + buildKey, build.error()));
    for (const std::string_view field : {"root", "encoding", "install"}) {
        const auto keys = build->words(field);
        if (keys.empty() || !std::ranges::all_of(keys, isHexKey))
            return std::unexpected(ResolveError{ExitBuildNotUsable, "build config " + buildKey +
                                                                        " has no usable '" +
                                                                        std::string(field) + "'"});
    }
    auto config = fetchConfig(http, cdn, cdnKey);
    if (!config)
        return std::unexpected(toError("CDN config " + cdnKey, config.error()));
    const std::size_t archives = archiveKeys(*config).size();
    if (archives == 0)
        return std::unexpected(
            ResolveError{ExitBuildNotUsable, "CDN config " + cdnKey + " has no usable 'archives'"});
    return Configs{std::move(*build), std::move(*config), archives};
}

/// @p result, which names the product and the servers, filled with the build of @p keys once both
/// its configs are checked.
std::expected<ResolvedBuild, ResolveError> openBuild(HttpClient& http, ResolvedBuild result,
                                                     const BuildKeys& keys) {
    auto configs = fetchConfigs(http, result.cdn, keys.buildConfig, keys.cdnConfig);
    if (!configs)
        return std::unexpected(configs.error());
    result.build = keys.build;
    result.version = keys.version;
    result.buildConfig = keys.buildConfig;
    result.cdnConfig = keys.cdnConfig;
    result.archives = configs->archives;
    result.buildText = std::move(configs->build);
    result.cdnText = std::move(configs->cdn);
    return result;
}

/// Open a build that Blizzard no longer offers, as far as its configs can be had: from a mirror, or
/// because a server still has them.
std::expected<ResolvedBuild, ResolveError> openKnown(HttpClient& http, const ResolvedBuild& start,
                                                     const KnownBuild& known,
                                                     const std::vector<std::string>& cdnConfigs) {
    const std::string name = "build " + std::to_string(known.build) + " (" + known.version + ")";
    const auto fail = [&](const std::string& why) {
        return std::unexpected(ResolveError{ExitBuildNotUsable, name + " " + why});
    };
    if (known.state == KnownState::Encrypted)
        return fail("is known, but its build config is encrypted");
    if (known.state == KnownState::OldFormat)
        return fail("is from before StarCraft II 3.0 and has an older format, which casckit cannot "
                    "install");
    std::string detail;
    for (const std::string& buildConfig : known.buildConfigs)
        for (const std::string& cdnConfig : cdnConfigs) {
            auto opened =
                openBuild(http, start, {known.build, known.version, buildConfig, cdnConfig});
            if (opened || opened.error().code != ExitBuildNotUsable)
                return opened;
            detail = ": " + opened.error().message;
        }
    return fail(known.state == KnownState::Gone
                    ? "is no longer offered by Blizzard, and no copy of all its files is known" +
                          detail
                    : "is no longer offered by Blizzard; it needs a folder with copies of its "
                      "files (install --mirror)" +
                          detail);
}

const PinList* findPins(const std::vector<PinList>& pins, const std::string& product) {
    const auto it = std::ranges::find(pins, product, &PinList::product);
    return it == pins.end() ? nullptr : &*it;
}

// --- --check-pin -----------------------------------------------------------

struct ListReport {
    std::size_t builds = 0;
    std::size_t checked = 0;
    std::vector<std::string> missing; ///< Or damaged.
    std::vector<std::string> unreachable;
    std::optional<std::uint32_t> notListed; ///< The live build, if the list lacks it.

    void add(const std::string& what, const FetchError* error) {
        ++checked;
        if (!error)
            return;
        if (error->failure == FetchFailure::Network)
            unreachable.push_back(what);
        else
            missing.push_back(error->failure == FetchFailure::Damaged ? what + " (damaged)" : what);
    }
};

/// Check the configs of @p builds, and the archives that the listed CDN config names.
ListReport checkList(HttpClient& http, const Cdn& cdn, const PinList& pins,
                     const std::vector<const Pin*>& builds) {
    ListReport report;
    report.builds = builds.size();
    for (const Pin* const pin : builds) {
        const auto config = fetchConfig(http, cdn, pin->buildConfig);
        report.add("build config " + pin->buildConfig + " of build " + std::to_string(pin->build),
                   config ? nullptr : &config.error());
    }
    const auto config = fetchConfig(http, cdn, pins.cdnConfig);
    report.add("CDN config " + pins.cdnConfig, config ? nullptr : &config.error());
    if (!config)
        return report;
    const std::vector<std::string> archives = archiveKeys(*config);
    std::vector<std::vector<std::string>> files;
    for (const std::string& archive : archives)
        files.push_back(cdnUrls(cdn, "data", archive, ".index"));
    const auto results = http.probeAll(files);
    for (std::size_t i = 0; i < results.size(); ++i)
        report.add("archive index " + archives[i], results[i] ? nullptr : &results[i].error());
    return report;
}

// --- Output ----------------------------------------------------------------

std::string jsonList(const std::vector<std::string>& list) {
    std::string json = "[";
    for (const std::string& text : list) {
        if (json.size() > 1)
            json += ',';
        json += jsonString(text);
    }
    return json + ']';
}

void printBuild(const ResolvedBuild& r, bool json, std::ostream& out, std::ostream& err) {
    if (json) {
        out << "{\"product\":" << jsonString(r.product)
            << ",\"source\":" << (r.live ? "\"live\"" : "\"pin\"")
            << ",\"reason\":" << (r.reason.empty() ? "null" : jsonString(r.reason))
            << ",\"build\":" << r.build << ",\"version\":" << jsonString(r.version)
            << ",\"build_config\":" << jsonString(r.buildConfig)
            << ",\"cdn_config\":" << jsonString(r.cdnConfig)
            << ",\"cdn\":{\"path\":" << jsonString(r.cdn.path)
            << ",\"servers\":" << jsonList(r.cdn.servers) << "},\"archives\":" << r.archives
            << "}\n";
        return;
    }
    if (!r.reason.empty())
        err << "casckit: using a pinned build: " << r.reason << "\n";
    out << "product       " << productText(r.product) << "\n"
        << "build         " << r.version << (r.live ? " (live)" : " (pinned)") << "\n"
        << "build config  " << r.buildConfig << "\n"
        << "CDN config    " << r.cdnConfig << " (" << r.archives << " archives)\n";
    for (const std::string& server : r.cdn.servers)
        out << "server        " << server << "/" << r.cdn.path << "\n";
}

void printReport(const std::string& product, const ListReport& r, bool json, std::ostream& out) {
    if (json) {
        out << "{\"product\":" << jsonString(product) << ",\"builds\":" << r.builds
            << ",\"checked\":" << r.checked << ",\"missing\":" << jsonList(r.missing)
            << ",\"unreachable\":" << jsonList(r.unreachable) << ",\"not_listed\":"
            << (r.notListed ? std::to_string(*r.notListed) : "null") << "}\n";
        return;
    }
    out << product << ": " << r.builds << " builds listed, " << r.checked << " files checked, "
        << r.missing.size() << " missing, " << r.unreachable.size() << " not reachable\n";
    for (const std::string& what : r.missing)
        out << "  missing: " << what << "\n";
    for (const std::string& what : r.unreachable)
        out << "  not reachable: " << what << "\n";
    if (r.notListed)
        out << "  not listed: live build " << *r.notListed << "\n";
}

int runCheckPin(HttpClient& http, const ResolveOptions& options, const PinList* pins,
                std::ostream& out, std::ostream& err) {
    std::vector<const Pin*> wanted;
    if (pins)
        for (const Pin& pin : pins->builds)
            if (!options.build || *options.build == pin.build)
                wanted.push_back(&pin);
    if (wanted.empty()) {
        err << "casckit: no pinned " << options.product << " build"
            << (options.build ? " " + std::to_string(*options.build) : "") << "\n";
        return ExitBuildNotUsable;
    }
    const auto cdn = findCdn(http, options, pins);
    if (!cdn) {
        err << "casckit: " << cdn.error().message << "\n";
        return cdn.error().code;
    }
    ListReport report = checkList(http, *cdn, *pins, wanted);
    if (!options.build)
        if (const auto live = fetchLive(http, options); live && !pins->find(live->build))
            report.notListed = live->build;
    printReport(options.product, report, options.json, out);

    // A file known to be gone outweighs one that could not be asked for.
    if (!report.missing.empty() || report.notListed)
        return ExitBuildNotUsable;
    return report.unreachable.empty() ? ExitOk : ExitNetwork;
}

} // namespace

ResolveError toError(const std::string& what, const FetchError& error) {
    return {exitCode(error.failure), what + ": " + error.detail};
}

std::expected<ResolveOptions, std::string> parseResolveArgs(
    const std::vector<std::string_view>& args) {
    ResolveOptions options;
    std::optional<std::string> versionRegion;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string name(args[i]);
        if (name == "--json") {
            options.json = true;
        } else if (name == "--check-pin") {
            options.checkPin = true;
        } else if (name == "--help" || name == "-h") {
            options.help = true;
        } else if (name == "--build" || name == "--product" || name == "--version-region" ||
                   name == "--cdn-region") {
            if (++i == args.size())
                return std::unexpected(name + " needs a value");
            const std::string value(args[i]);
            if (name == "--build") {
                options.build = parseBuild(value);
                if (!options.build)
                    return std::unexpected("--build needs a build number, not '" + value + "'");
                continue;
            }
            if (name == "--product") {
                if (!findProduct(value)) {
                    std::string known;
                    for (const Product& product : products())
                        known.append(known.empty() ? "" : ", ").append(product.code);
                    return std::unexpected("unknown product '" + value + "'; the products are " +
                                           known);
                }
                setProduct(options, value);
                options.productGiven = true;
                continue;
            }
            if (!isName(value))
                return std::unexpected("unusable value for " + name + ": '" + value + "'");
            if (name == "--version-region")
                versionRegion = value;
            else
                options.cdnRegion = value;
        } else {
            return std::unexpected("unknown argument '" + name + "'");
        }
    }
    if (versionRegion)
        options.versionRegion = *versionRegion;
    return options;
}

void setProduct(ResolveOptions& options, std::string_view code) {
    options.product = code;
    options.versionRegion = findProduct(code)->versionRegion;
}

std::vector<std::string> cdnUrls(const Cdn& cdn, std::string_view kind, std::string_view key,
                                 std::string_view suffix) {
    std::string tail = "/" + cdn.path + "/";
    tail.append(kind).append("/").append(key.substr(0, 2)).append("/").append(key.substr(2, 2));
    tail.append("/").append(key).append(suffix);
    std::vector<std::string> urls;
    for (const std::vector<std::string>* const servers : {&cdn.servers, &cdn.plainServers})
        for (const std::string& server : *servers)
            urls.push_back(server + tail);
    return urls;
}

std::expected<BuildKeys, ResolveError> fetchLive(HttpClient& http, const ResolveOptions& options) {
    const auto table = fetchTable(http, options.product, "versions");
    if (!table)
        return std::unexpected(table.error());
    const auto fail = [](std::string message) {
        return std::unexpected(ResolveError{ExitBuildNotUsable, "version server: " + message});
    };
    const auto row = table->findRow("Region", options.versionRegion);
    if (!row)
        return fail("no " + options.product + " build listed for region " + options.versionRegion);
    const auto cell = [&](std::string_view column) {
        return std::string(table->cell(*row, column).value_or(""));
    };

    BuildKeys keys;
    keys.buildConfig = cell("BuildConfig");
    keys.cdnConfig = cell("CDNConfig");
    keys.version = cell("VersionsName");
    if (!isHexKey(keys.buildConfig))
        return fail("BuildConfig is not a key: '" + keys.buildConfig + "'");
    if (!isHexKey(keys.cdnConfig))
        return fail("CDNConfig is not a key: '" + keys.cdnConfig + "'");
    const auto build = parseBuild(cell("BuildId"));
    if (!build)
        return fail("BuildId is not a number: '" + cell("BuildId") + "'");
    keys.build = *build;
    return keys;
}

std::expected<ResolvedBuild, ResolveError> resolveBuild(HttpClient& http,
                                                        const ResolveOptions& options,
                                                        const std::vector<PinList>& lists) {
    const PinList* const pins = findPins(lists, options.product);
    const auto live = fetchLive(http, options);
    const auto cdn = findCdn(http, options, pins);
    if (!cdn)
        return std::unexpected(cdn.error());

    ResolvedBuild result;
    result.product = options.product;
    result.cdn = *cdn;
    ResolveError why;
    if (!live) {
        why = live.error();
    } else if (options.build && *options.build != live->build) {
        why = {ExitBuildNotUsable, "the live build is " + std::to_string(live->build)};
    } else {
        result.live = true;
        const auto resolved = openBuild(http, result, *live);
        if (resolved)
            return resolved;
        why = resolved.error();
        result.live = false;
    }

    const Pin* pin = nullptr;
    if (pins && options.build)
        pin = pins->find(*options.build);
    else if (pins && !pins->builds.empty())
        pin = &pins->builds.front();
    std::vector<std::string> cdnConfigs;
    if (pins)
        cdnConfigs.push_back(pins->cdnConfig);
    if (pins && live && live->cdnConfig != pins->cdnConfig)
        cdnConfigs.insert(cdnConfigs.begin(), live->cdnConfig);
    if (!pin && pins && options.build)
        if (const KnownBuild* const known = pins->findKnown(*options.build)) {
            result.reason = why.message;
            return openKnown(http, result, *known, cdnConfigs);
        }
    if (!pin) {
        const std::string wanted =
            options.build ? "build " + std::to_string(*options.build) : options.product;
        return std::unexpected(
            ResolveError{why.code, why.message + "; " + wanted + " is not pinned"});
    }

    result.reason = why.message;
    std::expected<ResolvedBuild, ResolveError> resolved;
    for (const std::string& cdnConfig : cdnConfigs) {
        resolved = openBuild(http, result, {pin->build, pin->version, pin->buildConfig, cdnConfig});
        if (resolved || resolved.error().code != ExitBuildNotUsable)
            break;
    }
    if (!resolved)
        return std::unexpected(ResolveError{
            resolved.error().code, why.message + "; pinned build " + std::to_string(pin->build) +
                                       ": " + resolved.error().message});
    return resolved;
}

std::expected<ResolvedBuild, ResolveError> reopenBuild(HttpClient& http,
                                                       const ResolveOptions& options,
                                                       const BuildKeys& keys,
                                                       const std::vector<PinList>& pins) {
    // They become part of a URL, and may come from a file that was changed since it was written.
    for (const std::string& key : {keys.buildConfig, keys.cdnConfig})
        if (!isHexKey(key))
            return std::unexpected(
                ResolveError{ExitBuildNotUsable, "not a config key: '" + key + "'"});
    const auto cdn = findCdn(http, options, findPins(pins, options.product));
    if (!cdn)
        return std::unexpected(cdn.error());

    ResolvedBuild result;
    result.product = options.product;
    result.cdn = *cdn;
    return openBuild(http, std::move(result), keys);
}

int runResolve(const std::vector<std::string_view>& args, HttpClient& http,
               const std::vector<PinList>& pins, std::ostream& out, std::ostream& err) {
    const auto options = parseResolveArgs(args);
    if (!options) {
        err << "casckit: " << options.error() << "\nTry 'casckit resolve --help'.\n";
        return ExitUsage;
    }
    if (options->help) {
        out << kHelp;
        return ExitOk;
    }
    if (options->checkPin)
        return runCheckPin(http, *options, findPins(pins, options->product), out, err);

    const auto resolved = resolveBuild(http, *options, pins);
    if (!resolved) {
        err << "casckit: " << resolved.error().message << "\n";
        return resolved.error().code;
    }
    printBuild(*resolved, options->json, out, err);
    return ExitOk;
}

} // namespace casckit
