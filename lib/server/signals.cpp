#include "templater/signals.h"

#include <atomic>
#include <csignal>
#include <system_error>

#include <cerrno>
#include <signal.h>

namespace templater {

namespace {

// Lock-free, and so safe to touch from a signal handler.
std::atomic<int> requests{0};
static_assert(std::atomic<int>::is_always_lock_free);

extern "C" void count_request(int) { requests.fetch_add(1, std::memory_order_relaxed); }

} // namespace

void install_shutdown_handlers() {
    requests.store(0, std::memory_order_relaxed);
    struct sigaction action {};
    action.sa_handler = count_request;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_RESTART;
    for (const int signal : {SIGTERM, SIGINT}) {
        if (sigaction(signal, &action, nullptr) != 0) throw std::system_error(errno, std::generic_category(), "sigaction");
    }
}

int shutdown_requests() noexcept { return requests.load(std::memory_order_relaxed); }

} // namespace templater
