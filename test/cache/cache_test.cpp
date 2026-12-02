#include "templater/cache.h"
#include "templater/hash.h"

#include <gtest/gtest.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace {

namespace fs = std::filesystem;
using templater::CacheLimits;
using templater::TemplateCache;
using templater::template_hash;
using templater::valid_template_hash;

class TemplateCacheTest : public testing::Test {
protected:
    void SetUp() override {
        std::string pattern = (fs::temp_directory_path() / "templater-cache-XXXXXX").string();
        ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
        root_ = pattern;
        dir_ = root_ / TemplateCache::kSubdirectory;
    }
    void TearDown() override {
        cache_.reset();
        std::error_code ignored;
        fs::permissions(dir_, fs::perms::owner_all, ignored);
        fs::remove_all(root_, ignored);
    }

    TemplateCache &open(CacheLimits limits = {}) {
        cache_.reset();
        cache_ = std::make_unique<TemplateCache>(root_.string(), limits,
                                                 [this](const std::string &m) { warnings_.push_back(m); });
        return *cache_;
    }

    void write_file(const fs::path &path, const std::string &content) { std::ofstream(path) << content; }

    // Inserts `text` under its real hash and returns the hash.
    std::string put(const std::string &text) {
        const std::string hash = template_hash(text);
        cache_->insert(hash, text);
        return hash;
    }

    fs::path root_;
    fs::path dir_;
    std::unique_ptr<TemplateCache> cache_;
    std::vector<std::string> warnings_;
};

const std::string kHashA(64, 'a');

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
    EXPECT_FALSE(valid_template_hash("../" + std::string(61, 'a')));
}

TEST(DiskSize, RoundsUpTo4KiB) {
    EXPECT_EQ(TemplateCache::disk_size(0), 4096u);
    EXPECT_EQ(TemplateCache::disk_size(1), 4096u);
    EXPECT_EQ(TemplateCache::disk_size(4096), 4096u);
    EXPECT_EQ(TemplateCache::disk_size(4097), 8192u);
}

TEST_F(TemplateCacheTest, StoresAndReturnsTemplates) {
    TemplateCache &cache = open();
    EXPECT_TRUE(fs::is_directory(dir_));
    EXPECT_FALSE(cache.lookup(kHashA));
    EXPECT_EQ(cache.stats().misses, 1u);

    const std::string text("Hello {{name}}\0!", 16);
    const std::string hash = put(text);
    EXPECT_TRUE(fs::is_regular_file(dir_ / hash));
    EXPECT_FALSE(fs::exists(dir_ / (hash + ".tmp")));
    EXPECT_EQ(cache.lookup(hash), text);
    EXPECT_EQ(cache.stats().hits, 1u);
    EXPECT_EQ(cache.stats().entries, 1u);
    EXPECT_EQ(cache.stats().bytes, 4096u);

    const std::string empty = put("");
    EXPECT_EQ(cache.lookup(empty), "");
    EXPECT_EQ(cache.stats().bytes, 8192u);
}

TEST_F(TemplateCacheTest, InvalidHashesNeverTouchTheDisk) {
    TemplateCache &cache = open();
    write_file(root_ / "secret", "x");
    EXPECT_FALSE(cache.lookup("../secret"));
    EXPECT_FALSE(cache.lookup(std::string(64, 'A')));
    EXPECT_THROW(cache.insert("../secret", "x"), std::invalid_argument);
    EXPECT_THROW(cache.insert(std::string(64, 'A'), "x"), std::invalid_argument);
    EXPECT_EQ(cache.stats().entries, 0u);
}

TEST_F(TemplateCacheTest, InsertingAgainOnlyRefreshesTheEntry) {
    TemplateCache &cache = open();
    cache.insert(kHashA, "first");
    cache.insert(kHashA, "second");
    EXPECT_EQ(cache.lookup(kHashA), "first");
    EXPECT_EQ(cache.stats().entries, 1u);
}

