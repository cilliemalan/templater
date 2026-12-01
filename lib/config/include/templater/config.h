#pragma once

#include <cstdint>
#include <string>

namespace templater {

// Every setting of the service, initialised to its default.
struct Config {
    std::string address = "0.0.0.0";
    std::uint16_t port = 3000; // 0 picks a free port
};

// "address:port", for messages. An IPv6 address is bracketed.
std::string endpoint(const std::string &address, int port);

} // namespace templater
