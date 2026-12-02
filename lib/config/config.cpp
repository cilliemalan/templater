#include "templater/config.h"

#include "templater/template.h"

#include <arpa/inet.h>
#include <sys/resource.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <limits>
#include <string_view>
#include <vector>

namespace templater {

namespace {

constexpr std::string_view kPrefix = "TEMPLATER_";
constexpr std::uint64_t kMaxDurationMs = 24ull * 60 * 60 * 1000;

// A positive decimal integer, or a non-negative one when `zero` is allowed,
// up to `max`. Nothing when it is anything else.
std::optional<std::uint64_t> parse_count(std::string_view text, std::uint64_t max, bool zero = false) {
    if (text.empty()) return std::nullopt;
    std::uint64_t value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return std::nullopt;
        const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
        if (digit > max || value > (max - digit) / 10) return std::nullopt;
        value = value * 10 + digit;
    }
    if (value == 0 && !zero) return std::nullopt;
    return value;
}

// Splits a number from the unit that follows it.
std::pair<std::string_view, std::string_view> split_unit(std::string_view text) {
    std::size_t digits = 0;
    while (digits < text.size() && text[digits] >= '0' && text[digits] <= '9') ++digits;
    return {text.substr(0, digits), text.substr(digits)};
}

std::optional<std::uint64_t> parse_size(std::string_view text, std::uint64_t max) {
    const auto [number, unit] = split_unit(text);
    unsigned shift = 0;
    if (unit == "KiB") shift = 10;
    else if (unit == "MiB") shift = 20;
    else if (unit == "GiB") shift = 30;
    else if (!unit.empty() && unit != "B") return std::nullopt;
    const auto value = parse_count(number, max >> shift);
    if (!value) return std::nullopt;
    return *value << shift;
}

std::optional<std::chrono::milliseconds> parse_duration(std::string_view text, bool zero) {
    const auto [number, unit] = split_unit(text);
    std::uint64_t scale = 0;
    if (unit == "ms") scale = 1;
    else if (unit == "s") scale = 1000;
    else return std::nullopt;
    const auto value = parse_count(number, kMaxDurationMs / scale, zero);
    if (!value) return std::nullopt;
    return std::chrono::milliseconds(*value * scale);
}

bool parse_listen(std::string_view text, Config &config) {
    std::string address;
    std::string_view port;
    if (!text.empty() && text.front() == '[') {
        const std::size_t close = text.find("]:");
        if (close == std::string_view::npos) return false;
        address = std::string(text.substr(1, close - 1));
        port = text.substr(close + 2);
        in6_addr ip{};
        if (inet_pton(AF_INET6, address.c_str(), &ip) != 1) return false;
    } else {
        const std::size_t colon = text.rfind(':');
        if (colon == std::string_view::npos) return false;
        address = std::string(text.substr(0, colon));
        port = text.substr(colon + 1);
        in_addr ip{};
        if (inet_pton(AF_INET, address.c_str(), &ip) != 1) return false;
    }
    const auto number = parse_count(port, 65535, true);
    if (!number) return false;
    config.address = std::move(address);
    config.port = static_cast<std::uint16_t>(*number);
    return true;
}

struct Setting {
    std::string_view name; // without the prefix
    std::string_view expected;
    std::function<bool(std::string_view, Config &)> apply;
};

template <typename T> std::function<bool(std::string_view, Config &)> count(T Config::*field, std::uint64_t max) {
    return [field, max](std::string_view text, Config &config) {
        const auto value = parse_count(text, max);
        if (value) config.*field = static_cast<T>(*value);
        return value.has_value();
    };
}

template <typename T> std::function<bool(std::string_view, Config &)> size(T Config::*field, std::uint64_t max) {
    return [field, max](std::string_view text, Config &config) {
        const auto value = parse_size(text, max);
        if (value) config.*field = static_cast<T>(*value);
        return value.has_value();
    };
}

std::function<bool(std::string_view, Config &)> duration(std::chrono::milliseconds Config::*field, bool zero) {
    return [field, zero](std::string_view text, Config &config) {
        const auto value = parse_duration(text, zero);
        if (value) config.*field = *value;
        return value.has_value();
    };
}

// A path: not empty, and with no NUL in it.
std::function<bool(std::string_view, Config &)> path(std::string Config::*field) {
    return [field](std::string_view text, Config &config) {
        if (text.empty() || text.find('\0') != std::string_view::npos) return false;
        config.*field = std::string(text);
        return true;
    };
}

bool is_identifier(std::string_view name) {
    if (name.empty() || (name[0] >= '0' && name[0] <= '9')) return false;
    for (const char c : name) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    // Words the template language reads as something other than a name.
    for (const std::string_view word : {"this", "true", "false", "null", "undefined", "else"}) {
        if (name == word) return false;
    }
    return true;
}

// Names separated by commas, each an identifier that is not built in, with
// spaces around them ignored. Empty for none. Duplicates count once.
bool parse_variables(std::string_view text, Config &config) {
    std::vector<std::string> names;
    if (text.find_first_not_of(' ') == std::string_view::npos) {
        config.variables = std::move(names);
        return true;
    }
    while (true) {
        const std::size_t comma = text.find(',');
        std::string_view name = text.substr(0, comma);
        const std::size_t begin = name.find_first_not_of(' ');
        name = begin == std::string_view::npos ? std::string_view()
                                               : name.substr(begin, name.find_last_not_of(' ') - begin + 1);
        if (!is_identifier(name)) return false;
        for (const std::string_view builtin : {"index", "key", "first", "last", "root"}) {
            if (name == builtin) return false;
        }
        if (std::find(names.begin(), names.end(), name) == names.end()) names.emplace_back(name);
        if (comma == std::string_view::npos) break;
        text = text.substr(comma + 1);
    }
    config.variables = std::move(names);
    return true;
}

const std::vector<Setting> &settings() {
    constexpr std::uint64_t kSizeMax = std::numeric_limits<std::size_t>::max();
    constexpr std::uint64_t kHuge = std::uint64_t{1} << 50;
    // The parser handles templates up to 4 GiB.
    constexpr std::uint64_t kTemplateMax = (std::uint64_t{4} << 30) - 1;
    constexpr std::uint64_t kNestingMax = 100000;
    constexpr std::uint64_t kConnectionsMax = std::uint64_t{1} << 24;
    static const std::vector<Setting> all = {
        {"LISTEN", "a numeric address and port, such as 0.0.0.0:3000 or [::]:3000", parse_listen},
        {"TLS_CERT_FILE", "a file", path(&Config::tls_cert_file)},
        {"TLS_KEY_FILE", "a file", path(&Config::tls_key_file)},
        {"AUTH", "none, key or client-cert",
         [](std::string_view text, Config &config) {
             if (text == "none") config.auth = AuthMode::none;
             else if (text == "key") config.auth = AuthMode::key;
             else if (text == "client-cert") config.auth = AuthMode::client_cert;
             else return false;
             return true;
         }},
        {"KEYS_FILE", "a file", path(&Config::keys_file)},
        {"TLS_CLIENT_CA_FILE", "a file", path(&Config::client_ca_file)},
        {"MAX_TEMPLATE_SIZE", "a size under 4 GiB", size(&Config::max_template, std::min(kSizeMax, kTemplateMax))},
        {"MAX_DATA_SIZE", "a size", size(&Config::max_data, std::min(kSizeMax, kHuge))},
        {"MAX_BODY_SIZE", "a size", size(&Config::max_body, std::min(kSizeMax, kHuge))},
        {"MAX_OUTPUT_SIZE", "a size", size(&Config::max_output, std::min(kSizeMax, kHuge))},
        {"MAX_NESTING", "a count up to 100000", count(&Config::max_nesting, kNestingMax)},
        {"MAX_JSON_NESTING", "a count up to 100000", count(&Config::max_json_nesting, kNestingMax)},
        {"MAX_STEPS", "a count", count(&Config::max_steps, kHuge)},
        {"RENDER_TIMEOUT", "a duration such as 100ms or 2s, up to a day", duration(&Config::render_timeout, false)},
        {"RECEIVE_TIMEOUT", "a duration such as 500ms or 30s, up to a day",
         duration(&Config::receive_timeout, false)},
        {"MAX_CONNECTIONS", "a count up to 16777216", count(&Config::max_connections, kConnectionsMax)},
        {"MAX_BUFFERED_BODIES", "a size", size(&Config::max_buffered_bodies, kHuge)},
        {"MAX_BUFFERED_RESPONSES", "a size", size(&Config::max_buffered_responses, kHuge)},
        {"CACHE_MAX_SIZE", "a size", size(&Config::cache_max_bytes, kHuge)},
        {"CACHE_MAX_ENTRIES", "a count", count(&Config::cache_max_entries, std::min(kSizeMax, kHuge))},
        {"SHUTDOWN_GRACE", "a duration such as 0s, 500ms or 10s, up to a day",
         duration(&Config::shutdown_grace, true)},
        {"VARIABLES",
         "names separated by commas, each a letter or _ followed by letters, digits and _, and none of index, key, "
         "first, last, root, this, true, false, null, undefined and else",
         parse_variables},
        {"LOG_REQUESTS", "true or false",
         [](std::string_view text, Config &config) {
             if (text != "true" && text != "false") return false;
             config.log_requests = text == "true";
             return true;
         }},
    };
    return all;
}

} // namespace

