#include "templater/server.h"

#include <iostream>

int main() {
    constexpr int kPort = 3000;

    templater::Server server;
    const bool listening = server.run(kPort, [](int port) {
        if (port != 0) {
            std::cout << "Listening on port " << port << std::endl;
        } else {
            std::cerr << "Failed to listen on port " << kPort << std::endl;
        }
    });
    return listening ? 0 : 1;
}
