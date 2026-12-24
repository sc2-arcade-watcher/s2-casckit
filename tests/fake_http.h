// SPDX-License-Identifier: BSD-3-Clause
//
// A scripted HttpHandler. Unknown URLs answer 404.
#pragma once

#include <algorithm>
#include <chrono>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <whiteout/interfaces.h>

#include "http.h"

struct FakeHttp : whiteout::interfaces::HttpHandler {
    using Response = whiteout::interfaces::HttpResponse;

    static Response ok(std::string_view body) {
        Response r;
        r.statusCode = 200;
        r.body.assign(body.begin(), body.end());
        return r;
    }
    static Response status(int code) {
        Response r;
        r.statusCode = code;
        return r;
    }
    static Response down() {
        Response r;
        r.error = "connection refused";
        return r;
    }

    /// Answers for one URL, in order; the last one repeats.
    std::map<std::string, std::deque<Response>> answers;
    /// Hosts that refuse every connection.
    std::vector<std::string> downHosts;
    /// Answer range requests with the whole file.
    bool ignoreRanges = false;
    /// How long a request stays open.
    std::chrono::milliseconds latency{0};

    std::vector<std::string> requests;      ///< Every URL asked for, in order.
    std::vector<std::string> rangeRequests; ///< The ones that asked for the first byte only.
    std::map<std::string, int> maxOpen;     ///< Most requests open at the same time, by host.

    void getAsync(const std::string& url, whiteout::interfaces::HttpCallback callback) override {
        callback(answer(url, false));
    }
    void getRangeAsync(const std::string& url, whiteout::u64 start, whiteout::u64 end,
                       whiteout::interfaces::HttpCallback callback) override {
        Response r = answer(url, start == 0 && end == 0);
        if (r.statusCode == 200 && !ignoreRanges) {
            r.statusCode = 206;
            const std::size_t size = r.body.size();
            r.body.resize(std::min<std::size_t>(size, end + 1));
            r.body.erase(r.body.begin(),
                         r.body.begin() + static_cast<std::ptrdiff_t>(
                                              std::min<std::size_t>(r.body.size(), start)));
        }
        callback(std::move(r));
    }

private:
    Response answer(const std::string& url, bool firstByte) {
        const std::string host = casckit::urlHost(url);
        Response r = status(404);
        {
            const std::scoped_lock lock(mutex_);
            requests.push_back(url);
            if (firstByte)
                rangeRequests.push_back(url);
            maxOpen[host] = std::max(maxOpen[host], ++open_[host]);
            if (std::ranges::find(downHosts, host) != downHosts.end()) {
                r = down();
            } else if (auto it = answers.find(url); it != answers.end()) {
                r = it->second.front();
                if (it->second.size() > 1)
                    it->second.pop_front();
            }
        }
        std::this_thread::sleep_for(latency);
        const std::scoped_lock lock(mutex_);
        --open_[host];
        return r;
    }

    std::mutex mutex_;
    std::map<std::string, int> open_;
};

/// Options that record the waits instead of sleeping.
inline casckit::HttpOptions fastOptions(std::vector<int>* waits = nullptr) {
    casckit::HttpOptions options;
    options.sleep = [waits](std::chrono::milliseconds t) {
        if (waits)
            waits->push_back(static_cast<int>(t.count()));
    };
    return options;
}
