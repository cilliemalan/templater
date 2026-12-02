#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace templater {

// How /render authenticates clients. Both modes other than none need TLS.
enum class AuthMode {
    none,        // anyone who can connect
    key,         // Authorization: Bearer <key>, with a key from the keys file
    client_cert, // a TLS client certificate signed by the configured CA
};

// Every setting of the service, initialised to its default. load_config()
// documents the environment variable of each.
struct Config {
    std::string address = "0.0.0.0"; // numeric only
    std::uint16_t port = 3000;        // 0 picks a free port

    // TLS, when both are set: PEM files of the certificate chain (the
    // server's certificate first) and its unencrypted private key.
    std::string tls_cert_file;
    std::string tls_key_file;
    bool tls() const { return !tls_cert_file.empty(); }

    // Who may render. Health and metrics stay open in every mode.
    AuthMode auth = AuthMode::none;
    std::string keys_file;      // key mode: bearer keys, one per line
    std::string client_ca_file; // client-cert mode: PEM certificates of the CAs to trust

    std::size_t max_template = std::size_t{1} << 20; // bytes, UTF-8 as decoded
    std::size_t max_data = std::size_t{100} << 10;   // bytes of JSON as sent
    std::size_t max_body = std::size_t{8} << 20;
    std::size_t max_output = std::size_t{10} << 20;
    std::size_t max_nesting = 64;      // blocks and subexpressions, counted together
    std::size_t max_json_nesting = 64; // arrays and objects in the request body, the body included
    std::uint64_t max_steps = 1'000'000;
    std::chrono::milliseconds render_timeout{100}; // parse and render

    std::chrono::milliseconds receive_timeout{30000}; // a request's body, from its headers

    std::size_t max_connections = 1024;
    std::uint64_t max_buffered_bodies = std::uint64_t{256} << 20;    // total
    std::uint64_t max_buffered_responses = std::uint64_t{256} << 20; // total

    std::uint64_t cache_max_bytes = std::uint64_t{256} << 20; // memory, as the cache counts it
    std::size_t cache_max_entries = 100000;

    // The names of the @ variables that a request may supply, without the @.
    std::vector<std::string> variables;

    std::chrono::milliseconds shutdown_grace{10000};
    bool log_requests = true;
};

// A setting that is unknown or invalid. The message names the variable, and
// never repeats its value.
class ConfigError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Stack the main thread needs besides template nesting: the event loop, TLS,
// the request handling and the engine's own frames.
constexpr std::size_t kStackReserve = std::size_t{256} << 10;

// Reads the settings from `environment` (as `environ`: NAME=value strings,
// ending with a null pointer). Only variables starting with TEMPLATER_ are
// read, and an unknown one is an error. Throws ConfigError.
//
//   TEMPLATER_LISTEN                  address:port, numeric; IPv6 as [::1]:3000
//   TEMPLATER_TLS_CERT_FILE           PEM certificate chain; needs the key file
//   TEMPLATER_TLS_KEY_FILE            PEM private key, unencrypted; needs the certificate file
//   TEMPLATER_AUTH                    none (the default), key or client-cert; key and client-cert need TLS
//   TEMPLATER_KEYS_FILE               bearer keys, one per line; key mode only, and needed by it
//   TEMPLATER_TLS_CLIENT_CA_FILE      PEM CA certificates; client-cert mode only, and needed by it
//   TEMPLATER_MAX_TEMPLATE_SIZE       size
//   TEMPLATER_MAX_DATA_SIZE           size
//   TEMPLATER_MAX_BODY_SIZE           size
//   TEMPLATER_MAX_OUTPUT_SIZE         size
//   TEMPLATER_MAX_NESTING             count
//   TEMPLATER_MAX_JSON_NESTING        count
//   TEMPLATER_MAX_STEPS               count
//   TEMPLATER_RENDER_TIMEOUT          duration
//   TEMPLATER_RECEIVE_TIMEOUT         duration
//   TEMPLATER_MAX_CONNECTIONS         count
//   TEMPLATER_MAX_BUFFERED_BODIES     size
//   TEMPLATER_MAX_BUFFERED_RESPONSES  size
//   TEMPLATER_CACHE_MAX_SIZE          size
//   TEMPLATER_CACHE_MAX_ENTRIES       count
//   TEMPLATER_SHUTDOWN_GRACE          duration, may be 0
//   TEMPLATER_VARIABLES               names of @ variables, separated by commas; none by default
//   TEMPLATER_LOG_REQUESTS            true or false
//
// A count is a positive decimal integer. A size is a count, optionally followed
// by B, KiB, MiB or GiB. A duration is a count followed by ms or s.
//
// `stack_size` is the main thread's stack limit, or nothing when unlimited.
// Template nesting deep enough to overflow it is an error.
Config load_config(const char *const *environment, std::optional<std::size_t> stack_size);

// The main thread's stack limit (RLIMIT_STACK), or nothing when unlimited.
std::optional<std::size_t> main_stack_size();

// "address:port", for messages. An IPv6 address is bracketed.
std::string endpoint(const std::string &address, int port);

} // namespace templater
