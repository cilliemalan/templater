#include "templater/server.h"

#include <App.h>

namespace templater {

bool Server::run(const Config &config, const std::function<void(int)> &on_listen) {
    uWS::App app;
    app.get("/", [](auto *res, auto *) {
        res->writeHeader("Content-Type", "text/plain; charset=utf-8")->end("Hello, world!\n");
    });

    us_listen_socket_t *listen_socket = nullptr;
    // Exclusive: without it uSockets sets SO_REUSEPORT, and a second process
    // would share the port instead of failing to bind.
    app.listen(config.address, config.port, LIBUS_LISTEN_EXCLUSIVE_PORT,
               [&listen_socket](us_listen_socket_t *socket) { listen_socket = socket; });
    if (listen_socket == nullptr) {
        on_listen(0);
        return false;
    }

    close_ = [&app] { app.close(); };
    loop_.store(uWS::Loop::get());
    on_listen(us_socket_local_port(0, reinterpret_cast<us_socket_t *>(listen_socket)));
    app.run();
    loop_.store(nullptr);
    close_ = nullptr;
    return true;
}

void Server::stop() {
    if (auto *loop = static_cast<uWS::Loop *>(loop_.load())) {
        loop->defer([this] { close_(); });
    }
}

} // namespace templater
