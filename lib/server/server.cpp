#include "templater/server.h"

#include "templater/cache.h"
#include "templater/render_service.h"

#include <App.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <list>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

namespace templater {

namespace {

using Clock = std::chrono::steady_clock;
using Response = uWS::HttpResponse<false>;

// How often the event loop checks for shutdown signals and, while shutting
// down, for connections that have gone idle.
constexpr int tick_interval_ms = 50;

// Exposes the bytes a response's socket still holds in user space, which
// uWebSockets keeps protected.
struct Backpressure : uWS::AsyncSocket<false> {
    static unsigned int of(Response *res) {
        return static_cast<Backpressure *>(static_cast<uWS::AsyncSocket<false> *>(res))->getBufferedAmount();
    }
};

// Bytes held against one of the totals, the buffered request bodies or the
// buffered responses. Released when destroyed, so no path can leak it.
class Reservation {
public:
    explicit Reservation(std::uint64_t &total) : total_(&total) {}
    ~Reservation() { release(); }
    Reservation(const Reservation &) = delete;
    Reservation &operator=(const Reservation &) = delete;

    std::uint64_t amount() const { return amount_; }

    // Grows the reservation to `amount`, unless that would take the total over
    // `cap`. Shrinking always succeeds.
    bool resize(std::uint64_t amount, std::uint64_t cap) {
        if (amount > amount_ && amount - amount_ > cap - std::min(cap, *total_)) return false;
        set(amount);
        return true;
    }

    // Sets the reservation to `amount` whatever the cap: for bytes already held.
    void set(std::uint64_t amount) {
        *total_ = *total_ - amount_ + amount;
        amount_ = amount;
    }

    void release() { set(0); }

private:
    std::uint64_t *total_;
    std::uint64_t amount_ = 0;
};

struct PendingRender;

// The requests whose bodies are arriving, oldest first, and so in the order of
// their receive deadlines.
using Receiving = std::list<PendingRender *>;

// A request to /render whose body is arriving.
struct PendingRender {
    PendingRender(std::uint64_t &buffered_bodies, Receiving &receiving, Response *res)
        : res(res), reservation(buffered_bodies), receiving(&receiving),
          entry(receiving.insert(receiving.end(), this)) {}
    ~PendingRender() { finish(); }
    PendingRender(const PendingRender &) = delete;
    PendingRender &operator=(const PendingRender &) = delete;

    // Leaves the requests being received, if it has not already.
    void finish() {
        if (receiving == nullptr) return;
        receiving->erase(entry);
        receiving = nullptr;
    }

    Response *res; // valid while receiving
    Clock::time_point start;
    std::string body;
    std::size_t received = 0; // bytes of body so far
    bool done = false;        // answered: ignore whatever else arrives
    Reservation reservation;  // against the buffered bodies, covering body's capacity
    Receiving *receiving;     // while the body is arriving
    Receiving::iterator entry;
};

// A reply's body that the client has not taken yet.
struct PendingReply {
    explicit PendingReply(std::uint64_t &buffered_responses) : reservation(buffered_responses) {}

    std::string body;
    bool close = false;
    Reservation reservation; // against the buffered responses: the bytes still unsent
};

} // namespace

struct Server::State {
    State(const Config &config, Logger &log)
        : config(config), log(log),
          cache(config.cache_directory, CacheLimits{config.cache_max_bytes, config.cache_max_entries},
                [&log](const std::string &message) { log.warn("cache: " + message); }),
          service(this->config, cache) {}

