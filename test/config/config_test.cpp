#include "templater/config.h"

#include <gtest/gtest.h>

namespace {

TEST(Config, DefaultsToEveryAddressOnPort3000) {
    const templater::Config config;
    EXPECT_EQ(config.address, "0.0.0.0");
    EXPECT_EQ(config.port, 3000);
}

TEST(Config, FormatsEndpoints) {
    EXPECT_EQ(templater::endpoint("0.0.0.0", 3000), "0.0.0.0:3000");
    EXPECT_EQ(templater::endpoint("::1", 80), "[::1]:80");
}

} // namespace
