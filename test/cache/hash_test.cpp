#include "templater/hash.h"

#include <gtest/gtest.h>

#include <string>

namespace {

using templater::template_hash;

// Published by NIST with FIPS 202.
TEST(TemplateHash, MatchesPublishedVectors) {
    EXPECT_EQ(template_hash(""), "a7ffc6f8bf1ed76651c14756a061d662f580ff4de43b49fa82d80a4b80f8434a");
    EXPECT_EQ(template_hash("abc"), "3a985da74fe225b2045c172d6bd390bd855f086e3e9d525b46bfe24511431532");
    EXPECT_EQ(template_hash("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
              "41c0dba2a9d6240849100376a8235e2c82e1b9998a999e21db32dd97496d3376");
    EXPECT_EQ(template_hash(std::string(1000000, 'a')),
              "5c8875ae474a3634ba4fd55ec85bffd661f32aca75c6d699d0cdcb6c115891c1");
}

TEST(TemplateHash, CoversBytesAfterANul) {
    EXPECT_NE(template_hash(std::string("a\0b", 3)), template_hash(std::string("a\0c", 3)));
    EXPECT_NE(template_hash(std::string("a\0", 2)), template_hash("a"));
}

} // namespace
