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
#include <semaphore>
#include <string>
#include <vector>

#include <whiteout/interfaces.h>

namespace casckit {

using Body = std::vector<std::uint8_t>;

enum class FetchFailure {
    Missing, ///< Every host answered that the file does not exist.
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
    /// Waits between rounds. Tests replace it.
    std::function<void(std::chrono::milliseconds)> sleep;
};

/// Thread-safe if the handler is.
class HttpClient {
public:
    /// Decides whether a downloaded body is the wanted file.
    using Check = std::function<bool(const Body&)>;

    explicit HttpClient(whiteout::interfaces::HttpHandler& handler, HttpOptions options = {});

    /// Download one file. @p urls name the same file on different hosts, in order of preference.
    /// A host that answers 404 or 410 is not asked again; other failures are retried.
    std::expected<Body, FetchError> get(const std::vector<std::string>& urls,
                                        const Check& check = {});

    /// Ask for the first byte only, to learn whether the file exists.
    std::expected<void, FetchError> probe(const std::vector<std::string>& urls);

    /// probe() for many files at once, spread over the hosts. Results are in input order.
    std::vector<std::expected<void, FetchError>> probeAll(
        const std::vector<std::vector<std::string>>& files);

private:
    enum class Request { Whole, FirstByte };

    std::expected<Body, FetchError> fetch(std::vector<std::string> urls, Request request,
                                          const Check& check);
    whiteout::interfaces::HttpResponse send(const std::string& url, Request request);
    std::counting_semaphore<>& slots(const std::string& host);

    whiteout::interfaces::HttpHandler& handler_;
    HttpOptions options_;
    std::mutex mutex_;
    std::map<std::string, std::unique_ptr<std::counting_semaphore<>>> slots_;
};

/// The host part of a URL.
std::string urlHost(const std::string& url);

} // namespace casckit
