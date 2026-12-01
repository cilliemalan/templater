#pragma once

#include "templater/config.h"

#include <atomic>
#include <functional>

namespace templater {

// The HTTP server. Answers GET / with "Hello, world!".
class Server {
public:
    // Listens on the configured address and port, and runs the event loop on
    // the calling thread until stop() is called. `on_listen` is called once with
    // the bound port, or 0 when listening failed. Returns false when
    // listening failed.
    bool run(const Config &config, const std::function<void(int)> &on_listen);

    // Stops a running server, closing every connection. May be called from
    // another thread, once on_listen has been called and before run() returns.
    void stop();

private:
    std::atomic<void *> loop_{nullptr};
    std::function<void()> close_;
};

} // namespace templater
