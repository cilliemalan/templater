#include "templater/cache.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <system_error>
#include <vector>

namespace templater {

namespace {

constexpr std::size_t kHashLength = 64;
constexpr std::string_view kTempSuffix = ".tmp";

bool is_lower_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }

// A cache file ("<hash>") or a temporary file ("<hash>.tmp").
bool is_our_name(std::string_view name) {
    if (name.size() == kHashLength + kTempSuffix.size() && name.substr(kHashLength) == kTempSuffix) {
        name = name.substr(0, kHashLength);
    }
    return valid_template_hash(name);
}

std::system_error os_error(int error, const std::string &what) {
    return std::system_error(error, std::generic_category(), what);
}

std::string describe(int error) { return std::error_code(error, std::generic_category()).message(); }

class Fd {
public:
    explicit Fd(int fd) : fd_(fd) {}
    ~Fd() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }
    Fd(const Fd &) = delete;
    Fd &operator=(const Fd &) = delete;
    int get() const { return fd_; }
    int release() {
        const int fd = fd_;
        fd_ = -1;
        return fd;
    }

private:
    int fd_;
};

// Writes all of `bytes`, or returns the errno of the failure.
int write_all(int fd, std::string_view bytes) {
    while (!bytes.empty()) {
        const ssize_t n = ::write(fd, bytes.data(), bytes.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return errno;
        }
        bytes.remove_prefix(static_cast<std::size_t>(n));
    }
    return 0;
}

// Reads exactly `size` bytes and checks that nothing follows them.
std::optional<std::string> read_exactly(int fd, std::uint64_t size) {
    std::string bytes(static_cast<std::size_t>(size) + 1, '\0');
    std::size_t done = 0;
    while (done < bytes.size()) {
        const ssize_t n = ::read(fd, bytes.data() + done, bytes.size() - done);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::nullopt;
        }
        if (n == 0) {
            break;
        }
        done += static_cast<std::size_t>(n);
    }
    if (done != size) {
        return std::nullopt; // short, or longer than it should be
    }
    bytes.resize(done);
    return bytes;
}

} // namespace

bool valid_template_hash(std::string_view hash) {
    if (hash.size() != kHashLength) {
        return false;
    }
    for (const char c : hash) {
        if (!is_lower_hex(c)) {
            return false;
        }
    }
    return true;
}

std::uint64_t TemplateCache::disk_size(std::uint64_t size) {
    // Even an empty file takes an inode and a directory entry: count a block.
    if (size == 0) {
        return kBlockSize;
    }
    const std::uint64_t blocks = size / kBlockSize + (size % kBlockSize != 0 ? 1 : 0);
    return blocks * kBlockSize;
}

