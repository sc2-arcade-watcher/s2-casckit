// SPDX-License-Identifier: BSD-3-Clause
//
// Blocking downloads over WhiteoutLib's asynchronous HttpHandler, with failover between hosts.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <string>
#include <utility>
#include <vector>

#include <whiteout/interfaces.h>

namespace casckit {

using Body = std::vector<std::uint8_t>;

enum class FetchFailure {
    Missing, ///< A host answered that the file does not exist, and no other host can have it.
    Network, ///< At least one host could not be asked, so the file may exist.
    Damaged, ///< A host sent the file, but it failed the caller's check.
};

struct FetchError {
    FetchFailure failure = FetchFailure::Network;
    std::string detail; ///< The last answer, with its URL.
};

struct HttpOptions {
    int tries = 3;                          ///< Rounds over all hosts.
    std::chrono::milliseconds backoff{500}; ///< Wait before round 2; doubles for each further one.
    std::ptrdiff_t perHost = 2;             ///< Requests open at one host at the same time.
    /// Most bytes of a range asked for at once. If a request breaks off, this much is lost.
    std::uint64_t pieceSize = 8 << 20;
    /// Waits between rounds. Tests replace it.
    std::function<void(std::chrono::milliseconds)> sleep;
};

/// The bytes [start, end) of a file, at least one.
struct ByteRange {
    std::uint64_t start = 0;
    std::uint64_t end = 0;
};

struct Download {
    std::vector<std::string> urls; ///< As for HttpClient::get().
    std::optional<ByteRange> range;
    /// Another file with the same content that the mirror has, as `data/ab/cd/<key>`. It is tried
    /// first.
    std::string copy = {};
};

class Mirror;

/// Thread-safe if the handler is.
class HttpClient {
public:
    /// Decides whether a downloaded body is the wanted file.
    using Check = std::function<bool(const Body&)>;

    explicit HttpClient(whiteout::interfaces::HttpHandler& handler, HttpOptions options = {});

    /// From now on take what @p mirror has from there, unless it fails the check. Null ends that.
    void useMirror(std::shared_ptr<const Mirror> mirror) {
        mirror_ = std::move(mirror);
    }

    /// May be null.
    const Mirror* mirror() const {
        return mirror_.get();
    }

    /// Download one file. @p urls name the same file on different hosts, in order of preference.
    /// A host that answers 404 or 410 is not asked again; other failures are retried. An answer of
    /// 403 counts like 404 once another host has given that.
    std::expected<Body, FetchError> get(const std::vector<std::string>& urls,
                                        const Check& check = {});

    /// Download part of a file. A host that sends anything but these bytes counts as failing. A
    /// range over HttpOptions::pieceSize takes several requests; @p check sees it as a whole. Give
    /// a large file whose size is known as a range too, see there.
    std::expected<Body, FetchError> getRange(const std::vector<std::string>& urls, ByteRange range,
                                             const Check& check = {});

    /// Download many files or ranges at once, spread over the hosts. A URL with http:// is only used
    /// if those before it fail; give these last. The first file that cannot be
    /// had ends the whole: no further download starts, and its error is returned.
    /// @param check Like Check, with the position in @p downloads. Called on several threads.
    /// @param use   Takes each body, in the order they arrive, one call at a time. It returns
    ///              whether to go on; stopping is not an error. While it is busy, at most one body
    ///              per open request waits in memory.
    /// Neither may throw.
    std::expected<void, FetchError> getAll(
        const std::vector<Download>& downloads,
        const std::function<bool(std::size_t, const Body&)>& check,
        const std::function<bool(std::size_t, Body)>& use);

    /// Ask for the first byte only, to learn whether the file exists.
    std::expected<void, FetchError> probe(const std::vector<std::string>& urls);

    /// probe() for many files at once, spread over the hosts. Results are in input order.
    std::vector<std::expected<void, FetchError>> probeAll(
        const std::vector<std::vector<std::string>>& files);

private:
    /// The file, or the part of it, if the mirror has it and it passes the check.
    std::optional<Body> fromMirror(const std::string& url, std::optional<ByteRange> range,
                                   const Check& check) const;
    std::expected<Body, FetchError> fetch(std::vector<std::string> urls,
                                          std::optional<ByteRange> range, const Check& check);
    whiteout::interfaces::HttpResponse send(const std::string& url,
                                            const std::optional<ByteRange>& range);
    /// Call @p work for each file on as many threads as the hosts allow, until it returns false.
    /// It gets the URLs in an order that shares the load.
    void spread(const std::vector<const std::vector<std::string>*>& files,
                const std::function<bool(std::size_t, const std::vector<std::string>&)>& work);
    std::counting_semaphore<>& slots(const std::string& host);

    whiteout::interfaces::HttpHandler& handler_;
    HttpOptions options_;
    std::shared_ptr<const Mirror> mirror_;
    std::mutex mutex_;
    std::map<std::string, std::unique_ptr<std::counting_semaphore<>>> slots_;
};

/// The host part of a URL.
std::string urlHost(const std::string& url);

} // namespace casckit
