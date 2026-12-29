// SPDX-License-Identifier: BSD-3-Clause
#include "http.h"

#include <algorithm>
#include <atomic>
#include <future>
#include <set>
#include <thread>
#include <utility>

#include "mirror.h"

namespace casckit {

using whiteout::interfaces::HttpResponse;

/// Files read from the mirror at the same time, besides the downloads. It may be a network drive.
constexpr std::size_t kMirrorThreads = 8;

std::string urlHost(const std::string& url) {
    const std::size_t scheme = url.find("://");
    const std::size_t start = scheme == std::string::npos ? 0 : scheme + 3;
    return url.substr(start, url.find('/', start) - start);
}

HttpClient::HttpClient(whiteout::interfaces::HttpHandler& handler, HttpOptions options)
    : handler_(handler), options_(std::move(options)) {
    if (!options_.sleep)
        options_.sleep = [](std::chrono::milliseconds time) { std::this_thread::sleep_for(time); };
}

std::expected<Body, FetchError> HttpClient::get(const std::vector<std::string>& urls,
                                                const Check& check) {
    if (!urls.empty())
        if (auto body = fromMirror(urls.front(), {}, check))
            return std::move(*body);
    return fetch(urls, {}, check);
}

std::optional<Body> HttpClient::fromMirror(const std::string& url, std::optional<ByteRange> range,
                                           const Check& check) const {
    if (!mirror_)
        return std::nullopt;
    auto body = mirror_->read(url, range);
    if (body && check && !check(*body))
        body.reset();
    return body;
}

std::expected<Body, FetchError> HttpClient::getRange(const std::vector<std::string>& urls,
                                                     ByteRange range, const Check& check) {
    const std::uint64_t size = range.end - range.start;
    if (!urls.empty())
        if (auto body = fromMirror(urls.front(), range, check))
            return std::move(*body);
    if (size <= options_.pieceSize)
        return fetch(urls, range, [&](const Body& body) {
            return body.size() == size && (!check || check(body));
        });

    std::vector<std::string> order = urls;
    for (int round = 0; round < options_.tries; ++round) {
        Body whole;
        whole.reserve(static_cast<std::size_t>(size));
        while (whole.size() < size) {
            const std::uint64_t start = range.start + whole.size();
            const ByteRange part{start, std::min(range.end, start + options_.pieceSize)};
            const auto piece = fetch(order, part, [&](const Body& body) {
                return body.size() == part.end - part.start;
            });
            if (!piece)
                return std::unexpected(piece.error());
            whole.insert(whole.end(), piece->begin(), piece->end());
        }
        if (!check || check(whole))
            return whole;
        // One of the pieces is wrong, but not which. Prefer another host for all of them.
        std::ranges::rotate(order, order.begin() + 1);
    }
    return std::unexpected(
        FetchError{FetchFailure::Damaged, urls.front() + ": content does not match its key"});
}

std::expected<void, FetchError> HttpClient::probe(const std::vector<std::string>& urls) {
    if (mirror_ && !urls.empty() && mirror_->has(urls.front()))
        return {};
    const auto body = fetch(urls, ByteRange{0, 1}, {});
    if (!body)
        return std::unexpected(body.error());
    return {};
}

std::vector<std::expected<void, FetchError>> HttpClient::probeAll(
    const std::vector<std::vector<std::string>>& files) {
    std::vector<const std::vector<std::string>*> urls;
    for (const auto& file : files)
        urls.push_back(&file);
    std::vector<std::expected<void, FetchError>> results(files.size());
    spread(urls, [&](std::size_t i, const std::vector<std::string>& order) {
        results[i] = probe(order);
        return true;
    });
    return results;
}

std::expected<void, FetchError> HttpClient::getAll(
    const std::vector<Download>& downloads,
    const std::function<bool(std::size_t, const Body&)>& check,
    const std::function<bool(std::size_t, Body)>& use) {
    std::vector<const std::vector<std::string>*> urls;
    for (const Download& download : downloads)
        urls.push_back(&download.urls);

    std::mutex mutex; // Guards the next two and calls of use().
    std::optional<FetchError> failure;
    bool stopped = false;
    spread(urls, [&](std::size_t i, const std::vector<std::string>& order) {
        const auto checkThis = [&](const Body& body) { return check(i, body); };
        const auto& [listed, range, copyName] = downloads[i];
        std::expected<Body, FetchError> body;
        if (auto copy = copyName.empty() ? std::nullopt : fromMirror(copyName, {}, checkThis))
            body = std::move(*copy);
        else
            body = range ? getRange(order, *range, checkThis) : get(order, checkThis);
        const std::scoped_lock lock(mutex);
        if (stopped)
            return false;
        if (!body)
            failure = std::move(body.error());
        stopped = failure || !use(i, std::move(*body));
        return !stopped;
    });
    if (failure)
        return std::unexpected(std::move(*failure));
    return {};
}

void HttpClient::spread(
    const std::vector<const std::vector<std::string>*>& files,
    const std::function<bool(std::size_t, const std::vector<std::string>&)>& work) {
    // Servers without https come last and are only for what the others lack.
    const auto preferred = [](const std::vector<std::string>& urls) {
        const auto count = std::ranges::find_if(urls, [](const std::string& url) {
                               return url.starts_with("http://");
                           }) - urls.begin();
        return count > 0 ? count : std::ssize(urls);
    };
    std::set<std::string> hosts;
    for (const auto* urls : files)
        for (std::ptrdiff_t i = 0; i < preferred(*urls); ++i)
            hosts.insert(urlHost((*urls)[static_cast<std::size_t>(i)]));

    std::atomic<std::size_t> next = 0;
    std::atomic<bool> stop = false;
    const auto run = [&] {
        for (std::size_t i = next++; i < files.size() && !stop; i = next++) {
            // Start each file at another host, so that all of them share the load.
            std::vector<std::string> urls = *files[i];
            if (const std::ptrdiff_t count = preferred(urls); count > 0)
                std::ranges::rotate(urls.begin(),
                                    urls.begin() + static_cast<std::ptrdiff_t>(i) % count,
                                    urls.begin() + count);
            if (!work(i, urls))
                stop = true;
        }
    };
    // At least one, so that files without a URL are reported too.
    const std::size_t count = std::min(
        files.size(),
        std::max<std::size_t>(1, hosts.size() * static_cast<std::size_t>(options_.perHost) +
                                     (mirror_ ? kMirrorThreads : 0)));
    std::vector<std::jthread> threads;
    for (std::size_t i = 0; i < count; ++i)
        threads.emplace_back(run);
    threads.clear(); // Joins.
}

std::expected<Body, FetchError> HttpClient::fetch(std::vector<std::string> urls,
                                                  std::optional<ByteRange> range,
                                                  const Check& check) {
    FetchError missing{FetchFailure::Missing, "no server to ask"};
    FetchError failed;
    bool isMissing = false; // A host has said so.
    for (int round = 0; round < options_.tries && !urls.empty(); ++round) {
        if (round > 0)
            options_.sleep(options_.backoff * (1 << (round - 1)));
        std::vector<std::string> askAgain;
        std::size_t refused = 0;
        for (const std::string& url : urls) {
            HttpResponse response = send(url, range);
            const int status = response.statusCode;
            if (!response.error.empty()) {
                failed = {FetchFailure::Network, url + ": " + response.error};
            } else if (status == 404 || status == 410) {
                missing.detail = url + ": HTTP " + std::to_string(status);
                isMissing = true;
                continue;
            } else if (status != 200 && status != 206) {
                failed = {FetchFailure::Network, url + ": HTTP " + std::to_string(status)};
                refused += status == 403;
            } else if (check && !check(response.body)) {
                // Possibly a transfer that was cut short, so worth another try.
                failed = {FetchFailure::Damaged, url + ": content does not match its key"};
            } else {
                return std::move(response.body);
            }
            askAgain.push_back(url);
        }
        // One of Blizzard's hosts answers 403 for a file that does not exist. On its own that could
        // also be a block, but not if another host does not have the file either.
        if (isMissing && refused == askAgain.size())
            askAgain.clear();
        urls = std::move(askAgain);
    }
    return std::unexpected(urls.empty() ? missing : failed);
}

HttpResponse HttpClient::send(const std::string& url,
                              const std::optional<ByteRange>& range) {
    std::counting_semaphore<>& slot = slots(urlHost(url));
    slot.acquire();
    // The handler calls back exactly once, from any thread (whiteout/interfaces.h, HttpHandler).
    // Shared, because the callback may still be inside set_value() when get() returns.
    const auto promise = std::make_shared<std::promise<HttpResponse>>();
    std::future<HttpResponse> future = promise->get_future();
    const auto done = [promise](HttpResponse response) { promise->set_value(std::move(response)); };
    if (range)
        handler_.getRangeAsync(url, range->start, range->end - 1, done); // Its end is inclusive.
    else
        handler_.getAsync(url, done);
    HttpResponse response = future.get();
    slot.release();
    return response;
}

std::counting_semaphore<>& HttpClient::slots(const std::string& host) {
    const std::scoped_lock lock(mutex_);
    auto& slot = slots_[host];
    if (!slot)
        slot = std::make_unique<std::counting_semaphore<>>(options_.perHost);
    return *slot;
}

} // namespace casckit
