#include "templater/render_service.h"

#include "templater/cache.h"
#include "templater/data.h"
#include "templater/envelope.h"
#include "templater/hash.h"
#include "templater/render.h"
#include "templater/template.h"

#include <chrono>
#include <exception>
#include <new>

namespace templater {

namespace {

constexpr std::string_view json_type = "application/json";

std::string at_offset(std::string message, std::size_t offset) {
    return message + " at byte " + std::to_string(offset) + " of the body";
}

std::string_view render_error_code(RenderError::Kind kind) {
    switch (kind) {
    case RenderError::Kind::steps:
        return "step_limit";
    case RenderError::Kind::output:
        return "output_too_large";
    case RenderError::Kind::deadline:
        return "render_timeout";
    case RenderError::Kind::helper:
        break;
    }
    return "render_failed";
}

} // namespace

std::string_view status_line(int status) {
    switch (status) {
    case 200:
        return "200 OK";
    case 400:
        return "400 Bad Request";
    case 401:
        return "401 Unauthorized";
    case 404:
        return "404 Not Found";
    case 405:
        return "405 Method Not Allowed";
    case 408:
        return "408 Request Timeout";
    case 413:
        return "413 Content Too Large";
    case 422:
        return "422 Unprocessable Content";
    case 500:
        return "500 Internal Server Error";
    case 503:
        return "503 Service Unavailable";
    default:
        return "500 Internal Server Error";
    }
}

Reply error_reply(int status, std::string_view code, std::string_view message, std::optional<ErrorPosition> position) {
    Reply reply;
    reply.status = status;
    reply.content_type = json_type;
    reply.error = code;
    reply.body = "{\"error\":" + encode_json_string(code) + ",\"message\":" + encode_json_string(message);
    if (position) {
        reply.body += ",\"line\":" + std::to_string(position->line) + ",\"column\":" + std::to_string(position->column);
    }
    reply.body += "}";
    return reply;
}

Reply guarded(const std::function<Reply()> &answer) {
    try {
        return answer();
    } catch (const std::bad_alloc &) {
        // Whatever the request held has been freed by now.
        Reply reply = error_reply(503, "out_of_memory", "the server ran out of memory: try again later");
        reply.retry_after = 1;
        return reply;
    } catch (const std::exception &) {
        return error_reply(500, "internal_error", "the request failed unexpectedly");
    }
}

Reply RenderService::render(std::string_view body) {
    const auto start = std::chrono::steady_clock::now();

    if (body.size() > config_.max_body) {
        return error_reply(413, "body_too_large",
                           "the request body is larger than " + std::to_string(config_.max_body) + " bytes");
    }

    Envelope envelope;
    EnvelopeError envelope_error;
    if (!scan_envelope(body, config_.max_json_nesting, envelope, envelope_error)) {
        if (envelope_error.kind == EnvelopeError::Kind::too_deep) {
            return error_reply(413, "json_too_deep", at_offset(envelope_error.message, envelope_error.offset));
        }
        return error_reply(400, "invalid_request", at_offset(envelope_error.message, envelope_error.offset));
    }
    const auto is_string = [](std::string_view json) { return json.front() == '"'; };

    if (envelope.hash.has_value() == envelope.template_.has_value()) {
        return error_reply(400, "invalid_request", "send exactly one of \"hash\" and \"template\"");
    }

    OutputFormat format = OutputFormat::html;
    if (envelope.format) {
        const std::string name = is_string(*envelope.format) ? decode_json_string(*envelope.format) : std::string();
        if (name == "html") {
            format = OutputFormat::html;
        } else if (name == "text") {
            format = OutputFormat::text;
        } else {
            return error_reply(400, "invalid_request", "\"format\" must be \"html\" or \"text\"");
        }
    }

    Dialect dialect = Dialect::handlebars;
    if (envelope.dialect) {
        const std::string name = is_string(*envelope.dialect) ? decode_json_string(*envelope.dialect) : std::string();
        if (name == "handlebars") {
            dialect = Dialect::handlebars;
        } else if (name == "sendgrid") {
            dialect = Dialect::sendgrid;
        } else {
            return error_reply(400, "invalid_request", "\"dialect\" must be \"handlebars\" or \"sendgrid\"");
        }
    }

    if (envelope.data && envelope.data->size() > config_.max_data) {
        return error_reply(413, "data_too_large",
                           "\"data\" is larger than " + std::to_string(config_.max_data) + " bytes");
    }

    // The template: from the cache, or as sent. A cached template is never
    // parsed again.
    const Template *cached = nullptr;
    std::string source;
    std::string hash;
    std::size_t template_bytes = 0;
    if (envelope.hash) {
        if (!is_string(*envelope.hash)) return error_reply(400, "invalid_request", "\"hash\" must be a string");
        hash = decode_json_string(*envelope.hash);
        if (!valid_template_hash(hash)) {
            return error_reply(400, "invalid_hash", "\"hash\" must be 64 lowercase hexadecimal characters");
        }
        cached = cache_.lookup(hash);
        if (!cached) {
            Reply reply = error_reply(404, "template_not_cached", "the template is not cached: send it");
            reply.hash = hash;
            return reply;
        }
        template_bytes = cached->source().size();
    } else {
        if (!is_string(*envelope.template_)) {
            return error_reply(400, "invalid_request", "\"template\" must be a string");
        }
        // A string decodes to at most its own size, so this is bounded by the body.
        source = decode_json_string(*envelope.template_);
        template_bytes = source.size();
        if (source.size() > config_.max_template) {
            Reply reply = error_reply(413, "template_too_large",
                                      "the template is larger than " + std::to_string(config_.max_template) +
                                          " bytes");
            reply.template_bytes = template_bytes;
            return reply;
        }
        // Never the client's hash: always our own, of the bytes we use.
        hash = template_hash(source);
        cached = cache_.lookup(hash);
    }
    const auto fail = [&](Reply reply) {
        reply.hash = hash;
        reply.template_bytes = template_bytes;
        return reply;
    };

    Data data;
    if (envelope.data) {
        DataError data_error;
        if (!data.parse(*envelope.data, data_error)) {
            const auto offset = static_cast<std::size_t>(envelope.data->data() - body.data()) + data_error.offset;
            return fail(error_reply(400, "invalid_request", at_offset("\"data\": " + data_error.message, offset)));
        }
    }

    // One deadline for parsing and rendering together.
    const auto deadline = start + config_.render_timeout;
    Template parsed;
    if (!cached) {
        // It may be cached: hold no more memory than it needs.
        source.shrink_to_fit();
        TemplateError template_error;
        if (!parsed.parse(std::move(source), template_error, config_.max_nesting, deadline)) {
            if (template_error.kind == TemplateError::Kind::deadline) {
                return fail(error_reply(422, "render_timeout", template_error.message,
                                        ErrorPosition{template_error.position.line, template_error.position.column}));
            }
            return fail(error_reply(422, "template_invalid", template_error.message,
                                    ErrorPosition{template_error.position.line, template_error.position.column}));
        }
        // Only a template that parses is cached, whether or not it renders. It
        // is inserted before the render, never during it: an insert may evict
        // the template being rendered. One too big for the cache is rendered
        // as it is.
        cached = cache_.insert(hash, std::move(parsed));
        if (!cached) cached = &parsed;
    }

    RenderLimits limits;
    limits.max_steps = config_.max_steps;
    limits.max_output = config_.max_output;
    limits.deadline = deadline;
    Reply reply;
    RenderError render_error;
    if (!templater::render(*cached, data.root(), format, dialect, limits, reply.body, render_error)) {
        return fail(error_reply(422, render_error_code(render_error.kind), render_error.message,
                                ErrorPosition{render_error.position.line, render_error.position.column}));
    }
    reply.status = 200;
    reply.content_type = format == OutputFormat::html ? "text/html; charset=utf-8" : "text/plain; charset=utf-8";
    reply.hash = hash;
    reply.template_bytes = template_bytes;
    reply.output_bytes = reply.body.size();
    return reply;
}

} // namespace templater
