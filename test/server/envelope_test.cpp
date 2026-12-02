#include "templater/envelope.h"

#include <gtest/gtest.h>

#include <string>
#include <string_view>

namespace {

using templater::decode_json_string;
using templater::encode_json_string;
using templater::Envelope;
using templater::EnvelopeError;
using templater::scan_envelope;

bool scan(std::string_view body, Envelope &envelope, EnvelopeError &error, std::size_t max_nesting = 64) {
    return scan_envelope(body, max_nesting, envelope, error);
}

EnvelopeError::Kind failure(const std::string &body, std::size_t max_nesting = 64) {
    Envelope envelope;
    EnvelopeError error;
    EXPECT_FALSE(scan(body, envelope, error, max_nesting)) << body;
    return error.kind;
}

TEST(Envelope, FindsTheKnownMembersAsSent) {
    Envelope envelope;
    EnvelopeError error;
    ASSERT_TRUE(scan(R"( {"template": "a{{b}}", "x": [1, {"hash": 2}], "format":"text", "dialect": "sendgrid",)"
                     R"( "data": {"b" : [1, 2]} } )",
                     envelope, error))
        << error.message;
    EXPECT_FALSE(envelope.hash);
    EXPECT_EQ(envelope.template_, R"("a{{b}}")");
    EXPECT_EQ(envelope.format, R"("text")");
    EXPECT_EQ(envelope.dialect, R"("sendgrid")");
    EXPECT_EQ(envelope.data, R"({"b" : [1, 2]})");
}

TEST(Envelope, AcceptsEveryKindOfValue) {
    Envelope envelope;
    EnvelopeError error;
    ASSERT_TRUE(scan(R"({"data": [0, -1, 1.5e+3, 2E-2, -0.0, true, false, null, "", "\"\\\/\b\f\n\r\té😀", {}, []], "hash": "x"})",
                     envelope, error))
        << error.message;
    EXPECT_EQ(envelope.hash, R"("x")");
    ASSERT_TRUE(envelope.data);
    EXPECT_EQ(envelope.data->front(), '[');
    EXPECT_EQ(envelope.data->back(), ']');
    ASSERT_TRUE(scan("{}", envelope, error));
    EXPECT_FALSE(envelope.data);
}

TEST(Envelope, TheLastOfADuplicateCounts) {
    Envelope envelope;
    EnvelopeError error;
    ASSERT_TRUE(scan(R"({"data": 1, "data": 2})", envelope, error));
    EXPECT_EQ(envelope.data, "2");
}

TEST(Envelope, MatchesEscapedKeys) {
    Envelope envelope;
    EnvelopeError error;
    ASSERT_TRUE(scan(R"({"template": "x", "data": null})", envelope, error));
    EXPECT_EQ(envelope.template_, R"("x")");
    EXPECT_EQ(envelope.data, "null");
}

TEST(Envelope, RefusesWhatIsNotAnObject) {
    EXPECT_EQ(failure(""), EnvelopeError::Kind::not_object);
    EXPECT_EQ(failure("[]"), EnvelopeError::Kind::not_object);
    EXPECT_EQ(failure("\"x\""), EnvelopeError::Kind::not_object);
    EXPECT_EQ(failure("null"), EnvelopeError::Kind::not_object);
}

TEST(Envelope, RefusesMalformedJson) {
    for (const std::string body : {
             "{", "{}x", "{} {}", R"({"a"})", R"({"a":})", R"({"a":1,})", R"({"a":[1,]})", R"({a:1})",
             R"({'a':1})", R"({"a":01})", R"({"a":1.})", R"({"a":.5})", R"({"a":1e})", R"({"a":+1})",
             R"({"a":-})", R"({"a":tru})", R"({"a":nul})", R"({"a":NaN})", R"({"a":"\x"})", R"({"a":"\u12"})",
             R"({"a":"\ud800"})", R"({"a":"\udc00"})", R"({"a":"\ud800A"})", "{\"a\":\"\t\"}",
             "{\"a\":\"\x80\"}", "{\"a\":\"\xC0\xAF\"}", "{\"a\":\"\xED\xA0\x80\"}", "{\"a\":\"\xF4\x90\x80\x80\"}",
             "{\"a\":\"\xE2\x82\"}", R"({"a":[}})", R"({"a":{]})", R"({"a":1 "b":2})", R"({"a" 1})",
             "\xEF\xBB\xBF{}",
         }) {
        EXPECT_EQ(failure(body), body.front() == '{' ? EnvelopeError::Kind::malformed : EnvelopeError::Kind::not_object)
            << body;
    }
}

TEST(Envelope, ReportsWhereItFailed) {
    Envelope envelope;
    EnvelopeError error;
    ASSERT_FALSE(scan(R"({"a": [1, 2,, 3]})", envelope, error));
    EXPECT_EQ(error.offset, 12u);
}

TEST(Envelope, LimitsNestingIncludingTheBody) {
    const auto nested = [](std::size_t depth) {
        std::string body = "{\"data\":";
        for (std::size_t i = 1; i < depth; ++i) body += i % 2 ? "[" : "{\"a\":";
        body += "1";
        for (std::size_t i = depth - 1; i >= 1; --i) body += i % 2 ? "]" : "}";
        return body + "}";
    };
    Envelope envelope;
    EnvelopeError error;
    EXPECT_TRUE(scan(nested(64), envelope, error, 64)) << error.message;
    EXPECT_EQ(failure(nested(65), 64), EnvelopeError::Kind::too_deep);
    EXPECT_EQ(failure(std::string(1000000, '['), 64), EnvelopeError::Kind::not_object);
    EXPECT_EQ(failure("{\"a\":" + std::string(1000000, '['), 64), EnvelopeError::Kind::too_deep);
    EXPECT_TRUE(scan(R"({"a":[[]],"b":[[]]})", envelope, error, 3));
    EXPECT_EQ(failure(R"({"a":[[[]]]})", 3), EnvelopeError::Kind::too_deep);
}

TEST(Envelope, DecodesStrings) {
    EXPECT_EQ(decode_json_string(R"("")"), "");
    EXPECT_EQ(decode_json_string(R"("a\"\\\/\b\f\n\r\tz")"), "a\"\\/\b\f\n\r\tz");
    EXPECT_EQ(decode_json_string(R"("\u0000é€😀")"),
              std::string("\0", 1) + "\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80");
    EXPECT_EQ(decode_json_string("\"\xC3\xA9\""), "\xC3\xA9");
}

TEST(Envelope, EncodesStrings) {
    EXPECT_EQ(encode_json_string(""), R"("")");
    EXPECT_EQ(encode_json_string("a\"\\\n\r\t\x01\x1f\x7f/"), R"("a\"\\\n\r\t\u0001\u001f)" "\x7f" R"(/")");
    EXPECT_EQ(encode_json_string("\xC3\xA9\xF0\x9F\x98\x80"), "\"\xC3\xA9\xF0\x9F\x98\x80\"");
    EXPECT_EQ(encode_json_string("a\xFF" "b\xC3"), "\"a\xEF\xBF\xBD" "b\xEF\xBF\xBD\"");
}

} // namespace
