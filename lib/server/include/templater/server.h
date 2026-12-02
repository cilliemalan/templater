#pragma once

#include "templater/config.h"
#include "templater/log.h"

#include <atomic>
#include <functional>
#include <memory>

namespace templater {

// The HTTP server, over TLS 1.2 or 1.3 when a certificate is configured:
//
//   POST /render   renders a template (see RenderService), once authorized
//                  by the configured mode: 401 otherwise, decided before the
//                  body is read, and the connection is closed
//   /render        405 for any other method
//   GET /healthz   200 "ok" while the event loop runs, for probes
//   GET /metrics   counters and gauges in the Prometheus text format
//   /healthz, /metrics  405 for any other method
//
// The probes are open in every auth mode, need neither a key nor a client
// certificate, and are not logged. They are answered on the same event loop as
// renders, so a render in progress delays them by up to the render timeout.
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
    // Loads the keys file or checks the client CA file, as the auth mode
    // needs, checks the TLS certificate and key when TLS is configured, and
    // opens the template cache in the configured directory. Throws AuthError
    // when the keys or CA cannot be used, or when auth is configured without
    // TLS; TlsError when the certificate or key cannot be used; and
    // std::system_error when the cache cannot be opened, as when another
    // process holds it.
    Server(const Config &config, Logger &log);
    ~Server();

    Server(const Server &) = delete;
    Server &operator=(const Server &) = delete;

    // Listens on the configured address and port, and runs the event loop on
    // the calling thread until the server has stopped. `on_listen` is called
    // once with the bound port, or 0 when listening failed. Returns false when
    // listening failed.
    //
    // `shutdown_requests`, when given, is polled from the event loop every
    // few tens of milliseconds: once it returns 1 the server shuts down as
    // stop() does, and at 2 or more it stops at once as stop_now() does.
    bool run(const std::function<void(int)> &on_listen, std::function<int()> shutdown_requests = {});

    // Shuts a running server down gracefully: it stops accepting connections
    // and closes the idle ones at once. Requests whose bodies are arriving,
    // and replies still being sent, have the shutdown grace period to finish;
    // each of their connections closes after its reply. When the period is
    // over, whatever is left is closed. May be called from another thread,
    // once on_listen has been called and before run() returns.
    void stop();

    // Stops a running server at once, closing every connection. May be called
    // as stop() may, including during a graceful shutdown.
    void stop_now();

private:
    struct State;
    std::unique_ptr<State> state_;
    std::atomic<void *> loop_{nullptr};
};

} // namespace templater
