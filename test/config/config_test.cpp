#include "templater/config.h"
#include "templater/template.h"

#include <gtest/gtest.h>

#include <initializer_list>
#include <string>
#include <vector>

namespace {

using namespace std::chrono_literals;
using templater::Config;
using templater::ConfigError;

constexpr std::size_t kStack = std::size_t{8} << 20;

Config load(std::initializer_list<std::string> variables, std::optional<std::size_t> stack = kStack) {
    std::vector<std::string> owned(variables);
    std::vector<const char *> environment;
    for (const std::string &variable : owned) environment.push_back(variable.c_str());
    environment.push_back(nullptr);
    return templater::load_config(environment.data(), stack);
}

// The message of the error loading `variables` throws, or "" when it loads.
std::string failure(std::initializer_list<std::string> variables, std::optional<std::size_t> stack = kStack) {
    try {
        load(variables, stack);
    } catch (const ConfigError &error) {
        return error.what();
    }
    return "";
}

TEST(Config, Defaults) {
    const Config config = load({"PATH=/bin", "HOME=/"});
    EXPECT_EQ(config.address, "0.0.0.0");
    EXPECT_EQ(config.port, 3000);
    EXPECT_EQ(config.max_template, 1u << 20);
    EXPECT_EQ(config.max_data, 100u << 10);
    EXPECT_EQ(config.max_body, 8u << 20);
    EXPECT_EQ(config.max_output, 10u << 20);
    EXPECT_EQ(config.max_nesting, 64u);
    EXPECT_EQ(config.max_json_nesting, 64u);
    EXPECT_EQ(config.max_steps, 1'000'000u);
    EXPECT_EQ(config.render_timeout, 100ms);
    EXPECT_EQ(config.receive_timeout, 30s);
    EXPECT_EQ(config.max_connections, 1024u);
    EXPECT_EQ(config.max_buffered_bodies, 256u << 20);
    EXPECT_EQ(config.max_buffered_responses, 256u << 20);
    EXPECT_EQ(config.cache_max_bytes, 256u << 20);
    EXPECT_EQ(config.cache_max_entries, 100000u);
    EXPECT_EQ(config.shutdown_grace, 10s);
    EXPECT_TRUE(config.log_requests);
    EXPECT_FALSE(config.tls());
    // The same as a default-constructed one.
    EXPECT_EQ(load({}).max_template, Config().max_template);
}

TEST(Config, ReadsEverySetting) {
    const Config config = load({
        "TEMPLATER_LISTEN=127.0.0.1:8080",
        "TEMPLATER_MAX_TEMPLATE_SIZE=2MiB",
        "TEMPLATER_MAX_DATA_SIZE=1000",
        "TEMPLATER_MAX_BODY_SIZE=16MiB",
        "TEMPLATER_MAX_OUTPUT_SIZE=1GiB",
        "TEMPLATER_MAX_NESTING=32",
        "TEMPLATER_MAX_JSON_NESTING=128",
        "TEMPLATER_MAX_STEPS=5000000",
        "TEMPLATER_RENDER_TIMEOUT=2s",
        "TEMPLATER_RECEIVE_TIMEOUT=500ms",
        "TEMPLATER_MAX_CONNECTIONS=10",
        "TEMPLATER_MAX_BUFFERED_BODIES=64KiB",
        "TEMPLATER_MAX_BUFFERED_RESPONSES=12B",
        "TEMPLATER_CACHE_MAX_SIZE=3GiB",
        "TEMPLATER_CACHE_MAX_ENTRIES=7",
        "TEMPLATER_SHUTDOWN_GRACE=0s",
        "TEMPLATER_LOG_REQUESTS=false",
        "TEMPLATER_TLS_CERT_FILE=/etc/templater/cert.pem",
        "TEMPLATER_TLS_KEY_FILE=/etc/templater/key.pem",
    });
    EXPECT_TRUE(config.tls());
    EXPECT_EQ(config.tls_cert_file, "/etc/templater/cert.pem");
    EXPECT_EQ(config.tls_key_file, "/etc/templater/key.pem");
    EXPECT_EQ(config.address, "127.0.0.1");
    EXPECT_EQ(config.port, 8080);
    EXPECT_EQ(config.max_template, 2u << 20);
    EXPECT_EQ(config.max_data, 1000u);
    EXPECT_EQ(config.max_body, 16u << 20);
    EXPECT_EQ(config.max_output, 1u << 30);
    EXPECT_EQ(config.max_nesting, 32u);
    EXPECT_EQ(config.max_json_nesting, 128u);
    EXPECT_EQ(config.max_steps, 5'000'000u);
    EXPECT_EQ(config.render_timeout, 2s);
    EXPECT_EQ(config.receive_timeout, 500ms);
    EXPECT_EQ(config.max_connections, 10u);
    EXPECT_EQ(config.max_buffered_bodies, 64u << 10);
    EXPECT_EQ(config.max_buffered_responses, 12u);
    EXPECT_EQ(config.cache_max_bytes, std::uint64_t{3} << 30);
    EXPECT_EQ(config.cache_max_entries, 7u);
    EXPECT_EQ(config.shutdown_grace, 0ms);
    EXPECT_FALSE(config.log_requests);
}

TEST(Config, ListenAddresses) {
    EXPECT_EQ(load({"TEMPLATER_LISTEN=[::]:0"}).address, "::");
    EXPECT_EQ(load({"TEMPLATER_LISTEN=[::1]:443"}).port, 443);
    EXPECT_EQ(load({"TEMPLATER_LISTEN=0.0.0.0:65535"}).port, 65535);
    for (const char *bad : {"localhost:3000", "0.0.0.0", "0.0.0.0:", "0.0.0.0:65536", "0.0.0.0:-1", ":3000",
                            "::1:3000", "[::1]", "[::1]3000", "[localhost]:1", "1.2.3:4", "0.0.0.0:3000 ", ""}) {
        EXPECT_NE(failure({std::string("TEMPLATER_LISTEN=") + bad}), "") << bad;
    }
}

TEST(Config, ParsesUnits) {
    EXPECT_EQ(load({"TEMPLATER_MAX_DATA_SIZE=3KiB"}).max_data, 3072u);
    EXPECT_EQ(load({"TEMPLATER_MAX_DATA_SIZE=3B"}).max_data, 3u);
    EXPECT_EQ(load({"TEMPLATER_RENDER_TIMEOUT=250ms"}).render_timeout, 250ms);
    EXPECT_EQ(load({"TEMPLATER_SHUTDOWN_GRACE=0ms"}).shutdown_grace, 0ms);
    EXPECT_EQ(load({"TEMPLATER_MAX_STEPS=007"}).max_steps, 7u);
}

TEST(Config, RejectsInvalidValuesNamingTheVariable) {
    for (const char *variable : {
             "TEMPLATER_MAX_DATA_SIZE=", "TEMPLATER_MAX_DATA_SIZE=0", "TEMPLATER_MAX_DATA_SIZE=-1",
             "TEMPLATER_MAX_DATA_SIZE=+1", "TEMPLATER_MAX_DATA_SIZE=1.5", "TEMPLATER_MAX_DATA_SIZE=1 KiB",
             "TEMPLATER_MAX_DATA_SIZE=1kb", "TEMPLATER_MAX_DATA_SIZE=KiB", "TEMPLATER_MAX_DATA_SIZE= 1",
             "TEMPLATER_MAX_DATA_SIZE=99999999999999999999999", "TEMPLATER_MAX_DATA_SIZE=9999999999GiB",
             "TEMPLATER_MAX_TEMPLATE_SIZE=4GiB", "TEMPLATER_MAX_STEPS=1MiB", "TEMPLATER_MAX_STEPS=0",
             "TEMPLATER_RENDER_TIMEOUT=100", "TEMPLATER_RENDER_TIMEOUT=0ms", "TEMPLATER_RENDER_TIMEOUT=1m",
             "TEMPLATER_RENDER_TIMEOUT=100000s", "TEMPLATER_RECEIVE_TIMEOUT=0s", "TEMPLATER_SHUTDOWN_GRACE=10", "TEMPLATER_MAX_NESTING=0",
             "TEMPLATER_MAX_JSON_NESTING=100001", "TEMPLATER_MAX_CONNECTIONS=0", "TEMPLATER_CACHE_MAX_ENTRIES=0",
             "TEMPLATER_CACHE_MAX_SIZE=0B", "TEMPLATER_LOG_REQUESTS=yes", "TEMPLATER_LOG_REQUESTS=TRUE",
             "TEMPLATER_LOG_REQUESTS", "TEMPLATER_TLS_CERT_FILE=", "TEMPLATER_TLS_KEY_FILE=",
             "TEMPLATER_AUTH=", "TEMPLATER_AUTH=Key", "TEMPLATER_AUTH=client_cert", "TEMPLATER_AUTH=mtls",
             "TEMPLATER_KEYS_FILE=", "TEMPLATER_TLS_CLIENT_CA_FILE=",
         }) {
        const std::string name = std::string(variable).substr(0, std::string(variable).find('='));
        const std::string message = failure({variable});
        EXPECT_NE(message.find("invalid " + name + ":"), std::string::npos) << variable << ": " << message;
    }
    // The value is not repeated, in case it is something secret.
    EXPECT_EQ(failure({"TEMPLATER_MAX_STEPS=secret"}).find("secret"), std::string::npos);
}

TEST(Config, RejectsUnknownSettings) {
    EXPECT_EQ(failure({"TEMPLATER_MAX_STEP=5"}), "unknown setting TEMPLATER_MAX_STEP");
    EXPECT_EQ(failure({"TEMPLATER_=5"}), "unknown setting TEMPLATER_");
    EXPECT_EQ(failure({"TEMPLATER_listen=0.0.0.0:1"}), "unknown setting TEMPLATER_listen");
    // The cache is in memory: there is no directory to set.
    EXPECT_EQ(failure({"TEMPLATER_CACHE_DIR=/cache"}), "unknown setting TEMPLATER_CACHE_DIR");
    // Other variables are not ours.
    EXPECT_EQ(failure({"TEMPLATERX=1", "XTEMPLATER_LISTEN=1", "templater_listen=1"}), "");
}

TEST(Config, TlsNeedsBothCertificateAndKey) {
    EXPECT_EQ(failure({"TEMPLATER_TLS_CERT_FILE=/c.pem"}), "TEMPLATER_TLS_CERT_FILE needs TEMPLATER_TLS_KEY_FILE");
    EXPECT_EQ(failure({"TEMPLATER_TLS_KEY_FILE=/k.pem"}), "TEMPLATER_TLS_KEY_FILE needs TEMPLATER_TLS_CERT_FILE");
    EXPECT_TRUE(load({"TEMPLATER_TLS_CERT_FILE=/c.pem", "TEMPLATER_TLS_KEY_FILE=/k.pem"}).tls());
}

TEST(Config, AuthModes) {
    const std::string cert = "TEMPLATER_TLS_CERT_FILE=/c.pem";
    const std::string key = "TEMPLATER_TLS_KEY_FILE=/k.pem";
    EXPECT_EQ(load({}).auth, templater::AuthMode::none);
    EXPECT_EQ(load({"TEMPLATER_AUTH=none"}).auth, templater::AuthMode::none);
    EXPECT_EQ(load({"TEMPLATER_AUTH=none", cert, key}).auth, templater::AuthMode::none);

    const Config keyed = load({"TEMPLATER_AUTH=key", "TEMPLATER_KEYS_FILE=/keys", cert, key});
    EXPECT_EQ(keyed.auth, templater::AuthMode::key);
    EXPECT_EQ(keyed.keys_file, "/keys");
    const Config certified = load({"TEMPLATER_AUTH=client-cert", "TEMPLATER_TLS_CLIENT_CA_FILE=/ca.pem", cert, key});
    EXPECT_EQ(certified.auth, templater::AuthMode::client_cert);
    EXPECT_EQ(certified.client_ca_file, "/ca.pem");
}

TEST(Config, RefusesEveryUnsafeAuthCombination) {
    const std::string cert = "TEMPLATER_TLS_CERT_FILE=/c.pem";
    const std::string key = "TEMPLATER_TLS_KEY_FILE=/k.pem";
    // Without TLS, keys and certificates would cross the network in the clear.
    const std::string key_needs_tls = "TEMPLATER_AUTH=key needs TLS: set TEMPLATER_TLS_CERT_FILE and TEMPLATER_TLS_KEY_FILE";
    EXPECT_EQ(failure({"TEMPLATER_AUTH=key", "TEMPLATER_KEYS_FILE=/keys"}), key_needs_tls);
    EXPECT_EQ(failure({"TEMPLATER_AUTH=key"}), key_needs_tls);
    const std::string cert_needs_tls =
        "TEMPLATER_AUTH=client-cert needs TLS: set TEMPLATER_TLS_CERT_FILE and TEMPLATER_TLS_KEY_FILE";
    EXPECT_EQ(failure({"TEMPLATER_AUTH=client-cert", "TEMPLATER_TLS_CLIENT_CA_FILE=/ca.pem"}), cert_needs_tls);
    EXPECT_EQ(failure({"TEMPLATER_AUTH=client-cert"}), cert_needs_tls);
    // Half of TLS is refused before the mode is looked at.
    EXPECT_EQ(failure({"TEMPLATER_AUTH=key", "TEMPLATER_KEYS_FILE=/keys", cert}),
              "TEMPLATER_TLS_CERT_FILE needs TEMPLATER_TLS_KEY_FILE");

    // Each mode needs its own file.
    EXPECT_EQ(failure({"TEMPLATER_AUTH=key", cert, key}), "TEMPLATER_AUTH=key needs TEMPLATER_KEYS_FILE");
    EXPECT_EQ(failure({"TEMPLATER_AUTH=client-cert", cert, key}),
              "TEMPLATER_AUTH=client-cert needs TEMPLATER_TLS_CLIENT_CA_FILE");

    // And only its own: a file another mode would use means a misconfiguration.
    for (const std::string mode : {"", "TEMPLATER_AUTH=none", "TEMPLATER_AUTH=client-cert"}) {
        std::vector<std::string> variables = {"TEMPLATER_KEYS_FILE=/keys", cert, key};
        if (!mode.empty()) variables.push_back(mode);
        if (mode == "TEMPLATER_AUTH=client-cert") variables.push_back("TEMPLATER_TLS_CLIENT_CA_FILE=/ca.pem");
        std::vector<const char *> environment;
        for (const auto &v : variables) environment.push_back(v.c_str());
        environment.push_back(nullptr);
        EXPECT_THROW(templater::load_config(environment.data(), kStack), ConfigError) << mode;
    }
    EXPECT_EQ(failure({"TEMPLATER_KEYS_FILE=/keys"}), "TEMPLATER_KEYS_FILE is only for TEMPLATER_AUTH=key");
    EXPECT_EQ(failure({"TEMPLATER_TLS_CLIENT_CA_FILE=/ca.pem", cert, key}),
              "TEMPLATER_TLS_CLIENT_CA_FILE is only for TEMPLATER_AUTH=client-cert");
    EXPECT_EQ(failure({"TEMPLATER_AUTH=key", "TEMPLATER_KEYS_FILE=/keys", "TEMPLATER_TLS_CLIENT_CA_FILE=/ca.pem",
                       cert, key}),
              "TEMPLATER_TLS_CLIENT_CA_FILE is only for TEMPLATER_AUTH=client-cert");
}

TEST(Config, TheFirstOfDuplicatesCounts) {
    EXPECT_EQ(load({"TEMPLATER_MAX_STEPS=5", "TEMPLATER_MAX_STEPS=6"}).max_steps, 5u);
}

TEST(Config, NestingMustFitTheStack) {
    constexpr std::size_t per_level = templater::Template::stack_per_nesting_level;
    constexpr std::size_t stack = templater::kStackReserve + 100 * per_level;
    EXPECT_EQ(load({"TEMPLATER_MAX_NESTING=100"}, stack).max_nesting, 100u);
    const std::string message = failure({"TEMPLATER_MAX_NESTING=101"}, stack);
    EXPECT_NE(message.find("invalid TEMPLATER_MAX_NESTING"), std::string::npos) << message;
    EXPECT_NE(message.find("at most 100"), std::string::npos) << message;
    // Even the default is refused on a tiny stack.
    EXPECT_NE(failure({}, 64 << 10), "");
    // An unlimited stack allows the most the setting does.
    EXPECT_EQ(load({"TEMPLATER_MAX_NESTING=100000"}, std::nullopt).max_nesting, 100000u);
    // The default fits Linux's usual 8 MiB with room to spare.
    EXPECT_LE(templater::kStackReserve + Config().max_nesting * per_level, kStack / 4);
}

TEST(Config, FormatsEndpoints) {
    EXPECT_EQ(templater::endpoint("0.0.0.0", 3000), "0.0.0.0:3000");
    EXPECT_EQ(templater::endpoint("::1", 80), "[::1]:80");
}

TEST(Config, Variables) {
    EXPECT_TRUE(load({}).variables.empty());
    EXPECT_TRUE(load({"TEMPLATER_VARIABLES="}).variables.empty());
    EXPECT_TRUE(load({"TEMPLATER_VARIABLES=  "}).variables.empty());
    EXPECT_EQ(load({"TEMPLATER_VARIABLES=unsubscribe"}).variables, std::vector<std::string>{"unsubscribe"});
    EXPECT_EQ(load({"TEMPLATER_VARIABLES=a, _b2 ,Cc,a"}).variables, (std::vector<std::string>{"a", "_b2", "Cc"}));
    for (const std::string value : {"a,", ",a", "a,,b", "2a", "a-b", "a.b", "@a", "a b", "é", "index", "key",
                                    "first", "last", "root", "this", "true", "false", "null", "undefined", "else",
                                    "a,root"}) {
        const std::string message = failure({"TEMPLATER_VARIABLES=" + value});
        EXPECT_EQ(message.rfind("invalid TEMPLATER_VARIABLES: expected names separated by commas", 0), 0u)
            << value << ": " << message;
    }
}

} // namespace
