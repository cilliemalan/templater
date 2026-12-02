#include "templater/cache.h"

#include <algorithm>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace templater {

namespace {

constexpr std::size_t kHashLength = 64;

bool is_lower_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }

} // namespace

bool valid_template_hash(std::string_view hash) {
    return hash.size() == kHashLength && std::all_of(hash.begin(), hash.end(), is_lower_hex);
}

// A list node holds its value and two links. An index node holds its value,
// a link and its key's cached hash code, and the index keeps about one bucket,
// a pointer, per node. The allocator's own bookkeeping is not counted.
const std::uint64_t TemplateCache::kEntryOverhead =
    sizeof(Entry) + 2 * sizeof(void *) + sizeof(Index::value_type) + sizeof(void *) + sizeof(std::size_t) +
    sizeof(void *);

TemplateCache::TemplateCache(CacheLimits limits) : limits_(limits) {}

std::uint64_t TemplateCache::entry_size(const Template &parsed) { return parsed.memory_bytes() + kEntryOverhead; }

bool TemplateCache::contains(std::string_view hash) const { return index_.count(hash) != 0; }

const Template *TemplateCache::lookup(std::string_view hash) {
    const auto found = valid_template_hash(hash) ? index_.find(hash) : index_.end();
    if (found == index_.end()) {
        ++stats_.misses;
        return nullptr;
    }
    lru_.splice(lru_.begin(), lru_, found->second);
    ++stats_.hits;
    return &found->second->parsed;
}

const Template *TemplateCache::insert(std::string_view hash, Template &&parsed) {
    if (!valid_template_hash(hash)) {
        throw std::invalid_argument("invalid template hash");
    }
    if (const auto found = index_.find(hash); found != index_.end()) {
        lru_.splice(lru_.begin(), lru_, found->second);
        return &found->second->parsed;
    }
    const std::uint64_t size = entry_size(parsed);
    if (size > limits_.max_bytes || limits_.max_entries == 0) {
        return nullptr;
    }

    // Everything that allocates comes first, so that running out of memory
    // leaves the cache as it was. A node spliced into lru_ keeps its iterator.
    Lru node;
    node.push_back(Entry{{}, Template(), size});
    std::copy(hash.begin(), hash.end(), node.front().hash.begin());
    const auto slot = index_.emplace(node.front().key(), node.begin()).first;
    node.front().parsed = std::move(parsed);

    while (!lru_.empty() && (stats_.bytes + size > limits_.max_bytes || lru_.size() >= limits_.max_entries)) {
        drop(std::prev(lru_.end()));
        ++stats_.evictions;
    }
    lru_.splice(lru_.begin(), node);
    stats_.bytes += size;
    stats_.entries = lru_.size();
    return &slot->second->parsed;
}

void TemplateCache::clear() {
    index_.clear();
    lru_.clear();
    stats_.bytes = 0;
    stats_.entries = 0;
}

void TemplateCache::drop(Lru::iterator entry) {
    stats_.bytes -= entry->size;
    index_.erase(entry->key());
    lru_.erase(entry);
    stats_.entries = lru_.size();
}

} // namespace templater
