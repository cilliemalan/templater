#include "templater/metrics.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>

namespace templater {

namespace {

// The upper bounds of kBucketLabels, in nanoseconds.
constexpr std::array<std::uint64_t, Metrics::kBucketLabels.size()> bucket_bounds_ns = {
    500'000,       1'000'000,     2'500'000,     5'000'000,     10'000'000,     25'000'000,     50'000'000,
    100'000'000,   250'000'000,   500'000'000,   1'000'000'000, 2'500'000'000, 5'000'000'000, 10'000'000'000};

void metric(std::string &out, std::string_view name, std::string_view type, std::string_view help) {
    out.append("# HELP ").append(name).append(" ").append(help).append("\n");
    out.append("# TYPE ").append(name).append(" ").append(type).append("\n");
}

void sample(std::string &out, std::string_view name, std::uint64_t value, std::string_view labels = {}) {
    out.append(name);
    if (!labels.empty()) out.append("{").append(labels).append("}");
    out.append(" ").append(std::to_string(value)).append("\n");
}

// A label value with backslashes, quotes and newlines escaped, as the format requires.
std::string label_value(std::string_view value) {
    std::string out;
    for (const char c : value) {
        if (c == '\\' || c == '"') {
            out += '\\';
            out += c;
        } else if (c == '\n') {
            out += "\\n";
        } else {
            out += c;
        }
    }
    return out;
}

} // namespace

Metrics::Metrics() { results_.emplace("ok", 0); }

void Metrics::render(std::string_view error, Duration duration) {
    const std::string_view result = error.empty() ? std::string_view("ok") : error;
    auto found = results_.find(result);
    if (found == results_.end()) found = results_.emplace(std::string(result), 0).first;
    ++found->second;

    const auto ns = static_cast<std::uint64_t>(
        std::max<std::chrono::nanoseconds::rep>(0, std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count()));
    for (std::size_t i = 0; i < bucket_bounds_ns.size(); ++i) {
        if (ns <= bucket_bounds_ns[i]) {
            ++buckets_[i];
            break;
        }
    }
    ++count_;
    sum_ns_ += ns;
}

void Metrics::aborted() {
    auto found = results_.find(std::string_view("aborted"));
    if (found == results_.end()) found = results_.emplace("aborted", 0).first;
    ++found->second;
}

std::string Metrics::text(const CacheStats &cache, const ServerGauges &server) const {
    std::string out;

    metric(out, "templater_renders_total", "counter", "Requests to /render, by result: ok or the error code.");
    for (const auto &[result, count] : results_) {
        sample(out, "templater_renders_total", count, "result=\"" + label_value(result) + "\"");
    }

    metric(out, "templater_render_duration_seconds", "histogram",
           "Time from a /render request's headers to its reply.");
    std::uint64_t cumulative = 0;
    for (std::size_t i = 0; i < kBucketLabels.size(); ++i) {
        cumulative += buckets_[i];
        sample(out, "templater_render_duration_seconds_bucket", cumulative,
               "le=\"" + std::string(kBucketLabels[i]) + "\"");
    }
    sample(out, "templater_render_duration_seconds_bucket", count_, "le=\"+Inf\"");
    char sum[48];
    std::snprintf(sum, sizeof sum, "%" PRIu64 ".%09" PRIu64, sum_ns_ / 1'000'000'000, sum_ns_ % 1'000'000'000);
    out.append("templater_render_duration_seconds_sum ").append(sum).append("\n");
    sample(out, "templater_render_duration_seconds_count", count_);

    metric(out, "templater_cache_hits_total", "counter", "Template cache lookups that found the template.");
    sample(out, "templater_cache_hits_total", cache.hits);
    metric(out, "templater_cache_misses_total", "counter", "Template cache lookups that did not.");
    sample(out, "templater_cache_misses_total", cache.misses);
    metric(out, "templater_cache_evictions_total", "counter", "Templates evicted from the cache to stay within its limits.");
    sample(out, "templater_cache_evictions_total", cache.evictions);
    metric(out, "templater_cache_bytes", "gauge", "Bytes of memory the cached templates hold, as counted against the cache size limit.");
    sample(out, "templater_cache_bytes", cache.bytes);
    metric(out, "templater_cache_entries", "gauge", "Templates in the cache.");
    sample(out, "templater_cache_entries", cache.entries);

    metric(out, "templater_connections", "gauge", "Open client connections.");
    sample(out, "templater_connections", server.connections);
    metric(out, "templater_buffered_request_bytes", "gauge", "Bytes held for request bodies being received.");
    sample(out, "templater_buffered_request_bytes", server.buffered_bodies);
    metric(out, "templater_buffered_response_bytes", "gauge", "Bytes of replies that clients have not taken yet.");
    sample(out, "templater_buffered_response_bytes", server.buffered_responses);
    return out;
}

} // namespace templater
