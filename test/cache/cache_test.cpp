#include "templater/cache.h"
#include "templater/hash.h"
#include "templater/template.h"

#include <gtest/gtest.h>

#include <malloc.h>

#include <chrono>
#include <cstdint>
#include <new>
#include <random>
#include <stdexcept>
#include <string>

#if defined(__SANITIZE_ADDRESS__)
#define TEMPLATER_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define TEMPLATER_ASAN 1
#endif
#endif

namespace {

using templater::CacheLimits;
using templater::Template;
using templater::TemplateCache;
using templater::template_hash;
using templater::valid_template_hash;

Template parse(const std::string &source) {
    Template parsed;
    templater::TemplateError error;
    if (!parsed.parse(source, error)) throw std::runtime_error("does not parse: " + error.message);
    return parsed;
}

std::uint64_t size_of(const std::string &source) { return TemplateCache::entry_size(parse(source)); }

// Parses `source`, inserts it under its real hash and returns the hash.
std::string put(TemplateCache &cache, const std::string &source) {
    const std::string hash = template_hash(source);
    cache.insert(hash, parse(source));
    return hash;
}

TEST(ValidTemplateHash, AcceptsOnly64LowercaseHex) {
    EXPECT_TRUE(valid_template_hash(template_hash("x")));
    EXPECT_TRUE(valid_template_hash(std::string(64, '0')));
    EXPECT_FALSE(valid_template_hash(""));
    EXPECT_FALSE(valid_template_hash(std::string(63, 'a')));
    EXPECT_FALSE(valid_template_hash(std::string(65, 'a')));
    EXPECT_FALSE(valid_template_hash(std::string(64, 'A')));
    EXPECT_FALSE(valid_template_hash(std::string(64, 'g')));
    EXPECT_FALSE(valid_template_hash(std::string(63, 'a') + "/"));
    EXPECT_FALSE(valid_template_hash(std::string(63, 'a') + '\0'));
}

TEST(TemplateCache, EntrySizeIsTheTemplatesMemoryAndAFixedOverhead) {
    const Template parsed = parse("Hello {{name}}, {{#each items}}{{this}}{{/each}}");
    EXPECT_EQ(TemplateCache::entry_size(parsed), parsed.memory_bytes() + TemplateCache::kEntryOverhead);
    // At least the entry, its hash and a node of each container.
    EXPECT_GT(TemplateCache::kEntryOverhead, 64u + sizeof(Template) + 4 * sizeof(void *));
    EXPECT_LT(size_of("x"), size_of(std::string(10000, 'x')));
}

TEST(TemplateCache, StoresAndReturnsParsedTemplates) {
    TemplateCache cache;
    EXPECT_EQ(cache.lookup(template_hash("x")), nullptr);
    EXPECT_EQ(cache.stats().misses, 1u);

    const std::string source = "Hello {{name}}";
    const std::string hash = template_hash(source);
    const Template *stored = cache.insert(hash, parse(source));
    ASSERT_NE(stored, nullptr);
    EXPECT_EQ(stored->source(), source);
    EXPECT_NE(stored->root(), nullptr);
    EXPECT_EQ(cache.lookup(hash), stored);
    EXPECT_EQ(cache.stats().hits, 1u);
    EXPECT_EQ(cache.stats().misses, 1u);
    EXPECT_EQ(cache.stats().entries, 1u);
    EXPECT_EQ(cache.stats().bytes, size_of(source));

    const std::string empty = put(cache, "");
    ASSERT_NE(cache.lookup(empty), nullptr);
    EXPECT_EQ(cache.lookup(empty)->source(), "");
    EXPECT_EQ(cache.stats().bytes, size_of(source) + size_of(""));
    EXPECT_EQ(cache.stats().hits, 3u);
}

TEST(TemplateCache, InvalidHashes) {
    TemplateCache cache;
    EXPECT_EQ(cache.lookup("../secret"), nullptr);
    EXPECT_EQ(cache.lookup(std::string(64, 'A')), nullptr);
    EXPECT_EQ(cache.stats().misses, 2u);
    EXPECT_THROW(cache.insert("../secret", parse("x")), std::invalid_argument);
    EXPECT_THROW(cache.insert(std::string(64, 'A'), parse("x")), std::invalid_argument);
    EXPECT_EQ(cache.stats().entries, 0u);
}

TEST(TemplateCache, InsertingAPresentHashOnlyRefreshesIt) {
    TemplateCache cache({1 << 30, 2});
    const std::string hash(64, 'a');
    const Template *first = cache.insert(hash, parse("first"));
    const std::string b = put(cache, "b"); // order b, a
    Template second = parse("second");
    EXPECT_EQ(cache.insert(hash, std::move(second)), first); // order a, b
    EXPECT_EQ(second.source(), "second"); // not moved from
    EXPECT_EQ(cache.lookup(hash)->source(), "first");
    EXPECT_EQ(cache.stats().entries, 2u);
    EXPECT_EQ(cache.stats().bytes, size_of("first") + size_of("b"));

    put(cache, "c"); // evicts b, the least recently used
    EXPECT_FALSE(cache.contains(b));
    EXPECT_TRUE(cache.contains(hash));
}

TEST(TemplateCache, EvictsLeastRecentlyUsedByEntryCount) {
    TemplateCache cache({1 << 30, 3});
    const std::string a = put(cache, "a"), b = put(cache, "b"), c = put(cache, "c");
    ASSERT_NE(cache.lookup(a), nullptr); // order a, c, b
    const std::string d = put(cache, "d");
    EXPECT_FALSE(cache.contains(b));
    EXPECT_TRUE(cache.contains(a) && cache.contains(c) && cache.contains(d));
    EXPECT_EQ(cache.stats().evictions, 1u);

    cache.insert(c, parse("c")); // refreshes: order c, d, a
    put(cache, "e");
    EXPECT_FALSE(cache.contains(a));
    EXPECT_TRUE(cache.contains(c) && cache.contains(d));
    EXPECT_EQ(cache.stats().entries, 3u);
    EXPECT_EQ(cache.stats().evictions, 2u);
    EXPECT_EQ(cache.stats().bytes, size_of("c") + size_of("d") + size_of("e"));
}

TEST(TemplateCache, EvictsLeastRecentlyUsedByBytes) {
    const std::string a(1000, 'a'), b(2000, 'b'), c(10, 'c'), d(2500, 'd');
    // Room for a, b and c, but not d besides them, nor besides b and c.
    const std::uint64_t max = size_of(a) + size_of(b) + size_of(c);
    ASSERT_GT(size_of(d), size_of(a));
    ASSERT_LE(size_of(c) + size_of(d), max);
    TemplateCache cache({max, 1000});
    const std::string ha = put(cache, a), hb = put(cache, b), hc = put(cache, c);
    EXPECT_EQ(cache.stats().bytes, max);
    EXPECT_EQ(cache.stats().evictions, 0u);

    const std::string hd = put(cache, d); // evicts a, then b
    EXPECT_FALSE(cache.contains(ha));
    EXPECT_FALSE(cache.contains(hb));
    EXPECT_TRUE(cache.contains(hc) && cache.contains(hd));
    EXPECT_EQ(cache.stats().bytes, size_of(c) + size_of(d));
    EXPECT_EQ(cache.stats().evictions, 2u);
}

TEST(TemplateCache, ATemplateBiggerThanTheCacheIsNotStored) {
    const std::string small = "small", huge(5000, 'h');
    TemplateCache cache({size_of(huge) - 1, 1000});
    const std::string hs = put(cache, small);
    Template parsed = parse(huge);
    EXPECT_EQ(cache.insert(template_hash(huge), std::move(parsed)), nullptr);
    EXPECT_EQ(parsed.source(), huge); // not moved from: it can still be rendered
    EXPECT_FALSE(cache.contains(template_hash(huge)));
    EXPECT_TRUE(cache.contains(hs)); // and nothing was evicted for it
    EXPECT_EQ(cache.stats().evictions, 0u);
    EXPECT_EQ(cache.stats().entries, 1u);

    // Exactly the whole cache fits, alone.
    TemplateCache exact({size_of(huge), 1000});
    put(exact, small);
    EXPECT_NE(exact.insert(template_hash(huge), parse(huge)), nullptr);
    EXPECT_EQ(exact.stats().entries, 1u);
    EXPECT_EQ(exact.stats().bytes, size_of(huge));
}

TEST(TemplateCache, BytesReturnToZero) {
    TemplateCache cache({size_of(std::string(3000, 'x')), 1000});
    for (int i = 0; i < 50; ++i) put(cache, std::string(static_cast<std::size_t>(i * 50), 'x') + "{{a}}");
    EXPECT_GT(cache.stats().evictions, 0u);
    EXPECT_LE(cache.stats().bytes, size_of(std::string(3000, 'x')));
    cache.clear();
    EXPECT_EQ(cache.stats().bytes, 0u);
    EXPECT_EQ(cache.stats().entries, 0u);
    EXPECT_EQ(cache.lookup(template_hash("{{a}}")), nullptr);

    // Evicted one by one, to the last.
    TemplateCache one({1 << 30, 1});
    put(one, "a");
    put(one, "b");
    EXPECT_EQ(one.stats().evictions, 1u);
    EXPECT_EQ(one.stats().bytes, size_of("b"));
    one.clear();
    EXPECT_EQ(one.stats().bytes, 0u);
}

TEST(TemplateCache, ALookupPointerSurvivesOtherLookups) {
    TemplateCache cache;
    const std::string a = put(cache, "a{{x}}");
    const Template *found = cache.lookup(a);
    for (int i = 0; i < 10; ++i) put(cache, std::to_string(i));
    for (int i = 0; i < 10; ++i) cache.lookup(template_hash(std::to_string(i)));
    EXPECT_EQ(cache.lookup(a), found);
    EXPECT_EQ(found->source(), "a{{x}}");
}

#ifndef TEMPLATER_ASAN
std::int64_t heap_in_use() {
    const struct mallinfo2 info = ::mallinfo2();
    return static_cast<std::int64_t>(info.uordblks + info.hblkhd);
}

// Inserts templates of mixed sizes, many times the caps, for a few seconds.
// The heap must stay within the byte cap plus a margin throughout, and return
// close to where it started once the cache is emptied: memory that is freed
// but kept by the allocator shows here, where LeakSanitizer sees nothing.
TEST(TemplateCache, ChurnKeepsTheHeapWithinTheCap) {
    constexpr std::uint64_t max_bytes = std::uint64_t{8} << 20;
    // The cache does not count the allocator's own overhead of each block.
    constexpr std::int64_t margin = std::int64_t{2} << 20;

    std::mt19937 random(42);
    // Mostly small templates, some large ones, all with tags.
    const auto make_source = [&random](std::uint64_t serial) {
        const std::size_t kind = random() % 10;
        const std::size_t repeats = kind < 7 ? 1 + random() % 20 : kind < 9 ? 100 + random() % 400 : 2000 + random() % 4000;
        std::string source = "#" + std::to_string(serial) + " ";
        for (std::size_t i = 0; i < repeats; ++i) source += "Dear {{name}}, {{#if a}}{{b}}{{else}}text{{/if}} ";
        return source;
    };

    const std::int64_t before = heap_in_use();
    std::int64_t peak = 0;
    {
        TemplateCache cache({max_bytes, 2000});
        const auto start = std::chrono::steady_clock::now();
        std::uint64_t inserted = 0, inserted_bytes = 0;
        while (std::chrono::steady_clock::now() - start < std::chrono::seconds(3)) {
            for (int i = 0; i < 100; ++i) {
                const std::string source = make_source(inserted);
                Template parsed = parse(source);
                inserted_bytes += TemplateCache::entry_size(parsed);
                cache.insert(template_hash(source), std::move(parsed));
                ++inserted;
                if (i % 10 == 0) cache.lookup(template_hash(make_source(inserted / 2)));
            }
            ASSERT_LE(cache.stats().bytes, max_bytes);
            const std::int64_t during = heap_in_use() - before;
            peak = std::max(peak, during);
            ASSERT_LE(during, static_cast<std::int64_t>(max_bytes) + margin)
                << "after " << inserted << " templates, the cache counting " << cache.stats().bytes << " bytes";
        }
        EXPECT_GT(inserted_bytes, 10 * max_bytes) << "the churn was not many times the cap";
        EXPECT_GT(cache.stats().evictions, 0u);
        cache.clear();
        EXPECT_LE(heap_in_use() - before, std::int64_t{256} << 10) << "after clearing";
    }
    EXPECT_LE(heap_in_use() - before, std::int64_t{256} << 10) << "after destroying the cache";
    EXPECT_GT(peak, static_cast<std::int64_t>(max_bytes) / 2) << "the cache never filled";
}
#endif

} // namespace
