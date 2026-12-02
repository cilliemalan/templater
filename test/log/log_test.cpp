#include "templater/log.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

using namespace std::chrono_literals;
using templater::escape_for_log;
using templater::Logger;

struct Captured {
    std::vector<std::string> lines;
    Logger logger{[this](std::string_view line) { lines.emplace_back(line); },
                  [] { return std::chrono::system_clock::time_point(1'764'670'272'345ms); }};
};

TEST(Log, FormatsTimesInUtc) {
    using std::chrono::system_clock;
    EXPECT_EQ(templater::format_log_time(system_clock::time_point()), "1970-01-01T00:00:00.000Z");
    EXPECT_EQ(templater::format_log_time(system_clock::time_point(1'764'670'272'345ms)), "2025-12-02T10:11:12.345Z");
    EXPECT_EQ(templater::format_log_time(system_clock::time_point(-1ms)), "1969-12-31T23:59:59.999Z");
}

TEST(Log, PrefixesEveryLineWithTimeAndLevel) {
    Captured log;
    log.logger.info("listening");
    log.logger.warn("disk full");
    log.logger.error("failed");
    ASSERT_EQ(log.lines.size(), 3u);
    EXPECT_EQ(log.lines[0], "2025-12-02T10:11:12.345Z INFO listening\n");
    EXPECT_EQ(log.lines[1], "2025-12-02T10:11:12.345Z WARN disk full\n");
    EXPECT_EQ(log.lines[2], "2025-12-02T10:11:12.345Z ERROR failed\n");
}

TEST(Log, EscapesControlCharacters) {
    EXPECT_EQ(escape_for_log("plain text, ünïcödé ✓ 😀"), "plain text, ünïcödé ✓ 😀");
    EXPECT_EQ(escape_for_log("a\nb\rc\td\x1b[31m\x7f"), "a\\x0ab\\x0dc\\x09d\\x1b[31m\\x7f");
    EXPECT_EQ(escape_for_log(std::string("nul\0", 4)), "nul\\x00");
    EXPECT_EQ(escape_for_log("back\\slash \\x0a"), "back\\\\slash \\\\x0a");
    // C1 controls, and the Unicode line and paragraph separators.
    EXPECT_EQ(escape_for_log("\xc2\x85\xc2\x9b\xc2\xa0"), "\\xc2\\x85\\xc2\\x9b\xc2\xa0");
    EXPECT_EQ(escape_for_log("\xe2\x80\xa8\xe2\x80\xa9"), "\\xe2\\x80\\xa8\\xe2\\x80\\xa9");
    // Invalid UTF-8: stray continuations, overlongs, surrogates, truncation.
    EXPECT_EQ(escape_for_log("\x80"), "\\x80");
    EXPECT_EQ(escape_for_log("\xc0\x8a"), "\\xc0\\x8a");
    EXPECT_EQ(escape_for_log("\xed\xa0\x80"), "\\xed\\xa0\\x80");
    EXPECT_EQ(escape_for_log("\xf4\x90\x80\x80"), "\\xf4\\x90\\x80\\x80");
    EXPECT_EQ(escape_for_log("x\xe2\x80"), "x\\xe2\\x80");
    EXPECT_EQ(escape_for_log("\xe2\x80\n"), "\\xe2\\x80\\x0a");
}

TEST(Log, UntrustedTextCannotForgeLines) {
    Captured log;
    log.logger.warn("bad name \"x\n2025-12-02T10:11:12.345Z INFO forged\"");
    ASSERT_EQ(log.lines.size(), 1u);
    EXPECT_EQ(log.lines[0].find('\n'), log.lines[0].size() - 1);
}

TEST(Log, OneLinePerRequest) {
    Captured log;
    const std::string hash(64, 'a');
    log.logger.request({200, "", hash, 1234, 1000, 5000, 1500us});
    log.logger.request({404, "template_not_cached", "", 80, 0, 0, 12us});
    ASSERT_EQ(log.lines.size(), 2u);
    EXPECT_EQ(log.lines[0], "2025-12-02T10:11:12.345Z INFO request status=200 error=- hash=" + hash +
                                " body=1234 template=1000 output=5000 ms=1.500\n");
    EXPECT_EQ(log.lines[1], "2025-12-02T10:11:12.345Z INFO request status=404 error=template_not_cached hash=- "
                            "body=80 template=0 output=0 ms=0.012\n");
}

TEST(Log, LogsOnlyValidHashes) {
    // A client's hash may be anything, even a key sent in the wrong field.
    for (const std::string &hash : {std::string(64, 'A'), std::string(63, 'a'), std::string(65, 'a'),
                                   std::string("secret"), std::string(63, 'a') + "\n"}) {
        Captured log;
        log.logger.request({400, "bad_request", hash, 0, 0, 0, {}});
        ASSERT_EQ(log.lines.size(), 1u);
        EXPECT_NE(log.lines[0].find(" hash=- "), std::string::npos) << log.lines[0];
    }
}

TEST(Log, RequestLinesCanBeTurnedOff) {
    Captured log;
    log.logger.log_requests(false);
    log.logger.request({200, "", "", 0, 0, 0, {}});
    log.logger.warn("still logged");
    ASSERT_EQ(log.lines.size(), 1u);
    EXPECT_NE(log.lines[0].find("WARN still logged"), std::string::npos);
}

} // namespace