    // Sends a reply, closing the connection afterwards when `close` is set,
    // and logs it. What the client does not take at once is held, and counted
    // against the buffered responses, until it does or the connection closes.
    void send(Response *res, Reply reply, Clock::time_point start, std::size_t body_bytes, bool close,
              std::string_view allow = {}) {
        RequestLog entry;
        entry.status = reply.status;
        entry.error = reply.error;
        entry.hash = reply.hash;
        entry.body_bytes = body_bytes;
        entry.template_bytes = reply.template_bytes;
        entry.output_bytes = reply.output_bytes;

        res->writeStatus(status_line(reply.status));
        res->writeHeader("Content-Type", reply.content_type);
        if (!reply.hash.empty()) res->writeHeader("Template-Hash", reply.hash);
        if (!allow.empty()) res->writeHeader("Allow", allow);
        if (reply.retry_after != 0) res->writeHeader("Retry-After", static_cast<std::uint64_t>(reply.retry_after));

        auto pending = std::make_shared<PendingReply>(buffered_responses);
        pending->body = std::move(reply.body);
        // While shutting down, each connection ends with its reply.
        pending->close = close || draining;
        if (!write(res, *pending)) {
            replying.insert(res);
            res->onWritable([this, res, pending](std::uintmax_t) { return write(res, *pending); });
            res->onAborted([this, res, pending] {
                replying.erase(res);
                pending->reservation.release();
                std::string().swap(pending->body);
            });
        }

        entry.duration = Clock::now() - start;
        // The reply is under way, and `res` may be gone: nothing may throw from here.
        try {
            log.request(entry);
        } catch (...) {
        }
    }

