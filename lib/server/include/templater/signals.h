#pragma once

namespace templater {

// SIGTERM and SIGINT ask the server to shut down. Handlers are installed
// explicitly because, as PID 1 in a container, the default actions do not
// apply. They only count the signal: the event loop polls the count with a
// timer, since nothing that takes a lock, such as Loop::defer, is safe in a
// signal handler.
void install_shutdown_handlers();

// How many shutdown signals have arrived since the handlers were installed.
int shutdown_requests() noexcept;

} // namespace templater
