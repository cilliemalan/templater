#pragma once

#include "templater/config.h"
#include "templater/log.h"

#include <atomic>
#include <functional>
#include <memory>

namespace templater {

// The HTTP server:
//
//   POST /render   renders a template (see RenderService)
//   /render        405 for any other method
//   anything else  404
//
// One request at a time per connection: uWebSockets closes a connection that
// sends a request while the previous reply is still being sent. A body that
// does not arrive in full within the receive timeout is answered 408 and the
// connection is closed. A body over the limit is refused as
// early as possible, by its Content-Length when it has one, and the connection
// is closed.
//
// Connections over the cap are closed on accept. Request bodies being received
// and replies that clients have not taken yet are counted against their caps,
// from the moment they are held until they are freed, on every path; over
// either cap, requests are answered 503 overloaded.
class Server {
public:
    // Opens the template cache in the configured directory. Throws
    // std::system_error when it cannot, as when another process holds it.
    Server(const Config &config, Logger &log);
    ~Server();

    Server(const Server &) = delete;
    Server &operator=(const Server &) = delete;

    // Listens on the configured address and port, and runs the event loop on
    // the calling thread until stop() is called. `on_listen` is called once with
    // the bound port, or 0 when listening failed. Returns false when
    // listening failed.
    bool run(const std::function<void(int)> &on_listen);

    // Stops a running server, closing every connection. May be called from
    // another thread, once on_listen has been called and before run() returns.
    void stop();

private:
    struct State;
    std::unique_ptr<State> state_;
    std::atomic<void *> loop_{nullptr};
    std::function<void()> close_;
};

} // namespace templater
