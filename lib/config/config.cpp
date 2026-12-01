#include "templater/config.h"

namespace templater {

std::string endpoint(const std::string &address, int port) {
    const bool ipv6 = address.find(':') != std::string::npos;
    return (ipv6 ? "[" + address + "]" : address) + ":" + std::to_string(port);
}

} // namespace templater