TEST_F(TemplateCacheTest, EvictsLeastRecentlyUsedByEntryCount) {
    TemplateCache &cache = open({1 << 30, 3});
    const std::string a = put("a"), b = put("b"), c = put("c");
    ASSERT_TRUE(cache.lookup(a)); // order now a, c, b
    const std::string d = put("d");
    EXPECT_FALSE(cache.contains(b));
    EXPECT_FALSE(fs::exists(dir_ / b));
    EXPECT_TRUE(cache.contains(a) && cache.contains(c) && cache.contains(d));
    EXPECT_EQ(cache.stats().evictions, 1u);

    cache.insert(c, "c"); // refreshes: order c, d, a
    put("e");
    EXPECT_FALSE(cache.contains(a));
    EXPECT_TRUE(cache.contains(c) && cache.contains(d));
    EXPECT_EQ(cache.stats().entries, 3u);
    EXPECT_EQ(cache.stats().evictions, 2u);
}

TEST_F(TemplateCacheTest, EvictsLeastRecentlyUsedByBytes) {
    TemplateCache &cache = open({4 * 4096, 1000});
    const std::string a = put(std::string(4096, 'a'));     // 1 block
    const std::string b = put(std::string(4097, 'b'));     // 2 blocks
    const std::string c = put(std::string(10, 'c'));       // 1 block
    EXPECT_EQ(cache.stats().bytes, 4 * 4096u);
    const std::string d = put(std::string(5000, 'd'));     // 2 blocks: evicts a, then b
    EXPECT_FALSE(cache.contains(a));
    EXPECT_FALSE(cache.contains(b));
    EXPECT_TRUE(cache.contains(c) && cache.contains(d));
    EXPECT_EQ(cache.stats().bytes, 3 * 4096u);
    EXPECT_EQ(cache.stats().evictions, 2u);

    // Bigger than the whole cache: not stored, nothing evicted.
    const std::string huge = put(std::string(4 * 4096 + 1, 'h'));
    EXPECT_FALSE(cache.contains(huge));
    EXPECT_FALSE(fs::exists(dir_ / huge));
    EXPECT_TRUE(cache.contains(c) && cache.contains(d));
}

TEST_F(TemplateCacheTest, ALostFileIsAMiss) {
    TemplateCache &cache = open();
    const std::string missing = put("missing"), shorter = put("shorter"), longer = put("longer"),
                      symlink = put("symlink");
    fs::remove(dir_ / missing);
    fs::resize_file(dir_ / shorter, 3);
    write_file(dir_ / longer, "longer!");
    fs::remove(dir_ / symlink);
    write_file(root_ / "target", "symlink");
    fs::create_symlink(root_ / "target", dir_ / symlink);

    for (const std::string &hash : {missing, shorter, longer, symlink}) {
        EXPECT_FALSE(cache.lookup(hash));
        EXPECT_FALSE(cache.contains(hash));
    }
    EXPECT_EQ(cache.stats().entries, 0u);
    EXPECT_EQ(cache.stats().bytes, 0u);
    EXPECT_EQ(cache.stats().misses, 4u);
    EXPECT_TRUE(fs::exists(root_ / "target"));

    // It can be supplied again.
    put("missing");
    EXPECT_EQ(cache.lookup(missing), "missing");
}

TEST_F(TemplateCacheTest, ANonRegularFileIsAMissWithoutBlocking) {
    TemplateCache &cache = open();
    const std::string hash = put("fifo");
    fs::remove(dir_ / hash);
    ASSERT_EQ(::mkfifo((dir_ / hash).c_str(), 0600), 0);
    // Opening a FIFO for reading would wait for a writer.
    EXPECT_FALSE(cache.lookup(hash));
    EXPECT_FALSE(cache.contains(hash));
    EXPECT_EQ(cache.stats().entries, 0u);
}

TEST_F(TemplateCacheTest, InsertNeverWritesThroughALinkedTemporaryFile) {
    TemplateCache &cache = open();
    const std::string text = "linked";
    const std::string hash = template_hash(text);
    write_file(root_ / "foreign", "keep");
    fs::create_hard_link(root_ / "foreign", dir_ / (hash + ".tmp"));
    cache.insert(hash, text);
    EXPECT_EQ(cache.lookup(hash), text);
    std::ifstream foreign(root_ / "foreign");
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(foreign), {}), "keep");
    EXPECT_TRUE(warnings_.empty());
}

