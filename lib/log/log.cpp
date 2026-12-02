#include "templater/log.h"

#include <cstdint>
#include <cstdio>
#include <ctime>

namespace templater {

namespace {

// The length of the valid UTF-8 sequence at the start of `text`, and its code
// point, or a length of 0 when it is invalid.
std::size_t decode(std::string_view text, std::uint32_t &code_point) {
    const auto byte = [&text](std::size_t i) { return static_cast<unsigned char>(text[i]); };
    const unsigned char lead = byte(0);
    std::size_t length = 0;
    std::uint32_t min = 0;
    if (lead < 0x80) {
        code_point = lead;
        return 1;
    } else if (lead >= 0xC2 && lead <= 0xDF) {
        length = 2, code_point = lead & 0x1F, min = 0x80;
    } else if (lead >= 0xE0 && lead <= 0xEF) {
        length = 3, code_point = lead & 0x0F, min = 0x800;
    } else if (lead >= 0xF0 && lead <= 0xF4) {
        length = 4, code_point = lead & 0x07, min = 0x10000;
    } else {
        return 0;
    }
    if (text.size() < length) return 0;
    for (std::size_t i = 1; i < length; ++i) {
        if ((byte(i) & 0xC0) != 0x80) return 0;
        code_point = (code_point << 6) | (byte(i) & 0x3F);
    }
    if (code_point < min || code_point > 0x10FFFF || (code_point >= 0xD800 && code_point <= 0xDFFF)) return 0;
    return length;
}

void append_escaped(std::string &out, std::string_view bytes) {
    static constexpr char hex[] = "0123456789abcdef";
    for (const char c : bytes) {
        const auto byte = static_cast<unsigned char>(c);
        out += "\\x";
        out += hex[byte >> 4];
        out += hex[byte & 0xF];
    }
}

} // namespace

std::string escape_for_log(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    while (!text.empty()) {
        std::uint32_t code_point = 0;
        const std::size_t length = decode(text, code_point);
        if (length == 0) {
            append_escaped(out, text.substr(0, 1));
            text.remove_prefix(1);
            continue;
        }
        const std::string_view sequence = text.substr(0, length);
        if (code_point == '\\') {
            out += "\\\\";
        } else if (code_point < 0x20 || (code_point >= 0x7F && code_point <= 0x9F) || code_point == 0x2028 ||
                   code_point == 0x2029) {
            append_escaped(out, sequence);
        } else {
            out += sequence;
        }
        text.remove_prefix(length);
    }
    return out;
}

std::string format_log_time(std::chrono::system_clock::time_point time) {
    using namespace std::chrono;
    const auto since_epoch = duration_cast<milliseconds>(time.time_since_epoch());
    auto seconds = since_epoch.count() / 1000;
    auto millis = since_epoch.count() % 1000;
    if (millis < 0) millis += 1000, --seconds;
    const std::time_t whole = static_cast<std::time_t>(seconds);
    std::tm utc{};
    gmtime_r(&whole, &utc);
    char buffer[64];
    std::snprintf(buffer, sizeof buffer, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", utc.tm_year + 1900, utc.tm_mon + 1,
                  utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec, static_cast<int>(millis));
    return buffer;
}

Logger::Logger()
    : Logger(
          [](std::string_view line) {
              std::fwrite(line.data(), 1, line.size(), stdout);
              std::fflush(stdout);
          },
          [] { return std::chrono::system_clock::now(); }) {}

Logger::Logger(Sink sink, Clock clock) : sink_(std::move(sink)), clock_(std::move(clock)) {}

void Logger::write(std::string_view level, std::string_view message) {
    std::string line = format_log_time(clock_());
    line += ' ';
    line += level;
    line += ' ';
    line += escape_for_log(message);
    line += '\n';
    sink_(line);
}

void Logger::request(const RequestLog &request) {
    if (!requests_) return;
    bool hash = request.hash.size() == 64;
    for (const char c : request.hash) hash = hash && ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
    const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(request.duration).count();
    char duration[32];
    std::snprintf(duration, sizeof duration, "%lld.%03lld", static_cast<long long>(micros / 1000),
                  static_cast<long long>(micros % 1000));
    std::string message = "request status=" + std::to_string(request.status);
    message += " error=" + (request.error.empty() ? std::string("-") : std::string(request.error));
    message += " hash=" + (hash ? std::string(request.hash) : std::string("-"));
    message += " body=" + std::to_string(request.body_bytes);
    message += " template=" + std::to_string(request.template_bytes);
    message += " output=" + std::to_string(request.output_bytes);
    message += " ms=" + std::string(duration);
    write("INFO", message);
}

} // namespace templater
