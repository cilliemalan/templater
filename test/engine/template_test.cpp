#include "ast_dump.h"
#include "templater/template.h"

#include <gtest/gtest.h>

#include <chrono>
#include <memory_resource>
#include <string>
#include <string_view>
#include <utility>

namespace {

using templater::Template;
using templater::TemplateError;

// The AST of a template, in the notation of ast_dump, or the error.
std::string parsed(std::string source, std::size_t max_nesting = Template::default_max_nesting) {
    Template result;
    TemplateError error;
    if (result.parse(std::move(source), error, max_nesting)) return ast_dump::statements(result.root());
    return std::to_string(error.position.line) + ":" + std::to_string(error.position.column) + " " + error.message;
}

struct Case {
    std::string source, expected;
};

template <std::size_t size> void expect_parses(const Case (&cases)[size]) {
    for (const Case &c : cases) EXPECT_EQ(parsed(c.source), c.expected) << c.source;
}

// The number of levels, one inside another, then closed again.
std::string nested(std::size_t levels, std::string_view open, std::string_view close) {
    std::string result;
    for (std::size_t i = 0; i < levels; ++i) result += open;
    for (std::size_t i = 0; i < levels; ++i) result += close;
    return result;
}

TEST(Template, RequiresValidUtf8) {
    expect_parses({
        {"\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80", "<\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80>"},
        {"{{\xC3\xA9}}", "{this/\xC3\xA9}"},
        {"a\n\xC3\xA9\x80", "2:2 template is not valid UTF-8"},
    });
    for (const char *bytes : {"\x80", "\xC3", "\xC0\x80", "\xC1\xBF", "\xE0\x80\x80", "\xED\xA0\x80", "\xE2\x82",
                              "\xF0\x80\x80\x80", "\xF4\x90\x80\x80", "\xF5\x80\x80\x80", "\xFF", "\xC3("}) {
        EXPECT_EQ(parsed(bytes), "1:1 template is not valid UTF-8");
        // In a comment or a string too.
        EXPECT_EQ(parsed(std::string("{{!") + bytes + "}}"), "1:4 template is not valid UTF-8");
    }
}

TEST(Template, ReportsLineAndColumn) {
    expect_parses({
        {"ab{{> x}}", "1:3 partials are not supported"},
        {"a\r\n\nb {{> x}}", "3:3 partials are not supported"},
        // Columns count code points.
        {"\xC3\xA9\xF0\x9F\x98\x80{{> x}}", "1:3 partials are not supported"},
        {"{{a\n  b}}", "1:3 unknown helper \"a\""},
        {"{{a", "1:1 tag is never closed"},
        {"x{{a ", "1:2 tag is never closed"},
        {"{{a\n 'b}}", "2:2 string is never closed"},
        {"{{[a}}", "1:3 [ is never closed"},
        {"{{! a}", "1:1 comment is never closed"},
        {"{{!-- a }}", "1:1 comment is never closed"},
    });
}

TEST(Template, RefersIntoItsOwnBuffer) {
    Template first;
    TemplateError error;
    ASSERT_TRUE(first.parse("short {{a}}", error));
    const Template moved = std::move(first);
    EXPECT_EQ(ast_dump::statements(moved.root()), "<short >{this/a}");
    EXPECT_EQ(first.root(), nullptr);
}

TEST(Template, KeepsItsContentsWhenParsingFails) {
    Template result;
    TemplateError error;
    ASSERT_TRUE(result.parse("{{a}}", error));
    ASSERT_FALSE(result.parse("{{", error));
    EXPECT_EQ(ast_dump::statements(result.root()), "{this/a}");
}

TEST(Template, FindsPositions) {
    Template result;
    TemplateError error;
    EXPECT_EQ(result.root(), nullptr);
    ASSERT_TRUE(result.parse("a\n {{bc}}", error));
    const auto *output = static_cast<const templater::Output *>(result.root()->next);
    const templater::Position position = result.position(output->expression->offset);
    EXPECT_EQ(position.line, 2u);
    EXPECT_EQ(position.column, 4u);
}

TEST(Template, ParsesTextAndOutput) {
    expect_parses({
        {"", ""},
        {"a } }} { \\ b", "<a } }} { \\ b>"},
        {"{{x}}", "{this/x}"},
        {"{{ x }}{{\nx\n}}", "{this/x}{this/x}"},
        {"{{{x}}}{{&x}}{{& x }}{{{ x }}}", "{{this/x}}{{this/x}}{{this/x}}{{this/x}}"},
        {"{{{x}}}}", "{{this/x}}<}>"},
        {"{{x}}}", "1:4 expected }} to end the tag, not \"}}}\""},
        {"{{{x}}", "1:5 expected }}} to end the tag, not \"}}\""},
        {"{{}}", "1:3 expected a name or a value, not \"}}\""},
        {"{{x\xC2\xA0}}", "{this/x}"},
        {"{{\xE2\x80\xA8x}}", "{this/x}"},
        {"{{#}}", "1:4 expected a name or a value, not \"}}\""},
        {"{{a!}}", "1:4 unexpected \"!\""},
    });
}

TEST(Template, SkipsComments) {
    expect_parses({
        {"a{{! b }}c", "<a><c>"},
        {"a{{!}}c", "<a><c>"},
        {"a{{! {{ }}c", "<a><c>"},
        {"a{{!-- b }} {{x}} -- --}}c", "<a><c>"},
        {"a{{!--}}c", "<a><c>"},
        {"a{{!----}}c", "<a><c>"},
        {"a {{~!-- b --~}} c", "<a><c>"},
        {"a {{~! b ~}} c", "<a><c>"},
    });
}

TEST(Template, EscapesTags) {
    expect_parses({
        {"\\{{x}}", "<{{x}}>"},
        {"a \\{{x}} {{y}}", "<a ><{{x}} >{this/y}"},
        {"\\{{x}}\\{{y}}", "<{{x}}><{{y}}>"},
        {"\\\\{{x}}", "<\\>{this/x}"},
        {"\\\\\\{{x}}", "<\\\\>{this/x}"},
        {"\\{{x}} \\\\{{y}}", "<{{x}} ><\\>{this/y}"},
        {"\\{{{x}}}", "<{{{x}}}>"},
        {"\\{{", "<{{>"},
        {"\\x {{y}}", "<\\x >{this/y}"},
    });
}

TEST(Template, ParsesPaths) {
    expect_parses({
        {"{{a.b.c}}{{a/b}}", "{this/a/b/c}{this/a/b}"},
        {"{{a.[b c].d}}{{[a.b]}}{{a.[0]}}{{a.0.b}}", "{this/a/b c/d}{this/a.b}{this/a/0}{this/a/0/b}"},
        {"{{[a\\]b\\\\c]}}", "{this/a]b\\c}"},
        {"{{[]}}", "{this/}"},
        {"{{this}}{{.}}{{this.a}}{{./a}}{{this/a}}", "{this}{this}{this/a}{this/a}{this/a}"},
        {"{{..}}{{../a}}{{../../a.b}}{{../this}}{{../.}}", "{this^1}{this^1/a}{this^2/a/b}{this^1}{this^1}"},
        {"{{[this]}}{{[..]}}", "{this/this}{this/..}"},
        {"{{@root}}{{@root.a}}{{@index}}{{@key}}{{@first}}{{@last}}",
         "{@root}{@root/a}{@index}{@key}{@first}{@last}"},
        {"{{@../index}}{{@../../key}}", "{@index^1}{@key^2}"},
        {"{{a-b}}{{a:b}}{{$a}}{{_a}}", "{this/a-b}{this/a:b}{this/$a}{this/_a}"},
        // Nothing is special about these names.
        {"{{__proto__.constructor}}", "{this/__proto__/constructor}"},
        {"{{'a b'}}{{12}}{{true}}", "{this/a b}{this/12}{this/true}"},
        {"{{elsewhere}}{{else.a}}{{asset}}", "{this/elsewhere}{this/else/a}{this/asset}"},
        {"{{a/../b}}", "1:5 \"..\" can only be at the start of a path"},
        {"{{a.this}}", "1:5 \"this\" can only be at the start of a path"},
        {"{{@a}}", "1:3 unknown variable \"@a\""},
        {"{{@}}", "1:4 expected a name, not \"}}\""},
        {"{{@..}}", "1:3 expected a name after @"},
        // As in Handlebars: a literal cannot end a path, and these dots are arguments.
        {"{{a.0}}", "1:5 expected a name, not \"0\""},
        {"{{a.true}}", "1:5 expected a name, not \"true\""},
        {"{{a.}}", "1:3 unknown helper \"a\""},
        {"{{a..b}}", "1:3 unknown helper \"a\""},
        {"{{/a}}", "1:1 there is no block to close"},
    });
}

TEST(Template, ParsesLiterals) {
    expect_parses({
        {"{{or 'a' \"b\"}}", "{(or \"a\" \"b\")}"},
        {"{{or 'a\\'b' \"a\\\"b\"}}", "{(or \"a'b\" \"a\"b\")}"},
        {"{{or 'a\\b' '}}'}}", "{(or \"a\\b\" \"}}\")}"},
        {"{{or '' true false null undefined}}", "{(or \"\" true false null undefined)}"},
        {"{{or 0 1 -2 1.50 -0.5 007}}", "{(or 0 1 -2 1.5 -0.5 7)}"},
        // Exact beyond 2^53, as in data, as far as 64 bits reach.
        {"{{or 9007199254740993 -9223372036854775808}}", "{(or 9007199254740993 -9223372036854775808)}"},
        {"{{or 18446744073709551615 18446744073709551616}}",
         "{(or 18446744073709551615 18446744073709552000)}"},
        {"{{or 1 0." + std::string(400, '0') + "1}}", "{(or 1 0)}"},
        {"{{or 1 1" + std::string(400, '0') + "}}", "1:8 number is too large"},
        {"{{or trueish nullable}}", "{(or this/trueish this/nullable)}"},
        {"{{or 1a 1-2}}", "{(or this/1a this/1-2)}"},
    });
}

TEST(Template, ParsesCalls) {
    expect_parses({
        {"{{lookup a 'b'}}{{{lookup a 'b'}}}", "{(lookup this/a \"b\")}{{(lookup this/a \"b\")}}"},
        {"{{lookup\n../a\n@key}}", "{(lookup this^1/a @key)}"},
        {"{{[lookup] a b}}", "{(lookup this/a this/b)}"},
        {"{{and a (or b (equals c 1)) d}}", "{(and this/a (or this/b (equals this/c 1)) this/d)}"},
        {"{{#if (and a b) includeZero=true}}{{/if}}", "[(if (and this/a this/b) includeZero=true):]"},
        {"{{#if a includeZero = (equals b 1)}}{{/if}}", "[(if this/a includeZero=(equals this/b 1)):]"},
        {"{{formatDate a 'YYYY'}}{{formatDate a 'YYYY' 'Z'}}",
         "{(formatDate this/a \"YYYY\")}{(formatDate this/a \"YYYY\" \"Z\")}"},
        {"{{insert a 'default=b'}}{{length a}}", "{(insert this/a \"default=b\")}{(length this/a)}"},
        {"{{greaterThan a 1}}{{lessThan a 1}}{{notEquals a 1}}",
         "{(greaterThan this/a 1)}{(lessThan this/a 1)}{(notEquals this/a 1)}"},
        // A bare name is data, and so is any path that is an argument.
        {"{{length}}{{if}}{{log}}{{or if each}}", "{this/length}{this/if}{this/log}{(or this/if this/each)}"},
        {"{{#length}}{{/length}}", "[this/length:]"},
        {"{{#if each}}{{/if}}", "[(if this/each):]"},
    });
}

TEST(Template, RejectsBadCalls) {
    expect_parses({
        {"{{nope a}}", "1:3 unknown helper \"nope\""},
        {"{{nope a=1}}", "1:3 unknown helper \"nope\""},
        {"{{or a (nope b)}}", "1:9 unknown helper \"nope\""},
        {"{{or a (nope)}}", "1:9 unknown helper \"nope\""},
        {"{{#nope a}}{{/nope}}", "1:4 unknown helper \"nope\""},
        {"{{LENGTH a}}", "1:3 unknown helper \"LENGTH\""},
        // Long names are shortened, between characters.
        {"{{" + std::string(70, 'a') + " b}}", "1:3 unknown helper \"" + std::string(60, 'a') + "...\""},
        {"{{" + std::string(59, 'a') + "\xC3\xA9" + "b c}}", "1:3 unknown helper \"" + std::string(59, 'a') + "...\""},
        {"{{blockHelperMissing a}}", "1:3 unknown helper \"blockHelperMissing\""},
        {"{{log a}}", "1:3 the helper \"log\" is not supported"},
        {"{{#log a}}{{/log}}", "1:4 the helper \"log\" is not supported"},
        {"{{a.b c}}", "1:3 only a helper can have arguments"},
        {"{{this c}}", "1:3 only a helper can have arguments"},
        {"{{./length c}}", "1:3 only a helper can have arguments"},
        {"{{@root c}}", "1:3 only a helper can have arguments"},
        {"{{if a}}", "1:3 \"if\" can only be used as a block"},
        {"{{or a (each b)}}", "1:9 \"each\" cannot be used as a subexpression"},
        {"{{#lookup a b}}{{/lookup}}", "1:4 \"lookup\" cannot be used as a block"},
        {"{{#length a}}{{/length}}", "1:4 \"length\" cannot be used as a block"},
        {"{{#if}}{{/if}}", "1:4 \"if\" takes 1 argument, not 0"},
        {"{{#if a b}}{{/if}}", "1:4 \"if\" takes 1 argument, not 2"},
        {"{{#each a b}}{{/each}}", "1:4 \"each\" takes 1 argument, not 2"},
        {"{{#with}}{{/with}}", "1:4 \"with\" takes 1 argument, not 0"},
        {"{{lookup a}}", "1:3 \"lookup\" takes 2 arguments, not 1"},
        {"{{or a (length)}}", "1:9 \"length\" takes 1 argument, not 0"},
        {"{{equals a b c}}", "1:3 \"equals\" takes 2 arguments, not 3"},
        {"{{and a}}", "1:3 \"and\" takes 2 or more arguments, not 1"},
        {"{{formatDate a}}", "1:3 \"formatDate\" takes 2 to 3 arguments, not 1"},
        {"{{#if a nope=1}}{{/if}}", "1:9 \"if\" has no argument named \"nope\""},
        {"{{length a includeZero=1}}", "1:12 \"length\" has no argument named \"includeZero\""},
        {"{{#if a includeZero=1 includeZero=2}}{{/if}}", "1:23 argument \"includeZero\" is given twice"},
        {"{{#if includeZero=1 a}}{{/if}}", "1:21 positional arguments must come before named ones"},
        {"{{or a (or b c}}", "1:15 expected ) to end the subexpression, not \"}}\""},
        {"{{or a b)}}", "1:9 expected }} to end the tag, not \")\""},
        {"{{(or a b)}}", "1:3 expected a name or a value, not \"(\""},
    });
}

TEST(Template, ParsesBlocks) {
    expect_parses({
        {"{{#if a}}b{{/if}}", "[(if this/a):<b>]"},
        {"{{#if a}}b{{else}}c{{/if}}", "[(if this/a):<b>|:<c>]"},
        {"{{#if a}}b{{^}}c{{/if}}", "[(if this/a):<b>|:<c>]"},
        {"{{#if a}}b{{ else }}}{{/if}}{{#if a}}{{^}}}{{/if}}", "[(if this/a):<b>|:<}>][(if this/a):|:<}>]"},
        {"{{#unless a}}b{{/unless}}", "[(unless this/a):<b>]"},
        {"{{#each a}}{{#with b}}c{{/with}}{{/each}}", "[(each this/a):[(with this/b):<c>]]"},
        {"{{#equals a 1}}b{{else}}c{{/equals}}", "[(equals this/a 1):<b>|:<c>]"},
        {"{{#a.b}}c{{/a.b}}{{# a }}b{{/ a }}", "[this/a/b:<c>][this/a:<b>]"},
        {"{{#this}}a{{/this}}{{#@first}}a{{/@first}}", "[this:<a>][@first:<a>]"},
        {"{{^a}}b{{/a}}", "[this/a:|:<b>]"},
        {"{{^a}}b{{else}}c{{/a}}", "[this/a:<c>|:<b>]"},
        {"{{^if a}}b{{^}}c{{/if}}", "[(if this/a):<c>|:<b>]"},
        {"{{#if a}}1{{else if b}}2{{else with c}}3{{else}}4{{/if}}",
         "[(if this/a):<1>|(if this/b):<2>|(with this/c):<3>|:<4>]"},
        {"{{#a}}1{{else b}}2{{/a}}", "[this/a:<1>|this/b:<2>]"},
        {"{{#if a}}1{{else}}{{#if b}}2{{/if}}{{/if}}", "[(if this/a):<1>|:[(if this/b):<2>]]"},
    });
}

TEST(Template, RejectsBadBlocks) {
    expect_parses({
        {"a{{#if b}}c", "1:2 block \"if\" is never closed"},
        {"{{#if a}}{{#each b}}{{/if}}", "1:21 \"if\" cannot close the block \"each\""},
        {"{{#a.b}}{{/a}}", "1:9 \"a\" cannot close the block \"a.b\""},
        {"{{#a}}{{/a b}}", "1:12 expected }} to end the tag, not \"b\""},
        {"{{else}}", "1:1 else outside of a block"},
        {"{{^}}", "1:1 else outside of a block"},
        {"{{else if a}}", "1:1 else outside of a block"},
        {"{{#if a}}{{else}}{{else}}{{/if}}", "1:18 nothing but the end of the block can follow its final else"},
        {"{{#if a}}{{else}}{{else if b}}{{/if}}",
         "1:18 nothing but the end of the block can follow its final else"},
        {"{{#if a}}{{else nope b}}{{/if}}", "1:17 unknown helper \"nope\""},
        {"{{#if a}}{{else if}}{{/if}}", "1:17 \"if\" takes 1 argument, not 0"},
        {"{{^a}}{{else if b}}{{/a}}", "1:7 an inverted block can only have a plain else"},
    });
}

TEST(Template, ResolvesBlockParameters) {
    expect_parses({
        {"{{#each a as |x i|}}{{x.b}}{{i}}{{y}}{{/each}}", "[(each this/a) $0+2:{$0/b}{$1}{this/y}]"},
        {"{{#with a as |x|}}{{x}}{{/with}}{{x}}", "[(with this/a) $0+1:{$0}]{this/x}"},
        {"{{#a as | x |}}{{x}}{{/a}}", "[this/a $0+1:{$0}]"},
        {"{{#each a as |x|}}{{#each x as |y|}}{{x}}{{y}}{{/each}}{{/each}}",
         "[(each this/a) $0+1:[(each $0) $1+1:{$0}{$1}]]"},
        // The innermost wins, but not for the tag that declares it.
        {"{{#with a as |x|}}{{#with x as |x|}}{{x}}{{/with}}{{x}}{{/with}}",
         "[(with this/a) $0+1:[(with $0) $1+1:{$1}]{$0}]"},
        {"{{#with x as |x|}}{{/with}}", "[(with this/x) $0+1:]"},
        // Only plain names can be one.
        {"{{#with a as |x|}}{{this.x}}{{./x}}{{../x}}{{@root.x}}{{[x]}}{{/with}}",
         "[(with this/a) $0+1:{this/x}{this/x}{this^1/x}{@root/x}{$0}]"},
        {"{{#with a as |x|}}{{or x 'x'}}{{lookup b x}}{{/with}}",
         "[(with this/a) $0+1:{(or $0 \"x\")}{(lookup this/b $0)}]"},
        {"{{#with a as |length|}}{{length}}{{length b}}{{/with}}", "[(with this/a) $0+1:{$0}{(length this/b)}]"},
        // Not in scope after an else, which can have its own.
        {"{{#with a as |x|}}{{else}}{{x}}{{/with}}", "[(with this/a) $0+1:|:{this/x}]"},
        {"{{#with a as |x|}}{{else with x as |y|}}{{x}}{{y}}{{/with}}",
         "[(with this/a) $0+1:|(with this/x) $0+1:{this/x}{$0}]"},
        {"{{or a as}}", "{(or this/a this/as)}"},
        {"{{#if a as |x|}}{{/if}}", "1:13 this block has only 0 block parameters"},
        {"{{#with a as |x y|}}{{/with}}", "1:17 this block has only 1 block parameters"},
        {"{{#each a as |x y z|}}{{/each}}", "1:19 this block has only 2 block parameters"},
        {"{{#each a as |x x|}}{{/each}}", "1:17 block parameter is named twice"},
        {"{{#each a as ||}}{{/each}}", "1:11 expected the name of a block parameter"},
        {"{{#each a as |x.y|}}{{/each}}", "1:16 expected the name of a block parameter"},
        {"{{#each a as |'x'|}}{{/each}}", "1:15 expected the name of a block parameter"},
        {"{{^a as |x|}}{{/a}}", "1:6 an inverted block cannot have block parameters"},
        {"{{a as |x|}}", "1:5 expected }} to end the tag, not \"as |\""},
    });

    Template result;
    TemplateError error;
    ASSERT_TRUE(result.parse("{{#each a as |x i|}}{{#with b as |y|}}{{/with}}{{/each}}{{#a as |z|}}{{/a}}", error));
    EXPECT_EQ(result.slot_count(), 3u);
}

TEST(Template, StripsWhitespaceAtTildes) {
    expect_parses({
        {"a \n {{~x}} \n b", "<a>{this/x}< \n b>"},
        {"a \n {{x~}} \n b", "<a \n >{this/x}<b>"},
        {"a {{~{x}~}} b {{~&x~}} c", "<a>{{this/x}}<b>{{this/x}}<c>"},
        {"a {{~x ~}} b", "<a>{this/x}<b>"},
        {" {{~#if a~}} b {{~else~}} c {{~/if~}} d", "[(if this/a):<b>|:<c>]<d>"},
        {" {{~^a~}} b {{~^~}} c {{~/a~}} d", "[this/a:<c>|:<b>]<d>"},
        {"{{#if a}} b {{~else if c~}} d {{/if}}", "[(if this/a):< b>|(if this/c):<d >]"},
        {"a\xC2\xA0\xE3\x80\x80{{~x~}}\xE2\x80\x83\xEF\xBB\xBF" "b", "<a>{this/x}<b>"},
        {"{{~x~}}", "{this/x}"},
    });
}

TEST(Template, StripsStandaloneLines) {
    expect_parses({
        {"a\n{{#if b}}\nc\n{{/if}}\nd", "<a\n>[(if this/b):<c\n>]<d>"},
        {"a\r\n  {{#if b}} \t\r\nc\r\n\t{{/if}}\r\nd", "<a\r\n>[(if this/b):<c\r\n>]<d>"},
        {"{{#if a}}\nb\n{{else}}\nc\n{{/if}}", "[(if this/a):<b\n>|:<c\n>]"},
        {"{{#if a}}\nb\n{{else if c}}\nd\n{{else}}\ne\n{{/if}}\n", "[(if this/a):<b\n>|(if this/c):<d\n>|:<e\n>]"},
        {"{{^a}}\nb\n{{/a}}\nc", "[this/a:|:<b\n>]<c>"},
        {"a\n  {{! b }}  \nc", "<a\n><c>"},
        {"  {{! a }}", ""},
        {"a\n  {{#b}}\n  c\n  {{/b}}  ", "<a\n>[this/b:<  c\n>]"},
        // Only one line end goes.
        {"{{! a }}\n\nb", "<\nb>"},
        // Not alone on the line.
        {"a {{#if b}}\nc\n{{/if}} d", "<a >[(if this/b):<\nc\n>]< d>"},
        {"{{! a }} {{! b }}\nc", "< ><\nc>"},
        {"{{#a}}{{#b}}\nc{{/b}}{{/a}}", "[this/a:[this/b:<\nc>]]"},
        // Output never stands alone.
        {"a\n  {{x}}\nb", "<a\n  >{this/x}<\nb>"},
    });
}

TEST(Template, RejectsWhatIsNotSupported) {
    const std::string partials = "1:1 partials are not supported";
    const std::string decorators = "1:1 decorators are not supported";
    expect_parses({
        {"{{> a}}", partials},
        {"{{~> a}}", partials},
        {"{{> (lookup . 'a')}}", partials},
        {"{{#> a}}{{/a}}", partials},
        {"{{~#> a}}{{/a}}", partials},
        {"{{#*inline 'a'}}{{/inline}}", "1:1 decorators and inline partials are not supported"},
        {"{{* a}}", decorators},
        {"{{~*a}}", decorators},
        {"{{{{a}}}}{{{{/a}}}}", "1:1 raw blocks are not supported"},
        {"{{{> a}}}", "1:4 unexpected \">\""},
        {"{{=<% %>=}}", "1:3 expected a name or a value, not \"=\""},
    });
}

// Why a template is invalid, by name.
std::string reason_of(std::string source, std::size_t max_nesting = Template::default_max_nesting) {
    Template result;
    TemplateError error;
    if (result.parse(std::move(source), error, max_nesting)) return "valid";
    switch (error.reason) {
    case TemplateError::Reason::syntax: return "syntax";
    case TemplateError::Reason::unknown_helper: return "unknown_helper";
    case TemplateError::Reason::unknown_variable: return "unknown_variable";
    case TemplateError::Reason::unsupported: return "unsupported";
    case TemplateError::Reason::too_deep: return "too_deep";
    }
    return "?";
}

TEST(Template, GivesTheReasonATemplateIsInvalid) {
    for (const std::string source : {"{{#if a}}", "{{/if}}", "{{a.b c}}", "{{#if}}{{/if}}", "{{or (if a) b}}",
                                     "{{@}}", "{{else}}", "{{!-- x", "{{a", "a\xFF"}) {
        EXPECT_EQ(reason_of(source), "syntax") << source;
    }
    for (const std::string source : {"{{nope a}}", "{{#nope a}}{{/nope}}", "{{or a (nope b)}}", "{{nope a=1}}"}) {
        EXPECT_EQ(reason_of(source), "unknown_helper") << source;
    }
    for (const std::string source : {"{{@nope}}", "{{@nope.a}}", "{{#each @foo}}{{/each}}", "{{or @x a}}"}) {
        EXPECT_EQ(reason_of(source), "unknown_variable") << source;
    }
    for (const std::string source : {"{{> a}}", "{{#> a}}{{/a}}", "{{#*inline 'a'}}{{/inline}}", "{{* a}}",
                                     "{{{{a}}}}{{{{/a}}}}", "{{log a}}"}) {
        EXPECT_EQ(reason_of(source), "unsupported") << source;
    }
    EXPECT_EQ(reason_of("{{#a}}{{#a}}{{/a}}{{/a}}", 1), "too_deep");
    EXPECT_EQ(reason_of("{{or a (or b (or c d))}}", 1), "too_deep");
}

TEST(Template, LimitsNesting) {
    const std::string deep = " blocks and subexpressions are nested more than ";
    EXPECT_EQ(parsed("{{#a}}{{#a}}{{/a}}{{/a}}", 2), "[this/a:[this/a:]]");
    EXPECT_EQ(parsed("{{#a}}{{#a}}{{/a}}{{/a}}", 1), "1:7" + deep + "1 deep");
    EXPECT_EQ(parsed("{{^a}}{{^a}}{{/a}}{{/a}}", 1), "1:7" + deep + "1 deep");
    EXPECT_EQ(parsed("{{or a (or b c)}}", 1), "{(or this/a (or this/b this/c))}");
    EXPECT_EQ(parsed("{{or a (or b (or c d))}}", 1), "1:14" + deep + "1 deep");
    // Counted together, but not what comes one after another.
    EXPECT_EQ(parsed("{{#a}}{{or a (or b c)}}{{/a}}", 1), "1:14" + deep + "1 deep");
    EXPECT_EQ(parsed("{{#a}}{{/a}}{{#if (or a b)}}{{else if (or c d)}}{{/if}}", 1),
              "[this/a:][(if (or this/a this/b)):|(if (or this/c this/d)):]");
    EXPECT_EQ(parsed("{{#if a}}{{else if b}}{{else if c}}{{/if}}", 1),
              "[(if this/a):|(if this/b):|(if this/c):]");

    EXPECT_NE(parsed(nested(64, "{{#a}}", "{{/a}}")).front(), '1');
    EXPECT_EQ(parsed(nested(65, "{{#a}}", "{{/a}}")), "1:385" + deep + "64 deep");
    // Never overflows the stack.
    const std::string nest_calls = "{{or a " + nested(100000, "(or a ", ")") + "}}";
    EXPECT_EQ(parsed(nest_calls), "1:392" + deep + "64 deep");
    EXPECT_EQ(parsed(nested(100000, "{{#a}}", "{{/a}}")), "1:385" + deep + "64 deep");
}

TEST(Template, StopsAtItsDeadline) {
    std::string source;
    for (int i = 0; i < 1000; ++i) source += "a{{b}}";
    Template result;
    TemplateError error;
    // A deadline already past is noticed within a few hundred tags.
    ASSERT_FALSE(result.parse(source, error, Template::default_max_nesting, std::chrono::steady_clock::now()));
    EXPECT_EQ(error.kind, TemplateError::Kind::deadline);
    EXPECT_EQ(error.message, "parsing took longer than the time allowed");
    EXPECT_EQ(error.position.line, 1u);
    EXPECT_GT(error.position.column, 1u);
    EXPECT_EQ(result.root(), nullptr);
    // A short template is never checked, and an invalid one is invalid.
    EXPECT_TRUE(result.parse("a{{b}}", error, Template::default_max_nesting, std::chrono::steady_clock::now()));
    ASSERT_FALSE(result.parse("{{", error, Template::default_max_nesting, std::chrono::steady_clock::now()));
    EXPECT_EQ(error.kind, TemplateError::Kind::invalid);
    // Time enough.
    EXPECT_TRUE(result.parse(source, error, Template::default_max_nesting,
                             std::chrono::steady_clock::now() + std::chrono::seconds(60)));
}

// Counts the bytes it has handed out and not had back.
class Recording final : public std::pmr::memory_resource {
public:
    std::size_t bytes = 0;

private:
    void *do_allocate(std::size_t size, std::size_t alignment) override {
        bytes += size;
        return std::pmr::new_delete_resource()->allocate(size, alignment);
    }
    void do_deallocate(void *p, std::size_t size, std::size_t alignment) override {
        bytes -= size;
        std::pmr::new_delete_resource()->deallocate(p, size, alignment);
    }
    bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override { return this == &other; }
};

struct Measured {
    std::size_t memory_bytes;
    std::size_t arena_bytes;  // what the arena took from the default resource
    std::size_t source_bytes; // what the source took from the heap
};

Measured measure(std::string source) {
    // A short source is stored inside the string; a long one, on the heap.
    const std::size_t source_bytes = source.capacity() > std::string().capacity() ? source.capacity() + 1 : 0;
    Recording recording;
    std::pmr::memory_resource *previous = std::pmr::set_default_resource(&recording);
    Measured result{};
    {
        Template parsed;
        TemplateError error;
        const bool ok = parsed.parse(std::move(source), error);
        std::pmr::set_default_resource(previous);
        EXPECT_TRUE(ok) << error.message;
        result = {parsed.memory_bytes(), recording.bytes, source_bytes};
    }
    // Everything is given back.
    EXPECT_EQ(recording.bytes, 0u);
    return result;
}

std::string repeated(std::string_view part, std::size_t times) {
    std::string result;
    for (std::size_t i = 0; i < times; ++i) result += part;
    return result;
}

TEST(Template, MeasuresItsMemory) {
    EXPECT_EQ(Template().memory_bytes(), 0u);

    // The fixed part: what is neither the arena nor the source.
    const Measured empty = measure("");
    EXPECT_EQ(empty.source_bytes, 0u);
    const std::size_t fixed = empty.memory_bytes - empty.arena_bytes;
    EXPECT_GT(fixed, 0u);
    EXPECT_LT(fixed, 1024u);

    // Everything else is counted exactly.
    const Measured text = measure(repeated("hello, world ", 1000));
    const Measured tags = measure(repeated("{{#if a}}{{b.c}} and {{d}}{{else}}{{e}}{{/if}}", 1000));
    const Measured small_tags = measure(repeated("{{#if a}}{{b.c}} and {{d}}{{else}}{{e}}{{/if}}", 10));
    for (const Measured &m : {text, tags, small_tags})
        EXPECT_EQ(m.memory_bytes, fixed + m.arena_bytes + m.source_bytes);

    // And grows with the content.
    EXPECT_GT(text.memory_bytes, empty.memory_bytes + 13000);
    EXPECT_GT(tags.memory_bytes, small_tags.memory_bytes);
    // Tags take much more than their text; text, about nothing more.
    EXPECT_GT(tags.arena_bytes, 4 * text.arena_bytes);
    EXPECT_GT(tags.memory_bytes, tags.source_bytes * 2);
}

// Every prefix is either valid or an error. Mainly for the sanitizers.
TEST(Template, SurvivesTruncation) {
    const std::string source = "a\\{{b}} {{~#each a.[b\\]] as |x y|~}}{{{x}}}{{!-- c --}}{{else if (or \"d\\\"\" @../index "
                               "-1.5) includeZero=true}}\xE2\x82\xAC{{^}} {{&../z}}\n{{/each}}\n{{else}}}";
    for (std::size_t size = 0; size <= source.size(); ++size) parsed(source.substr(0, size));
    for (std::size_t from = 0; from <= source.size(); ++from) parsed(source.substr(from));
}

// The AST of a template parsed to permit the variables `a` and `b`, or the error
// and its reason.
std::string with_variables(std::string source) {
    Template result;
    TemplateError error;
    if (result.parse(std::move(source), error, Template::default_max_nesting,
                     std::chrono::steady_clock::time_point::max(), {"a", "b"})) {
        return ast_dump::statements(result.root());
    }
    return error.message + (error.reason == TemplateError::Reason::unknown_variable ? " (unknown_variable)" : "");
}

TEST(Template, PermittedVariables) {
    EXPECT_NE(with_variables("{{@a}}").find("@var0"), std::string::npos) << with_variables("{{@a}}");
    EXPECT_NE(with_variables("{{@b.c.d}}").find("@var1/c/d"), std::string::npos) << with_variables("{{@b.c.d}}");
    EXPECT_NE(with_variables("{{#if @a}}{{lookup @b 'x'}}{{/if}}").find("@var1"), std::string::npos);
    EXPECT_NE(with_variables("{{@index}}{{@root.x}}").find("@index"), std::string::npos);
    EXPECT_EQ(with_variables("{{@c}}"), "unknown variable \"@c\" (unknown_variable)");
    EXPECT_EQ(with_variables("{{@A}}"), "unknown variable \"@A\" (unknown_variable)");
    // Without them, as before.
    EXPECT_EQ(reason_of("{{@a}}"), "unknown_variable");
    // Not data: a plain name is still a path in the context.
    EXPECT_EQ(with_variables("{{a}}"), parsed("{{a}}"));
}

} // namespace
