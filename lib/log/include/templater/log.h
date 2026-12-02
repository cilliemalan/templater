#pragma once

#include <chrono>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

namespace templater {

// What one request line records. Never template text, data, output or keys.
struct RequestLog {
    int status = 0;
    std::string_view error; // the error code, or empty on success
    std::string_view hash;  // logged only when it is a valid template hash
    std::size_t body_bytes = 0;
    std::size_t template_bytes = 0;
    std::size_t output_bytes = 0;
    std::chrono::steady_clock::duration duration{};
};

// Plain text log lines, each starting with the date and time in ISO 8601 UTC
// and a level, such as:
//
//   2026-12-02T10:11:12.345Z INFO listening on 0.0.0.0:3000
//
// Every message is escaped (see escape_for_log), so that nothing untrusted
// within it can forge a line or control a terminal. Single-threaded.
class Logger {
public:
    using Clock = std::function<std::chrono::system_clock::time_point()>;
    // Receives each complete line, ending with a newline.
    using Sink = std::function<void(std::string_view)>;

    // Writes to stdout, flushing every line.
    Logger();
    Logger(Sink sink, Clock clock);

    void info(std::string_view message) { write("INFO", message); }
    void warn(std::string_view message) { write("WARN", message); }
    void error(std::string_view message) { write("ERROR", message); }

    // One line per request, unless request lines are turned off.
    void request(const RequestLog &request);
    void log_requests(bool on) { requests_ = on; }

private:
    void write(std::string_view level, std::string_view message);

    Sink sink_;
    Clock clock_;
    bool requests_ = true;
};

// The text with every backslash doubled, and each byte of control characters
// (C0, DEL, C1, U+2028 and U+2029) and of invalid UTF-8 written as \xNN.
std::string escape_for_log(std::string_view text);

// As 2026-12-02T10:11:12.345Z.
std::string format_log_time(std::chrono::system_clock::time_point time);

} // namespace templater