    // Writes as much of a reply's body as the socket takes. Returns true once
    // the whole reply is sent.
    bool write(Response *res, PendingReply &pending) {
        const std::uintmax_t offset = res->getWriteOffset();
        const std::string_view rest = std::string_view(pending.body).substr(static_cast<std::size_t>(offset));
        const auto [ok, done] = res->tryEnd(rest, pending.body.size(), pending.close);
        if (done) {
            replying.erase(res);
            pending.reservation.release();
            std::string().swap(pending.body);
            return true;
        }
        pending.reservation.set(pending.body.size() - res->getWriteOffset());
        return ok;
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

    // Too many bytes are buffered already, in request bodies or in responses.
    static Reply overloaded(std::string_view what) {
        Reply reply = error_reply(503, "overloaded", std::string("too many ") + std::string(what) +
                                                         " are buffered: try again later");
        reply.retry_after = 1;
        return reply;
    }

    bool responses_full() const { return buffered_responses >= config.max_buffered_responses; }

    // Counts a connection opening (+1) or closing (-1), and closes one that
    // would go over the cap.
    void connection(Response *res, int change) {
        if (change < 0) {
            --connections;
            open.erase(res);
            replying.erase(res);
            if (draining && open.empty()) finish();
            return;
        }
        ++connections;
        open.insert(res);
        if (connections <= config.max_connections) {
            refusing = false;
            return;
        }
        if (!refusing) {
            refusing = true;
            try {
                log.warn("refusing connections: " + std::to_string(config.max_connections) + " are open");
            } catch (...) {
            }
        }
        res->close(); // counted out again as it closes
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

        // Nothing is read while the replies to slow clients fill their cap.
        if (responses_full()) {
            send(res, overloaded("responses"), start, 0, true);
            return;
        }
        auto pending = std::make_shared<PendingRender>(buffered_bodies, receiving, res);
        pending->start = start;
        if (!pending->reservation.resize(expected, config.max_buffered_bodies)) {
            send(res, overloaded("request bodies"), start, 0, true);
            return;
        }
        pending->body.reserve(expected);
        // The connection closed before the reply: drop the body now, rather
        // than when uWebSockets frees the handlers.
        res->onAborted([this, pending] {
            if (pending->done) return;
            drop(*pending);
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
            drop(pending);
            send(res, body_too_large(), pending.start, pending.received, true);
            return;
        }
        // A body without a Content-Length, or longer than it said, grows its
        // reservation as it arrives: geometrically, unless only the exact
        // size still fits.
        if (pending.received > pending.reservation.amount()) {
            const std::uint64_t doubled = std::min<std::uint64_t>(2 * pending.reservation.amount(), config.max_body);
            const std::uint64_t cap = config.max_buffered_bodies;
            if (!pending.reservation.resize(std::max<std::uint64_t>(pending.received, doubled), cap) &&
                !pending.reservation.resize(pending.received, cap)) {
                drop(pending);
                send(res, overloaded("request bodies"), pending.start, pending.received, true);
                return;
            }
            pending.body.reserve(static_cast<std::size_t>(pending.reservation.amount()));
        }
        pending.body.append(chunk);
        if (!last) return;
        Reply reply = responses_full() ? overloaded("responses")
                                       : guarded([&] { return service.render(pending.body); });
        drop(pending);
        send(res, std::move(reply), pending.start, pending.received, false);
    }

    // Answers 408 to the requests whose bodies have taken longer than the
    // receive timeout to arrive, and closes their connections. Called by a
    // timer on the event loop.
    void expire() noexcept {
        const auto now = Clock::now();
        while (!receiving.empty() && now - receiving.front()->start >= config.receive_timeout) {
            PendingRender &pending = *receiving.front();
            Response *res = pending.res;
            drop(pending);
            guard(res, [&] {
                res->cork([&] {
                    send(res,
                         error_reply(408, "request_timeout",
                                     "the request took longer than " +
                                         std::to_string(config.receive_timeout.count()) + " ms to arrive"),
                         pending.start, pending.received, true);
                });
            });
        }
    }

    // How often expire() runs: often enough to answer within a tenth of the
    // receive timeout, or a second.
    int expire_interval_ms() const {
        const auto tenth = config.receive_timeout.count() / 10;
        return static_cast<int>(std::clamp<decltype(tenth)>(tenth, 10, 1000));
    }

    // Starts a graceful shutdown, unless one has started already: stops
    // accepting connections, closes the idle ones, and lets the requests in
    // progress finish within the grace period, closing each connection after
    // its reply.
    void begin_shutdown() noexcept {
        if (draining || closing) return;
        draining = true;
        drain_deadline = Clock::now() + config.shutdown_grace;
        if (listen_socket != nullptr) {
            us_listen_socket_close(0, listen_socket);
            listen_socket = nullptr;
        }
        close_idle();
        try {
            log.info("shutting down: " + std::to_string(open.size()) + " connections busy, waiting up to " +
                     std::to_string(config.shutdown_grace.count()) + " ms for them");
        } catch (...) {
        }
        if (open.empty() || config.shutdown_grace.count() == 0) finish();
    }

    // Stops at once, closing every connection, whatever it is doing.
    void stop_now(std::string_view why) noexcept {
        if (closing) return;
        try {
            log.warn("stopping at once (" + std::string(why) + "): closing " + std::to_string(open.size()) +
                     " connections");
        } catch (...) {
        }
        finish();
    }

    // Whether a connection has nothing in progress: no request body arriving,
    // and no reply or part of one still waiting to be sent.
    bool idle(Response *res) const {
        if (replying.count(res) != 0 || Backpressure::of(res) != 0) return false;
        return std::none_of(receiving.begin(), receiving.end(),
                            [res](const PendingRender *pending) { return pending->res == res; });
    }

    // Closes the connections that have nothing in progress. A connection
    // whose request has only partly arrived, before its body, counts as idle.
    void close_idle() noexcept {
        std::vector<Response *> idle_ones;
        try {
            for (Response *res : open) {
                if (idle(res)) idle_ones.push_back(res);
            }
        } catch (...) {
        }
        for (Response *res : idle_ones) res->close(); // each leaves `open` as it closes
    }

    // Checks for shutdown signals and, while shutting down, closes the
    // connections that have gone idle and ends the grace period. Called by a
    // timer on the event loop.
    void tick() noexcept {
        if (closing) return;
        if (shutdown_requests) {
            const int requests = shutdown_requests();
            if (requests >= 2) {
                stop_now("a second signal");
                return;
            }
            if (requests == 1) begin_shutdown();
        }
        if (!draining || closing) return;
        close_idle();
        if (open.empty()) {
            finish();
        } else if (Clock::now() >= drain_deadline) {
            try {
                log.warn("shutdown grace period over: closing " + std::to_string(open.size()) +
                         " connections still busy");
            } catch (...) {
            }
            finish();
        }
    }

    // Closes the timers and every remaining socket, which lets the event loop
    // return. Deferred, so that nothing is closed under a callback using it.
    void finish() noexcept {
        if (closing) return;
        closing = true;
        try {
            uWS::Loop::get()->defer([this] { close_all(); });
        } catch (...) {
            close_all();
        }
    }

    // Frees a request's body, which is answered or given up on.
    static void drop(PendingRender &pending) {
        pending.finish();
        pending.done = true;
        std::string().swap(pending.body);
        pending.reservation.release();
    }

    Config config;
    Logger &log;
    TemplateCache cache;
    RenderService service;

    std::size_t connections = 0;
    bool refusing = false; // over the connection cap since the last warning
    std::uint64_t buffered_bodies = 0;
    std::uint64_t buffered_responses = 0;
    Receiving receiving;

    std::unordered_set<Response *> open;     // every connection
    std::unordered_set<Response *> replying; // with a reply not yet handed to the socket in full
    std::function<int()> shutdown_requests;  // polled: 1 shuts down gracefully, 2 at once
    us_listen_socket_t *listen_socket = nullptr;
    std::function<void()> close_all; // closes the timers and every socket
    bool draining = false;           // shutting down gracefully
    bool closing = false;            // closing everything
    Clock::time_point drain_deadline;
};

Server::Server(const Config &config, Logger &log) : state_(std::make_unique<State>(config, log)) {}

Server::~Server() = default;

bool Server::run(const std::function<void(int)> &on_listen, std::function<int()> shutdown_requests) {
    State &state = *state_;
    state.shutdown_requests = std::move(shutdown_requests);
    uWS::App app;
    app.filter([&state](auto *res, int change) { state.connection(res, change); });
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

    // Answers requests whose bodies arrive too slowly. uWebSockets' own idle
    // timeout is reset as body bytes arrive, so it does not bound the total.
    us_timer_t *timer = us_create_timer(reinterpret_cast<us_loop_t *>(uWS::Loop::get()), 0, sizeof(State *));
    *static_cast<State **>(us_timer_ext(timer)) = &state;
    const int interval = state.expire_interval_ms();
    us_timer_set(
        timer, [](us_timer_t *t) { (*static_cast<State **>(us_timer_ext(t)))->expire(); }, interval, interval);

    // Checks for signals, and drives a graceful shutdown.
    us_timer_t *ticker = us_create_timer(reinterpret_cast<us_loop_t *>(uWS::Loop::get()), 0, sizeof(State *));
    *static_cast<State **>(us_timer_ext(ticker)) = &state;
    us_timer_set(
        ticker, [](us_timer_t *t) { (*static_cast<State **>(us_timer_ext(t)))->tick(); }, tick_interval_ms,
        tick_interval_ms);

    state.listen_socket = listen_socket;
    state.close_all = [&app, timer, ticker] {
        us_timer_close(timer);
        us_timer_close(ticker);
        app.close();
    };
    loop_.store(uWS::Loop::get());
    on_listen(us_socket_local_port(0, reinterpret_cast<us_socket_t *>(listen_socket)));
    app.run();
    loop_.store(nullptr);
    state.close_all = nullptr;
    state.listen_socket = nullptr;
    return true;
}

void Server::stop() {
    if (auto *loop = static_cast<uWS::Loop *>(loop_.load())) {
        loop->defer([this] { state_->begin_shutdown(); });
    }
}

void Server::stop_now() {
    if (auto *loop = static_cast<uWS::Loop *>(loop_.load())) {
        loop->defer([this] { state_->stop_now("asked to"); });
    }
}

} // namespace templater
