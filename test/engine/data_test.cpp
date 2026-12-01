#include "templater/data.h"

#include <gtest/gtest.h>
#include <yyjson.h>

#include <string>
#include <string_view>

namespace {

using templater::Data;
using templater::DataError;
using namespace std::string_view_literals;

TEST(Data, DefaultsToAnEmptyObject) {
    const Data data;
    EXPECT_TRUE(yyjson_is_obj(data.root()));
    EXPECT_EQ(yyjson_obj_size(data.root()), 0u);
}

TEST(Data, AcceptsAnyJsonType) {
    const struct {
        std::string_view json;
        const char *type;
    } cases[] = {
        {"{\"a\":1}", "object"},
        {"[1]", "array"},
        {"\"x\"", "string"},
        {"-1.5e3", "real"},
        {" true\n", "true"},
        {"null", "null"},
    };
    for (const auto &c : cases) {
        Data data;
        DataError error;
        EXPECT_TRUE(data.parse(c.json, error)) << c.json << ": " << error.message;
        EXPECT_STREQ(yyjson_get_type_desc(data.root()), c.type) << c.json;
    }
}

TEST(Data, AcceptsUnicodeAndEscapes) {
    Data data;
    DataError error;
    ASSERT_TRUE(data.parse("\"\xc3\xa9\\u00e9\\ud83d\\ude00\\u0000\"", error)) << error.message;
    EXPECT_EQ(std::string_view(yyjson_get_str(data.root()), yyjson_get_len(data.root())),
              "\xc3\xa9\xc3\xa9\xf0\x9f\x98\x80\0"sv);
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
    EXPECT_EQ(yyjson_get_int(data.root()), 7);
}

} // namespace
