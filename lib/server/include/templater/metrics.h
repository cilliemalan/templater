#pragma once

#include "templater/cache.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace templater {

// What the server holds at the moment it is asked for its metrics.
struct ServerGauges {
    std::size_t connections = 0;
    std::uint64_t buffered_bodies = 0;    // bytes of request bodies being received
    std::uint64_t buffered_responses = 0; // bytes of replies clients have not taken yet
};

// Counts renders, and writes them out with the cache's and the server's
// figures in the Prometheus text format. Holds no template content, data or
// hashes: renders are labelled by result alone, `ok` or one of our own error
// codes, so the labels are a small fixed set. Single-threaded.
class Metrics {
public:
    using Duration = std::chrono::steady_clock::duration;

    // Upper bounds of the latency histogram's buckets, in seconds, besides +Inf.
    static constexpr std::array<std::string_view, 14> kBucketLabels = {
        "0.0005", "0.001", "0.0025", "0.005", "0.01", "0.025", "0.05",
        "0.1",    "0.25",  "0.5",    "1",     "2.5",  "5",     "10"};

    Metrics();

    // A request to /render answered: `error` is its error code, or empty on
    // success. `duration` is from its headers to its reply.
    void render(std::string_view error, Duration duration);

    // A request to /render whose connection closed before it was answered.
    // Counted as the result `aborted`, outside the histogram.
    void aborted();

    std::string text(const CacheStats &cache, const ServerGauges &server) const;

    static constexpr std::string_view kContentType = "text/plain; version=0.0.4; charset=utf-8";

private:
    std::map<std::string, std::uint64_t, std::less<>> results_;
    std::array<std::uint64_t, kBucketLabels.size()> buckets_{}; // not cumulative
    std::uint64_t count_ = 0;
    std::uint64_t sum_ns_ = 0;
};

} // namespace templater
