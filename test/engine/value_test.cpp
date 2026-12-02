#include "templater/data.h"
#include "templater/value.h"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <string>
#include <string_view>

namespace {

using templater::Data;
using templater::DataError;
using templater::Value;

std::string printed(const Value &value) {
    std::string out;
    value.print(out);
    return out;
}

void expect_prints(std::string_view json, std::string_view expected) {
    Data data;
    DataError error;
    ASSERT_TRUE(data.parse(json, error)) << json << ": " << error.message;
    EXPECT_EQ(printed(data.root()), expected) << json;
}

TEST(Value, PrintsNumbersAsJavaScriptDoes) {
    const struct {
        std::string_view json, expected;
    } cases[] = {
        {"0", "0"},
        {"-0", "0"},
        {"-0.0", "0"},
        {"1", "1"},
        {"1.0", "1"},
        {"-1", "-1"},
        {"10", "10"},
        {"0.1", "0.1"},
        {"-0.5", "-0.5"},
        {"1.50", "1.5"},
        {"123.456", "123.456"},
        {"0.30000000000000004", "0.30000000000000004"},
        {"1e2", "100"},
        {"1.25e2", "125"},
        {"1.25e1", "12.5"},
        {"0.000001", "0.000001"},
        {"0.00000123", "0.00000123"},
        {"0.0000001", "1e-7"},
        {"1.5e-7", "1.5e-7"},
        {"-1.5e-10", "-1.5e-10"},
        {"1e20", "100000000000000000000"},
        {"123456789012345680000.0", "123456789012345680000"},
        {"1e21", "1e+21"},
        {"1.5e+21", "1.5e+21"},
        {"1e23", "1e+23"},
        {"-1.5e300", "-1.5e+300"},
        {"5e-324", "5e-324"},
        {"2.2250738585072014e-308", "2.2250738585072014e-308"},
        {"1.7976931348623157e308", "1.7976931348623157e+308"},
        {"1e-999", "0"},
        {"9007199254740993.0", "9007199254740992"},
        {"4.35", "4.35"},
    };
    for (const auto &c : cases) expect_prints(c.json, c.expected);

    EXPECT_EQ(printed(Value::number(std::nan(""))), "NaN");
    EXPECT_EQ(printed(Value::number(-std::numeric_limits<double>::infinity())), "-Infinity");
}

TEST(Value, PrintsIntegersExactly) {
    for (const std::string_view json : {
             "9007199254740991",
             "9007199254740992",
             "9007199254740993",
             "-9007199254740993",
             "9223372036854775807",
             "-9223372036854775808",
             "-9223372036854775809",
             "18446744073709551615",
             "18446744073709551616",
             "123456789012345678901234567890",
             "-123456789012345678901234567890",
         }) {
        expect_prints(json, json);
    }
    expect_prints("[9007199254740993,18446744073709551617]", "9007199254740993,18446744073709551617");

    Data data;
    DataError error;
    ASSERT_TRUE(data.parse("18446744073709551616", error));
    EXPECT_EQ(data.root().as_number(), 18446744073709551616.0);
}

TEST(Value, PrintsOtherValues) {
    expect_prints("true", "true");
    expect_prints("false", "false");
    expect_prints("null", "");
    expect_prints("\"a <b> \\u00e9\"", "a <b> \xc3\xa9");
    expect_prints("\"\"", "");
    expect_prints("{}", "");
    expect_prints(R"({"a":1})", "");
    EXPECT_EQ(printed(Value()), "");
}

TEST(Value, PrintsArraysJoined) {
    expect_prints("[]", "");
    expect_prints("[1]", "1");
    expect_prints(R"([1,"a",true,2.5])", "1,a,true,2.5");
    expect_prints("[null]", "");
    expect_prints("[null,null]", ",");
    expect_prints("[1,null,2]", "1,,2");
    expect_prints("[[1,2],[3,[4]],5]", "1,2,3,4,5");
    expect_prints("[[],[]]", ",");
    expect_prints("[[],1,[]]", ",1,");
    expect_prints(R"([1,{"a":2},3])", "1,,3");
}

TEST(Value, CountsWhatItPrints) {
    const struct {
        std::string_view json;
        std::size_t count;
    } cases[] = {{"1", 1}, {"{\"a\":[1,2]}", 1}, {"[]", 1}, {"[1,2]", 3}, {"[[[]],[1]]", 5}};
    for (const auto &c : cases) {
        Data data;
        DataError error;
        ASSERT_TRUE(data.parse(c.json, error)) << c.json;
        std::string out;
        EXPECT_EQ(data.root().print(out), c.count) << c.json;
    }
}

TEST(Value, Truthiness) {
    const struct {
        std::string_view json;
        bool truthy;
    } cases[] = {
        {"false", false}, {"true", true},   {"0", false},     {"-0", false},  {"0.0", false},
        {"1", true},      {"-1", true},     {"0.1", true},    {"\"\"", false}, {"\"0\"", true},
        {"\" \"", true},  {"null", false},  {"[]", false},    {"[0]", true},  {"[[]]", true},
        {"{}", true},     {"{\"a\":0}", true}, {"\"false\"", true}, {"18446744073709551616", true},
    };
    for (const auto &c : cases) {
        Data data;
        DataError error;
        ASSERT_TRUE(data.parse(c.json, error)) << c.json;
        EXPECT_EQ(data.root().truthy(), c.truthy) << c.json;
    }
    EXPECT_FALSE(Value().truthy());
    EXPECT_FALSE(Value::number(std::nan("")).truthy());
}

TEST(Value, OnlyObjectsHaveMembers) {
    for (const Value &value : {Value(), Value::null(), Value::boolean(true), Value::number(1),
                               Value::string("a"), Value::array(nullptr, 0)}) {
        EXPECT_EQ(value.find("a").kind(), Value::Kind::missing);
    }
}

} // namespace
