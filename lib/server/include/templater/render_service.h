#pragma once

#include "templater/config.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace templater {

class TemplateCache;

// What to answer to one request.
struct Reply {
    int status = 200;
    std::string_view content_type; // of `body`
    std::string body;              // the output, or the error as JSON
    std::string_view error;        // the error code, or empty on success
    std::string hash;              // the template hash, when known; sent as Template-Hash
    std::size_t template_bytes = 0;
    std::size_t output_bytes = 0;
};

// A reply carrying the error {"error": code, "message": message}, with the line
// and column when there is a position.
struct ErrorPosition {
    std::size_t line;
    std::size_t column;
};
Reply error_reply(int status, std::string_view code, std::string_view message,
                  std::optional<ErrorPosition> position = std::nullopt);

// The HTTP reason phrase of a status that we send, such as "404 Not Found".
std::string_view status_line(int status);

// Answers POST /render, given its whole body: the JSON envelope with exactly
// one of `hash` or `template`, and optionally `format` and `data`. No I/O
// besides the cache's. Single-threaded.
class RenderService {
public:
    RenderService(const Config &config, TemplateCache &cache) : config_(config), cache_(cache) {}

    Reply render(std::string_view body);

private:
    const Config &config_;
    TemplateCache &cache_;
};

} // namespace templater
