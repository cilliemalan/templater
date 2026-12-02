#include "templater/server.h"

#include "templater/cache.h"
#include "templater/render_service.h"

#include <App.h>

#include <charconv>
#include <chrono>
#include <memory>
#include <string>

namespace templater {

namespace {

using Clock = std::chrono::steady_clock;
using Response = uWS::HttpResponse<false>;

// A request to /render whose body is arriving.
struct PendingRender {
    Clock::time_point start;
    std::string body;
    std::size_t received = 0; // bytes of body so far
    bool done = false;        // answered: ignore whatever else arrives
};

} // namespace

struct Server::State {
    State(const Config &config, Logger &log)
        : config(config), log(log),
          cache(config.cache_directory, CacheLimits{config.cache_max_bytes, config.cache_max_entries},
                [&log](const std::string &message) { log.warn("cache: " + message); }),
          service(this->config, cache) {}

    // Sends a reply, closing the connection afterwards when `close` is set,
    // and logs it.
    void send(Response *res, const Reply &reply, Clock::time_point start, std::size_t body_bytes, bool close,
              std::string_view allow = {}) {
        res->writeStatus(status_line(reply.status));
        res->writeHeader("Content-Type", reply.content_type);
        if (!reply.hash.empty()) res->writeHeader("Template-Hash", reply.hash);
        if (!allow.empty()) res->writeHeader("Allow", allow);
        if (reply.retry_after != 0) res->writeHeader("Retry-After", static_cast<std::uint64_t>(reply.retry_after));
        res->end(reply.body, close);

        RequestLog entry;
        entry.status = reply.status;
        entry.error = reply.error;
        entry.hash = reply.hash;
        entry.body_bytes = body_bytes;
        entry.template_bytes = reply.template_bytes;
        entry.output_bytes = reply.output_bytes;
        entry.duration = Clock::now() - start;
        // The reply is sent, and `res` may be gone: nothing may throw from here.
        try {
            log.request(entry);
        } catch (...) {
        }
    }

    // Logs a request that the client gave up on before it was answered.
    void aborted(Clock::time_point start, std::size_t body_bytes) noexcept {
        RequestLog entry;
        entry.error = "aborted";
        entry.body_bytes = body_bytes;
        entry.duration = Clock::now() - start;
        try {
            log.request(entry);
        } catch (...) {
        }
    }

    // Runs a handler, failing only this request when it throws: by closing the
    // connection, since a reply may be half written and memory may be short.
    template <typename Handler> static void guard(Response *res, Handler &&handler) noexcept {
        try {
            handler();
        } catch (...) {
            res->close();
        }
    }

    Reply body_too_large() const {
        return error_reply(413, "body_too_large",
                           "the request body is larger than " + std::to_string(config.max_body) + " bytes");
    }

    void render(Response *res, uWS::HttpRequest *req) {
        const auto start = Clock::now();

        // Refuse a body that says it is too large before any of it is read.
        std::size_t expected = 0;
        const std::string_view length = req->getHeader("content-length");
        if (!length.empty()) {
            std::uint64_t value = 0;
            const auto [end, ec] = std::from_chars(length.data(), length.data() + length.size(), value);
            if (ec != std::errc() || end != length.data() + length.size() || value > config.max_body) {
                send(res, body_too_large(), start, 0, true);
                return;
            }
            expected = static_cast<std::size_t>(value);
        }

        auto pending = std::make_shared<PendingRender>();
        pending->start = start;
        pending->body.reserve(expected);
        // The connection closed before the reply: drop the body now, rather
        // than when uWebSockets frees the handlers.
        res->onAborted([this, pending] {
            if (pending->done) return;
            pending->done = true;
            std::string().swap(pending->body);
            aborted(pending->start, pending->received);
        });
        res->onData([this, res, pending](std::string_view chunk, bool last) {
            guard(res, [&] { receive(res, *pending, chunk, last); });
        });
    }

    // Everything runs here, on the event loop's thread: once the body is
    // complete, it is parsed, rendered and answered at once, with no queue.
    void receive(Response *res, PendingRender &pending, std::string_view chunk, bool last) {
        if (pending.done) return;
        // Counted as they arrive, so that chunked bodies are limited too.
        pending.received += chunk.size();
        if (pending.received > config.max_body) {
            pending.done = true;
            std::string().swap(pending.body);
            send(res, body_too_large(), pending.start, pending.received, true);
            return;
        }
        pending.body.append(chunk);
        if (!last) return;
        pending.done = true;
        Reply reply = guarded([&] { return service.render(pending.body); });
        std::string().swap(pending.body);
        send(res, reply, pending.start, pending.received, false);
    }

    Config config;
    Logger &log;
    TemplateCache cache;
    RenderService service;
};

Server::Server(const Config &config, Logger &log) : state_(std::make_unique<State>(config, log)) {}

Server::~Server() = default;

bool Server::run(const std::function<void(int)> &on_listen) {
    State &state = *state_;
    uWS::App app;
    app.post("/render", [&state](auto *res, auto *req) { State::guard(res, [&] { state.render(res, req); }); });
    app.any("/render", [&state](auto *res, auto *) {
        State::guard(res, [&] {
            state.send(res, error_reply(405, "method_not_allowed", "use POST"), Clock::now(), 0, false, "POST");
        });
    });
    // Without a route uWebSockets drops the connection.
    app.any("/*", [&state](auto *res, auto *) {
        State::guard(res, [&] { state.send(res, error_reply(404, "not_found", "no such path"), Clock::now(), 0, false); });
    });

    us_listen_socket_t *listen_socket = nullptr;
    // Exclusive: without it uSockets sets SO_REUSEPORT, and a second process
    // would share the port instead of failing to bind.
    app.listen(state.config.address, state.config.port, LIBUS_LISTEN_EXCLUSIVE_PORT,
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
