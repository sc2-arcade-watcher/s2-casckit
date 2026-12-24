// SPDX-License-Identifier: BSD-3-Clause
#include "http.h"

#include <algorithm>
#include <atomic>
#include <future>
#include <set>
#include <thread>
#include <utility>

namespace casckit {

using whiteout::interfaces::HttpResponse;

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
    return fetch(urls, Request::Whole, check);
}

std::expected<void, FetchError> HttpClient::probe(const std::vector<std::string>& urls) {
    const auto body = fetch(urls, Request::FirstByte, {});
    if (!body)
        return std::unexpected(body.error());
    return {};
}

std::vector<std::expected<void, FetchError>> HttpClient::probeAll(
    const std::vector<std::vector<std::string>>& files) {
    std::set<std::string> hosts;
    for (const auto& urls : files)
        for (const std::string& url : urls)
            hosts.insert(urlHost(url));

    std::vector<std::expected<void, FetchError>> results(files.size());
    std::atomic<std::size_t> next = 0;
    const auto work = [&] {
        for (std::size_t i = next++; i < files.size(); i = next++) {
            // Start each file at another host, so that all of them share the load.
            std::vector<std::string> urls = files[i];
            if (!urls.empty())
                std::ranges::rotate(urls,
                                    urls.begin() + static_cast<std::ptrdiff_t>(i % urls.size()));
            results[i] = probe(urls);
        }
    };
    const std::size_t count =
        std::min(files.size(), hosts.size() * static_cast<std::size_t>(options_.perHost));
    std::vector<std::jthread> threads;
    for (std::size_t i = 0; i < count; ++i)
        threads.emplace_back(work);
    threads.clear(); // Joins.
    return results;
}

std::expected<Body, FetchError> HttpClient::fetch(std::vector<std::string> urls, Request request,
                                                  const Check& check) {
    FetchError missing{FetchFailure::Missing, "no server to ask"};
    FetchError failed;
    for (int round = 0; round < options_.tries && !urls.empty(); ++round) {
        if (round > 0)
            options_.sleep(options_.backoff * (1 << (round - 1)));
        std::vector<std::string> askAgain;
        for (const std::string& url : urls) {
            HttpResponse response = send(url, request);
            const int status = response.statusCode;
            if (!response.error.empty()) {
                failed = {FetchFailure::Network, url + ": " + response.error};
            } else if (status == 404 || status == 410) {
                missing.detail = url + ": HTTP " + std::to_string(status);
                continue;
            } else if (status != 200 && status != 206) {
                failed = {FetchFailure::Network, url + ": HTTP " + std::to_string(status)};
            } else if (check && !check(response.body)) {
                // Possibly a transfer that was cut short, so worth another try.
                failed = {FetchFailure::Damaged, url + ": content does not match its key"};
            } else {
                return std::move(response.body);
            }
            askAgain.push_back(url);
        }
        urls = std::move(askAgain);
    }
    return std::unexpected(urls.empty() ? missing : failed);
}

HttpResponse HttpClient::send(const std::string& url, Request request) {
    std::counting_semaphore<>& slot = slots(urlHost(url));
    slot.acquire();
    // The handler calls back exactly once, from any thread (whiteout/interfaces.h, HttpHandler).
    // Shared, because the callback may still be inside set_value() when get() returns.
    const auto promise = std::make_shared<std::promise<HttpResponse>>();
    std::future<HttpResponse> future = promise->get_future();
    const auto done = [promise](HttpResponse response) { promise->set_value(std::move(response)); };
    if (request == Request::FirstByte)
        handler_.getRangeAsync(url, 0, 0, done);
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