TEST_F(TemplateCacheTest, RestrictsTheSubdirectoryToItsOwner) {
    fs::create_directories(dir_);
    fs::permissions(dir_, fs::perms::all);
    open();
    EXPECT_EQ(fs::status(dir_).permissions(), fs::perms::owner_all);
}

TEST_F(TemplateCacheTest, AFailedWriteIsOnlyAWarning) {
    TemplateCache &cache = open();
    fs::create_directory(dir_ / (kHashA + ".tmp")); // the temporary file cannot be created
    EXPECT_NO_THROW(cache.insert(kHashA, "x"));
    EXPECT_FALSE(cache.contains(kHashA));
    ASSERT_FALSE(warnings_.empty());
    EXPECT_NE(warnings_[0].find("cannot write"), std::string::npos);

    fs::permissions(dir_, fs::perms::owner_read | fs::perms::owner_exec);
    const std::string hash = template_hash("y");
    warnings_.clear();
    EXPECT_NO_THROW(cache.insert(hash, "y"));
    EXPECT_FALSE(warnings_.empty());
    EXPECT_FALSE(cache.contains(hash));
    EXPECT_EQ(cache.stats().entries, 0u);
}

TEST_F(TemplateCacheTest, StartupWipesOnlyOurRegularFiles) {
    fs::create_directories(dir_);
    const std::string hash = template_hash("old");
    write_file(dir_ / hash, "old");
    write_file(dir_ / (kHashA + ".tmp"), "partial");
    const std::vector<std::string> foreign = {
        "notes.txt", std::string(64, 'A'), std::string(63, 'a'), kHashA + ".bak", kHashA + ".tmp.x",
    };
    for (const std::string &name : foreign) {
        write_file(dir_ / name, "keep");
    }
    write_file(root_ / "outside", "keep");
    const std::string linked(64, 'b'), directory(64, 'c');
    fs::create_symlink(root_ / "outside", dir_ / linked);
    fs::create_directory(dir_ / directory);
    write_file(root_ / kHashA, "keep"); // beside the subdirectory, not in it

    TemplateCache &cache = open();
    EXPECT_FALSE(fs::exists(dir_ / hash));
    EXPECT_FALSE(fs::exists(dir_ / (kHashA + ".tmp")));
    EXPECT_FALSE(cache.lookup(hash));
    for (const std::string &name : foreign) {
        EXPECT_TRUE(fs::exists(dir_ / name)) << name;
    }
    EXPECT_TRUE(fs::is_symlink(dir_ / linked));
    EXPECT_TRUE(fs::is_directory(dir_ / directory));
    EXPECT_TRUE(fs::exists(root_ / "outside"));
    EXPECT_TRUE(fs::exists(root_ / kHashA));
}

TEST_F(TemplateCacheTest, ASecondCacheOnTheSameDirectoryIsRefused) {
    TemplateCache &cache = open();
    const std::string hash = put("kept");
    try {
        TemplateCache second(root_.string(), {}, {});
        FAIL() << "a second cache opened";
    } catch (const std::system_error &e) {
        EXPECT_NE(std::string(e.what()).find("another process"), std::string::npos) << e.what();
    }
    EXPECT_EQ(cache.lookup(hash), "kept"); // and it did not wipe

    cache_.reset(); // releases the lock
    EXPECT_NO_THROW(open());
}

TEST_F(TemplateCacheTest, ASymlinkedSubdirectoryIsRefused) {
    fs::create_directory(root_ / "elsewhere");
    fs::create_directory_symlink(root_ / "elsewhere", dir_);
    EXPECT_THROW(open(), std::system_error);
}

TEST_F(TemplateCacheTest, AMissingDirectoryIsRefused) {
    EXPECT_THROW(TemplateCache((root_ / "absent").string(), {}, {}), std::system_error);
}

} // namespace
