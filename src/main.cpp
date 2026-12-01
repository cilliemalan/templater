#include "templater/config.h"
#include "templater/server.h"

#include <iostream>

int main() {
    const templater::Config config;
    templater::Server server;
    const bool listening = server.run(config, [&config](int port) {
        if (port != 0) {
            std::cout << "Listening on " << templater::endpoint(config.address, port) << std::endl;
        } else {
            std::cerr << "Failed to listen on " << templater::endpoint(config.address, config.port) << std::endl;
        }
    });
    return listening ? 0 : 1;
}
