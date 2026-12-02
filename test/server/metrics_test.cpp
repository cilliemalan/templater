#include "templater/metrics.h"

#include <gtest/gtest.h>

#include <sstream>

namespace {

using namespace std::chrono_literals;
using templater::CacheStats;
using templater::Metrics;
using templater::ServerGauges;

bool has_line(const std::string &text, const std::string &line) {
    std::istringstream in(text);
    for (std::string each; std::getline(in, each);) {
        if (each == line) return true;
    }
    return false;
}

TEST(Metrics, StartsAtZero) {
    const std::string text = Metrics().text(CacheStats{}, ServerGauges{});
    for (const std::string line : {
             "# TYPE templater_renders_total counter",
             "templater_renders_total{result=\"ok\"} 0",
             "# TYPE templater_render_duration_seconds histogram",
             "templater_render_duration_seconds_bucket{le=\"+Inf\"} 0",
             "templater_render_duration_seconds_sum 0.000000000",
             "templater_render_duration_seconds_count 0",
             "templater_cache_hits_total 0",
             "templater_cache_misses_total 0",
             "templater_cache_evictions_total 0",
             "templater_cache_bytes 0",
             "templater_cache_entries 0",
             "templater_connections 0",
             "templater_buffered_request_bytes 0",
             "templater_buffered_response_bytes 0",
         }) {
        EXPECT_TRUE(has_line(text, line)) << line << "\n" << text;
    }
    EXPECT_EQ(text.back(), '\n');
}

TEST(Metrics, CountsRendersByResult) {
    Metrics metrics;
    metrics.render("", 1ms);
    metrics.render("", 2ms);
    metrics.render("template_invalid", 1ms);
    metrics.aborted();
    metrics.aborted();
    const std::string text = metrics.text(CacheStats{}, ServerGauges{});
    EXPECT_TRUE(has_line(text, "templater_renders_total{result=\"ok\"} 2")) << text;
    EXPECT_TRUE(has_line(text, "templater_renders_total{result=\"template_invalid\"} 1")) << text;
    EXPECT_TRUE(has_line(text, "templater_renders_total{result=\"aborted\"} 2")) << text;
    // Aborted requests have no latency.
    EXPECT_TRUE(has_line(text, "templater_render_duration_seconds_count 3")) << text;
}

TEST(Metrics, HistogramBucketsAreCumulative) {
    Metrics metrics;
    metrics.render("", 500us);  // on the first bound
    metrics.render("", 3ms);    // in 0.005
    metrics.render("", 100ms);  // on 0.1
    metrics.render("", 20s);    // past every bound
    metrics.render("", -1ms);   // a clock that went backwards counts as 0
    const std::string text = metrics.text(CacheStats{}, ServerGauges{});
    for (const std::string line : {
             "templater_render_duration_seconds_bucket{le=\"0.0005\"} 2",
             "templater_render_duration_seconds_bucket{le=\"0.001\"} 2",
             "templater_render_duration_seconds_bucket{le=\"0.0025\"} 2",
             "templater_render_duration_seconds_bucket{le=\"0.005\"} 3",
             "templater_render_duration_seconds_bucket{le=\"0.05\"} 3",
             "templater_render_duration_seconds_bucket{le=\"0.1\"} 4",
             "templater_render_duration_seconds_bucket{le=\"10\"} 4",
             "templater_render_duration_seconds_bucket{le=\"+Inf\"} 5",
             "templater_render_duration_seconds_sum 20.103500000",
             "templater_render_duration_seconds_count 5",
         }) {
        EXPECT_TRUE(has_line(text, line)) << line << "\n" << text;
    }
}

TEST(Metrics, ReportsTheCacheAndServerFigures) {
    CacheStats cache;
    cache.hits = 7;
    cache.misses = 3;
    cache.evictions = 2;
    cache.bytes = 8192;
    cache.entries = 2;
    const std::string text = Metrics().text(cache, ServerGauges{4, 1000, 2000});
    for (const std::string line : {
             "templater_cache_hits_total 7",
             "templater_cache_misses_total 3",
             "templater_cache_evictions_total 2",
             "templater_cache_bytes 8192",
             "templater_cache_entries 2",
             "templater_connections 4",
             "templater_buffered_request_bytes 1000",
             "templater_buffered_response_bytes 2000",
         }) {
        EXPECT_TRUE(has_line(text, line)) << line << "\n" << text;
    }
}

TEST(Metrics, EscapesLabelValues) {
    Metrics metrics;
    metrics.render("a\"b\\c\nd", 1ms);
    EXPECT_TRUE(has_line(metrics.text(CacheStats{}, ServerGauges{}),
                         "templater_renders_total{result=\"a\\\"b\\\\c\\nd\"} 1"));
}

} // namespace
