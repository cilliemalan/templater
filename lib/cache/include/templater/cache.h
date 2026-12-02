#pragma once

#include "templater/template.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <list>
#include <string_view>
#include <unordered_map>

namespace templater {

// True when `hash` is exactly 64 lowercase hex characters, the only form a
// template hash may take.
bool valid_template_hash(std::string_view hash);

struct CacheLimits {
    // Total memory of the entries, as TemplateCache::entry_size() counts it.
    std::uint64_t max_bytes = std::uint64_t{256} << 20;
    std::size_t max_entries = 100000;
};

struct CacheStats {
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t evictions = 0;
    std::uint64_t bytes = 0; // as counted against CacheLimits::max_bytes
    std::size_t entries = 0;
};

// The template cache: parsed templates in memory, by their template hash, with
// least-recently-used eviction to stay within both limits. A hit needs no
// parse. Single-threaded.
class TemplateCache {
public:
    // The memory of an entry besides its template's own: the entry with its
    // hash, its list node, its index node and a bucket of the index.
    static const std::uint64_t kEntryOverhead;

    explicit TemplateCache(CacheLimits limits = {});

    TemplateCache(const TemplateCache &) = delete;
    TemplateCache &operator=(const TemplateCache &) = delete;

    // The template with this hash, or null on a cache miss. A hit makes it the
    // most recently used. An invalid hash is a miss.
    //
    // The pointer stays valid until the next insert() or clear(), which may
    // evict it: render it before inserting anything.
    const Template *lookup(std::string_view hash);

    // Stores a template under its hash, evicting the least recently used
    // templates to stay within both limits, and returns the stored template,
    // valid as lookup()'s is. A hash already present only becomes the most
    // recently used, and its template is returned. A template bigger than the
    // whole cache is not stored, and null is returned. Only a stored template
    // is moved from.
    //
    // When it throws, as std::bad_alloc, the cache is unchanged. Throws
    // std::invalid_argument for an invalid hash.
    const Template *insert(std::string_view hash, Template &&parsed);

    // Drops every template. Not counted as evictions.
    void clear();

    bool contains(std::string_view hash) const;
    const CacheStats &stats() const { return stats_; }

    // What a template counts against CacheLimits::max_bytes.
    static std::uint64_t entry_size(const Template &parsed);

private:
    struct Entry {
        std::array<char, 64> hash;
        Template parsed;
        std::uint64_t size; // entry_size(parsed)
        std::string_view key() const { return {hash.data(), hash.size()}; }
    };
    using Lru = std::list<Entry>; // most recently used first
    using Index = std::unordered_map<std::string_view, Lru::iterator>; // keys view into lru_

    void drop(Lru::iterator entry);

    CacheLimits limits_;
    Lru lru_;
    Index index_;
    CacheStats stats_;
};

} // namespace templater
