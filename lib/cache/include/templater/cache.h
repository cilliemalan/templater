#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace templater {

// True when `hash` is exactly 64 lowercase hex characters, the only form a
// template hash may take before it gets near a path.
bool valid_template_hash(std::string_view hash);

struct CacheLimits {
    // Total size on disk, each file rounded up to 4 KiB.
    std::uint64_t max_bytes = std::uint64_t{1} << 30;
    std::size_t max_entries = 100000;
};

struct CacheStats {
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t evictions = 0;
    std::uint64_t bytes = 0; // as counted against CacheLimits::max_bytes
    std::size_t entries = 0;
};

// The template cache: templates on disk, named by their template hash, with an
// in-memory index of hash, size and LRU position. Losing a file is never an
// error, only a cache miss. Single-threaded.
//
// It owns the subdirectory `kSubdirectory` of the directory it is given, and
// holds an exclusive lock on it for its lifetime. On opening, it deletes the
// regular files in it that are named as cache files or temporary files, and
// leaves everything else alone.
class TemplateCache {
public:
    static constexpr const char *kSubdirectory = "templates";
    static constexpr std::uint64_t kBlockSize = 4096;

    // Receives warnings, such as a failed write. Never template content.
    using Warn = std::function<void(const std::string &)>;

    // Creates the subdirectory if needed, locks it and wipes it. Throws
    // std::system_error when it cannot, including when another process holds
    // the lock.
    TemplateCache(const std::string &directory, CacheLimits limits, Warn warn);
    ~TemplateCache();

    TemplateCache(const TemplateCache &) = delete;
    TemplateCache &operator=(const TemplateCache &) = delete;

    // The template with this hash, or nothing on a cache miss. A hit makes it
    // the most recently used. A file that is missing, of the wrong size or
    // unreadable drops its entry and counts as a miss. An invalid hash is a
    // miss that never touches the disk.
    std::optional<std::string> lookup(std::string_view hash);

    // Stores a template under its hash, evicting the least recently used
    // templates to stay within both limits. A hash already present only
    // becomes the most recently used. A template bigger than the whole cache
    // is not stored. A failed write is reported to `warn` and otherwise
    // ignored. Throws std::invalid_argument for an invalid hash.
    void insert(std::string_view hash, std::string_view bytes);

    bool contains(std::string_view hash) const;
    const CacheStats &stats() const { return stats_; }

    // The bytes `size` template bytes count against CacheLimits::max_bytes.
    static std::uint64_t disk_size(std::uint64_t size);

private:
    struct Entry {
        std::string hash;
        std::uint64_t size; // exact bytes in the file
    };
    using Lru = std::list<Entry>; // most recently used first

    void wipe();
    void drop(Lru::iterator entry);
    void remove_file(const std::string &name);
    void warn(const std::string &message) const;

    int dir_ = -1;
    CacheLimits limits_;
    Warn warn_;
    Lru lru_;
    std::unordered_map<std::string_view, Lru::iterator> index_; // views into lru_
    CacheStats stats_;
};

} // namespace templater
