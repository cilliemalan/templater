#pragma once

#include "templater/config.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace templater {

class TemplateCache;

// What to answer to one request.
struct Reply {
    int status = 200;
    std::string_view content_type; // of `body`; empty for 204, which has none
    std::string body;              // the output, or the error as JSON
    std::string_view error;        // the error code, or empty on success
    std::string hash;              // the template hash, when known; sent as Template-Hash
    std::size_t template_bytes = 0;
    std::size_t output_bytes = 0;
    int retry_after = 0; // seconds, sent as Retry-After when not 0
    std::string_view www_authenticate; // sent as WWW-Authenticate when not empty
};

// A reply carrying the error {"error": code, "message": message}, with the
// reason when there is one, and the line and column when there is a position.
struct ErrorPosition {
    std::size_t line;
    std::size_t column;
};
Reply error_reply(int status, std::string_view code, std::string_view message,
                  std::optional<ErrorPosition> position = std::nullopt, std::string_view reason = {});

// The reply of `answer`, or when it throws, an error reply in its place: 503
// for allocation failure, and 500 for any other exception. Either fails only
// this one request.
Reply guarded(const std::function<Reply()> &answer);

// The HTTP reason phrase of a status that we send, such as "404 Not Found".
std::string_view status_line(int status);

// Whether an Accept header asks for application/json, which a render answers
// with {"output": ..., "problems": [...]} rather than the output alone.
bool accepts_json(std::string_view accept);

// Answers POST /render, given its whole body: the JSON envelope with exactly
// one of `hash` or `template`, and optionally `format`, `dialect`, `validate`
// and `data`. No I/O besides the cache's. Single-threaded. With `json`, a
// successful render answers the output and its problems as JSON. With
// `"validate": true`, the template is parsed and cached but not rendered, and
// success is 204 with no body; `data` is then ignored.
class RenderService {
public:
    RenderService(const Config &config, TemplateCache &cache) : config_(config), cache_(cache) {}

    Reply render(std::string_view body, bool json = false);

private:
    const Config &config_;
    TemplateCache &cache_;
};

} // namespace templater
