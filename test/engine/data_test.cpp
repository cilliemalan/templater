#include "templater/data.h"

#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <utility>

namespace {

using templater::Data;
using templater::DataError;
using templater::Value;
using namespace std::string_view_literals;

TEST(Data, DefaultsToAnEmptyObject) {
    const Data data;
    EXPECT_EQ(data.root().kind(), Value::Kind::object);
    EXPECT_EQ(data.root().size(), 0u);
    EXPECT_EQ(data.root().find("a").kind(), Value::Kind::missing);
}

TEST(Data, AcceptsAnyJsonType) {
    const struct {
        std::string_view json;
        Value::Kind kind;
    } cases[] = {
        {"{\"a\":1}", Value::Kind::object},
        {"[1]", Value::Kind::array},
        {"\"x\"", Value::Kind::string},
        {"-1.5e3", Value::Kind::number},
        {" true\n", Value::Kind::boolean},
        {"null", Value::Kind::null},
    };
    for (const auto &c : cases) {
        Data data;
        DataError error;
        EXPECT_TRUE(data.parse(c.json, error)) << c.json << ": " << error.message;
        EXPECT_EQ(data.root().kind(), c.kind) << c.json;
    }
}

TEST(Data, AcceptsUnicodeAndEscapes) {
    Data data;
    DataError error;
    ASSERT_TRUE(data.parse("\"\xc3\xa9\\u00e9\\ud83d\\ude00\\u0000\"", error)) << error.message;
    EXPECT_EQ(data.root().as_string(), "\xc3\xa9\xc3\xa9\xf0\x9f\x98\x80\0"sv);
}

TEST(Data, RejectsWhatIsNotStrictJson) {
    for (const std::string_view json : {
             ""sv, " "sv, "{"sv, "[1,]"sv, "{\"a\":1,}"sv, "[1] x"sv, "{} {}"sv, "'a'"sv, "{a:1}"sv,
             "// c\n1"sv, "/* c */1"sv, "NaN"sv, "Infinity"sv, "01"sv, "+1"sv, ".5"sv, "1."sv, "0x1"sv,
             "1e999"sv, "True"sv, "\"\t\""sv, "\"a\0b\""sv, "1\0"sv, "\"\\x41\""sv, "\xef\xbb\xbf{}"sv,
         }) {
        Data data;
        DataError error;
        EXPECT_FALSE(data.parse(json, error)) << json;
        EXPECT_FALSE(error.message.empty()) << json;
    }
}

TEST(Data, RejectsInvalidUnicode) {
    for (const std::string_view json : {
             "\"\xff\""sv,             // never valid
             "\"\x80\""sv,             // lone continuation byte
             "\"\xc3\""sv,             // truncated
             "\"\xc0\xaf\""sv,         // overlong
             "\"\xed\xa0\x80\""sv,     // surrogate
             "\"\xf4\x90\x80\x80\""sv, // beyond U+10FFFF
             "\"\\ud800\""sv,          // lone escaped surrogates
             "\"\\udc00\""sv,
         }) {
        Data data;
        DataError error;
        EXPECT_FALSE(data.parse(json, error));
    }
}

TEST(Data, ReportsWhereAndKeepsTheOldValueOnFailure) {
    Data data;
    DataError error;
    ASSERT_TRUE(data.parse("7", error));
    EXPECT_FALSE(data.parse("[1,x]", error));
    EXPECT_EQ(error.offset, 3u);
    EXPECT_EQ(data.root().as_number(), 7);
}

// An object's keys and printed values, in iteration order.
std::string members(const Value &value) {
    std::string out;
    for (std::size_t i = 0; i < value.size(); ++i) {
        (out += value.members()[i].key) += '=';
        value.members()[i].value.print(out);
        out += ';';
    }
    return out;
}

TEST(Data, ObjectsKeepTheOrderSent) {
    Data data;
    DataError error;
    ASSERT_TRUE(data.parse(R"({"b":1,"10":2,"a":3,"2":4,"":5})", error));
    EXPECT_EQ(members(data.root()), "b=1;10=2;a=3;2=4;=5;");
}

TEST(Data, TheLastDuplicateWins) {
    Data data;
    DataError error;
    ASSERT_TRUE(data.parse(R"({"b":1,"a":2,"b":[3],"c":4,"\u0062":5,"a":{"x":6,"x":7}})", error));
    EXPECT_EQ(members(data.root()), "b=5;a=;c=4;");
    EXPECT_EQ(data.root().find("b").as_number(), 5);
    EXPECT_EQ(members(data.root().find("a")), "x=7;");
}

TEST(Data, FindsEveryKey) {
    std::string json = "{";
    for (int i = 0; i < 2000; ++i) {
        const int key = i * 7919 % 1000; // each key twice
        (((json += i ? ",\"k" : "\"k") += std::to_string(key)) += "\":") += std::to_string(i);
    }
    Data data;
    DataError error;
    ASSERT_TRUE(data.parse(json + "}", error)) << error.message;
    ASSERT_EQ(data.root().size(), 1000u);
    for (int i = 0; i < 1000; ++i) {
        const std::string key = "k" + std::to_string(i * 7919 % 1000);
        EXPECT_EQ(data.root().members()[i].key, key);
        EXPECT_EQ(data.root().find(key).as_number(), i + 1000) << key;
    }
    for (const char *key : {"", "k", "k1000", "k00", "z", "__proto__", "constructor", "length"}) {
        EXPECT_EQ(data.root().find(key).kind(), Value::Kind::missing) << key;
    }
}

TEST(Data, KeysMayContainNul) {
    Data data;
    DataError error;
    ASSERT_TRUE(data.parse(R"({"a\u0000b":1,"a":2})", error));
    EXPECT_EQ(data.root().find("a\0b"sv).as_number(), 1);
    EXPECT_EQ(data.root().find("a").as_number(), 2);
}

TEST(Data, RejectsNumbersTooLargeForADouble) {
    const struct {
        std::string json;
        std::size_t offset;
    } cases[] = {
        {"1e999", 0},
        {"[1, -1e999]", 4},
        {"[" + std::string(400, '9') + "]", 1},
        {R"({"a":1e999,"a":1})", 5}, // even if a duplicate replaces it
        {R"({"a":{"b":[1e999]},"a":1,"a":2})", 11},
    };
    for (const auto &c : cases) {
        Data data;
        DataError error;
        EXPECT_FALSE(data.parse(c.json, error)) << c.json;
        EXPECT_EQ(error.offset, c.offset) << c.json;
    }
}

TEST(Data, SurvivesDeepNesting) {
    constexpr std::size_t depth = 200000;
    Data data;
    DataError error;
    ASSERT_TRUE(data.parse(std::string(depth, '[') + "1" + std::string(depth, ']'), error));
    std::string out;
    data.root().print(out);
    EXPECT_EQ(out, "1");
}

TEST(Data, MovesWithoutInvalidatingValues) {
    Data data;
    DataError error;
    ASSERT_TRUE(data.parse(R"({"a":"x"})", error));
    const Data moved = std::move(data);
    EXPECT_EQ(moved.root().find("a").as_string(), "x");
}

} // namespace