TemplateCache::TemplateCache(const std::string &directory, CacheLimits limits, Warn warn)
    : limits_(limits), warn_(std::move(warn)) {
    const Fd parent(::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (parent.get() < 0) {
        throw os_error(errno, "cannot open the cache directory " + directory);
    }
    if (::mkdirat(parent.get(), kSubdirectory, 0700) != 0 && errno != EEXIST) {
        throw os_error(errno, "cannot create " + directory + "/" + kSubdirectory);
    }
    Fd dir(::openat(parent.get(), kSubdirectory, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (dir.get() < 0) {
        throw os_error(errno, "cannot open " + directory + "/" + kSubdirectory);
    }
    // A subdirectory left by someone else may be open to other users: it
    // holds untrusted templates that only we should read or replace.
    if (::fchmod(dir.get(), 0700) != 0) {
        throw os_error(errno, "cannot restrict " + directory + "/" + kSubdirectory + " to its owner");
    }
    // flock belongs to this open file description, so it also excludes a
    // second cache in the same process.
    if (::flock(dir.get(), LOCK_EX | LOCK_NB) != 0) {
        const int error = errno;
        throw os_error(error, error == EWOULDBLOCK
                                  ? "another process is using the cache directory " + directory
                                  : "cannot lock " + directory + "/" + kSubdirectory);
    }
    dir_ = dir.release();
    try {
        wipe();
    } catch (...) {
        ::close(dir_);
        throw;
    }
}

TemplateCache::~TemplateCache() {
    if (dir_ >= 0) {
        ::close(dir_); // releases the lock
    }
}

void TemplateCache::wipe() {
    const int fd = ::dup(dir_);
    if (fd < 0) {
        throw os_error(errno, "cannot read the cache directory");
    }
    DIR *listing = ::fdopendir(fd);
    if (listing == nullptr) {
        const int error = errno;
        ::close(fd);
        throw os_error(error, "cannot read the cache directory");
    }
    ::rewinddir(listing);

    // Collect first: deleting while reading a directory may skip entries.
    std::vector<std::string> names;
    errno = 0;
    while (const dirent *entry = ::readdir(listing)) {
        if (is_our_name(entry->d_name)) {
            names.emplace_back(entry->d_name);
        }
        errno = 0;
    }
    const int error = errno;
    ::closedir(listing);
    if (error != 0) {
        throw os_error(error, "cannot read the cache directory");
    }

    for (const std::string &name : names) {
        struct stat st {};
        if (::fstatat(dir_, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        if (::unlinkat(dir_, name.c_str(), 0) != 0 && errno != ENOENT) {
            throw os_error(errno, "cannot delete a cache file");
        }
    }
}

bool TemplateCache::contains(std::string_view hash) const { return index_.count(hash) != 0; }

std::optional<std::string> TemplateCache::lookup(std::string_view hash) {
    if (!valid_template_hash(hash)) {
        ++stats_.misses;
        return std::nullopt;
    }
    const auto found = index_.find(hash);
    if (found == index_.end()) {
        ++stats_.misses;
        return std::nullopt;
    }
    const Lru::iterator entry = found->second;

    // Non-blocking, so that a FIFO or device in its place cannot stall the
    // event loop, and then only a regular file is read.
    const Fd fd(::openat(dir_, entry->hash.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    std::optional<std::string> bytes;
    struct stat st {};
    if (fd.get() >= 0 && ::fstat(fd.get(), &st) == 0 && S_ISREG(st.st_mode)) {
        bytes = read_exactly(fd.get(), entry->size);
    }
    if (!bytes) {
        drop(entry);
        ++stats_.misses;
        return std::nullopt;
    }
    lru_.splice(lru_.begin(), lru_, entry);
    ++stats_.hits;
    return bytes;
}

void TemplateCache::insert(std::string_view hash, std::string_view bytes) {
    if (!valid_template_hash(hash)) {
        throw std::invalid_argument("invalid template hash");
    }
    if (const auto found = index_.find(hash); found != index_.end()) {
        lru_.splice(lru_.begin(), lru_, found->second);
        return;
    }
    const std::uint64_t size = disk_size(bytes.size());
    if (size > limits_.max_bytes || limits_.max_entries == 0) {
        return;
    }

    // Make room first, so the disk never holds more than the limits allow.
    while (!lru_.empty() && (stats_.bytes + size > limits_.max_bytes || lru_.size() >= limits_.max_entries)) {
        drop(std::prev(lru_.end()));
        ++stats_.evictions;
    }

    const std::string name(hash);
    const std::string temp = name + std::string(kTempSuffix);
    int error = 0;
    {
        // Created afresh: whatever has the name already (a leftover, or a
        // hard link to some other file) is unlinked, never truncated.
        if (::unlinkat(dir_, temp.c_str(), 0) != 0 && errno != ENOENT && errno != EISDIR) {
            error = errno;
        }
        Fd fd(error != 0 ? -1
                         : ::openat(dir_, temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
        if (error == 0) error = fd.get() < 0 ? errno : write_all(fd.get(), bytes);
        if (error == 0 && ::close(fd.release()) != 0) {
            error = errno;
        }
    }
    if (error == 0 && ::renameat(dir_, temp.c_str(), dir_, name.c_str()) != 0) {
        error = errno;
    }
    if (error != 0) {
        warn("cannot write a template to the cache: " + describe(error));
        remove_file(temp);
        return;
    }

    lru_.push_front(Entry{name, bytes.size()});
    index_.emplace(lru_.front().hash, lru_.begin());
    stats_.bytes += size;
    stats_.entries = lru_.size();
}

void TemplateCache::drop(Lru::iterator entry) {
    remove_file(entry->hash);
    stats_.bytes -= disk_size(entry->size);
    index_.erase(entry->hash);
    lru_.erase(entry);
    stats_.entries = lru_.size();
}

void TemplateCache::remove_file(const std::string &name) {
    if (::unlinkat(dir_, name.c_str(), 0) != 0 && errno != ENOENT) {
        warn("cannot delete a cache file: " + describe(errno));
    }
}

void TemplateCache::warn(const std::string &message) const {
    if (warn_) {
        warn_(message);
    } else {
        std::cerr << message << std::endl;
    }
}

} // namespace templater