Config load_config(const char *const *environment, std::optional<std::size_t> stack_size) {
    Config config;
    std::vector<std::string_view> seen;
    for (const char *const *entry = environment; entry != nullptr && *entry != nullptr; ++entry) {
        const std::string_view variable(*entry);
        if (variable.substr(0, kPrefix.size()) != kPrefix) continue;
        const std::size_t equals = variable.find('=');
        const std::string_view name = variable.substr(0, equals);
        const std::string_view value =
            equals == std::string_view::npos ? std::string_view() : variable.substr(equals + 1);
        // As getenv: the first of duplicates counts.
        bool duplicate = false;
        for (const std::string_view other : seen) duplicate = duplicate || other == name;
        if (duplicate) continue;
        seen.push_back(name);

        const Setting *setting = nullptr;
        for (const Setting &candidate : settings()) {
            if (name.substr(kPrefix.size()) == candidate.name) setting = &candidate;
        }
        // The name is repeated, but never the value. The logger escapes it.
        if (setting == nullptr) throw ConfigError("unknown setting " + std::string(name));
        if (!setting->apply(value, config)) {
            throw ConfigError("invalid " + std::string(name) + ": expected " + std::string(setting->expected));
        }
    }

    if (config.tls_cert_file.empty() != config.tls_key_file.empty()) {
        throw ConfigError(config.tls_cert_file.empty() ? "TEMPLATER_TLS_KEY_FILE needs TEMPLATER_TLS_CERT_FILE"
                                                       : "TEMPLATER_TLS_CERT_FILE needs TEMPLATER_TLS_KEY_FILE");
    }

    switch (config.auth) {
    case AuthMode::none:
        break;
    case AuthMode::key:
        if (!config.tls()) throw ConfigError("TEMPLATER_AUTH=key needs TLS: set TEMPLATER_TLS_CERT_FILE and TEMPLATER_TLS_KEY_FILE");
        if (config.keys_file.empty()) throw ConfigError("TEMPLATER_AUTH=key needs TEMPLATER_KEYS_FILE");
        break;
    case AuthMode::client_cert:
        if (!config.tls()) {
            throw ConfigError(
                "TEMPLATER_AUTH=client-cert needs TLS: set TEMPLATER_TLS_CERT_FILE and TEMPLATER_TLS_KEY_FILE");
        }
        if (config.client_ca_file.empty()) {
            throw ConfigError("TEMPLATER_AUTH=client-cert needs TEMPLATER_TLS_CLIENT_CA_FILE");
        }
        break;
    }
    // A setting that would be ignored is more likely a mistake.
    if (!config.keys_file.empty() && config.auth != AuthMode::key) {
        throw ConfigError("TEMPLATER_KEYS_FILE is only for TEMPLATER_AUTH=key");
    }
    if (!config.client_ca_file.empty() && config.auth != AuthMode::client_cert) {
        throw ConfigError("TEMPLATER_TLS_CLIENT_CA_FILE is only for TEMPLATER_AUTH=client-cert");
    }

    if (stack_size) {
        const std::size_t available = *stack_size > kStackReserve ? *stack_size - kStackReserve : 0;
        const std::size_t deepest = available / Template::stack_per_nesting_level;
        if (config.max_nesting > deepest) {
            throw ConfigError("invalid TEMPLATER_MAX_NESTING: the stack limit of " + std::to_string(*stack_size) +
                              " bytes allows at most " + std::to_string(deepest));
        }
    }
    return config;
}

std::optional<std::size_t> main_stack_size() {
    rlimit limit{};
    // Linux's usual default, when it cannot be read.
    if (getrlimit(RLIMIT_STACK, &limit) != 0) return std::size_t{8} << 20;
    if (limit.rlim_cur == RLIM_INFINITY) return std::nullopt;
    return static_cast<std::size_t>(limit.rlim_cur);
}

std::string endpoint(const std::string &address, int port) {
    const bool ipv6 = address.find(':') != std::string::npos;
    return (ipv6 ? "[" + address + "]" : address) + ":" + std::to_string(port);
}

} // namespace templater
