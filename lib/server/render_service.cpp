#include "templater/render_service.h"

#include "templater/cache.h"
#include "templater/data.h"
#include "templater/envelope.h"
#include "templater/hash.h"
#include "templater/render.h"
#include "templater/template.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <new>
#include <vector>

namespace templater {

namespace {

constexpr std::string_view json_type = "application/json";

std::string at_offset(std::string message, std::size_t offset) {
    return message + " at byte " + std::to_string(offset) + " of the body";
}

std::string_view problem_code(Problem::Code code) {
    switch (code) {
    case Problem::Code::missing_value:
        return "missing_value";
    case Problem::Code::object_output:
        return "object_output";
    }
    return "unknown";
}

// ASCII only, as header tokens are.
bool equal_ignoring_case(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; };
        if (lower(a[i]) != lower(b[i])) return false;
    }
    return true;
}

std::string_view trimmed(std::string_view text) {
    const std::size_t begin = text.find_first_not_of(" \t");
    if (begin == std::string_view::npos) return {};
    return text.substr(begin, text.find_last_not_of(" \t") - begin + 1);
}

// Whether the parameters of a media range give it a quality of 0: q=0, 0.0
// and so on.
bool refused(std::string_view parameters) {
    while (!parameters.empty()) {
        const std::size_t semicolon = parameters.find(';');
        const std::string_view parameter = trimmed(parameters.substr(0, semicolon));
        parameters = semicolon == std::string_view::npos ? std::string_view() : parameters.substr(semicolon + 1);
        const std::size_t equals = parameter.find('=');
        if (equals == std::string_view::npos || !equal_ignoring_case(trimmed(parameter.substr(0, equals)), "q")) {
            continue;
        }
        const std::string_view value = trimmed(parameter.substr(equals + 1));
        return !value.empty() && value.find_first_not_of("0.") == std::string_view::npos;
    }
    return false;
}

std::string_view invalid_reason(TemplateError::Reason reason) {
    switch (reason) {
    case TemplateError::Reason::syntax:
        return "syntax";
    case TemplateError::Reason::unknown_helper:
        return "unknown_helper";
    case TemplateError::Reason::unknown_variable:
        return "unknown_variable";
    case TemplateError::Reason::unsupported:
        return "unsupported";
    case TemplateError::Reason::too_deep:
        return "too_deep";
    }
    return "syntax";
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

bool accepts_json(std::string_view accept) {
    while (!accept.empty()) {
        const std::size_t comma = accept.find(',');
        const std::string_view range = accept.substr(0, comma);
        accept = comma == std::string_view::npos ? std::string_view() : accept.substr(comma + 1);
        const std::size_t semicolon = range.find(';');
        if (!equal_ignoring_case(trimmed(range.substr(0, semicolon)), json_type)) continue;
        if (semicolon == std::string_view::npos || !refused(range.substr(semicolon + 1))) return true;
    }
    return false;
}

std::string_view status_line(int status) {
    switch (status) {
    case 200:
        return "200 OK";
    case 204:
        return "204 No Content";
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

Reply error_reply(int status, std::string_view code, std::string_view message, std::optional<ErrorPosition> position,
                  std::string_view reason) {
    Reply reply;
    reply.status = status;
    reply.content_type = json_type;
    reply.error = code;
    reply.body = "{\"error\":" + encode_json_string(code) + ",\"message\":" + encode_json_string(message);
    if (!reason.empty()) reply.body += ",\"reason\":" + encode_json_string(reason);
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

Reply RenderService::render(std::string_view body, bool json) {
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

    bool validate = false;
    if (envelope.validate) {
        if (*envelope.validate == "true") {
            validate = true;
        } else if (*envelope.validate != "false") {
            return error_reply(400, "invalid_request", "\"validate\" must be true or false");
        }
    }
    // Validation ignores the data and the variables altogether.
    if (validate) {
        envelope.data.reset();
        envelope.variables.reset();
    }

    // The variables are data too, and share its limit.
    const std::size_t data_size =
        (envelope.data ? envelope.data->size() : 0) + (envelope.variables ? envelope.variables->size() : 0);
    if (data_size > config_.max_data) {
        return error_reply(413, "data_too_large",
                           std::string(envelope.variables ? "\"data\" and \"variables\" are" : "\"data\" is") +
                               " larger than " + std::to_string(config_.max_data) + " bytes");
    }
    if (envelope.variables && envelope.variables->front() != '{') {
        return error_reply(400, "invalid_request", "\"variables\" must be an object");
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

    // By slot, as the template refers to them. One left out is missing.
    Data variable_data;
    std::vector<Value> variables;
    if (envelope.variables) {
        DataError data_error;
        if (!variable_data.parse(*envelope.variables, data_error)) {
            const auto offset = static_cast<std::size_t>(envelope.variables->data() - body.data()) + data_error.offset;
            return fail(
                error_reply(400, "invalid_request", at_offset("\"variables\": " + data_error.message, offset)));
        }
        variables.resize(config_.variables.size());
        const Value &members = variable_data.root();
        for (std::size_t i = 0; i < members.size(); ++i) {
            const Member &member = members.members()[i];
            const auto found = std::find(config_.variables.begin(), config_.variables.end(), member.key);
            if (found == config_.variables.end()) {
                return fail(error_reply(400, "invalid_request",
                                        "\"variables\" has a member that is not a permitted variable: " +
                                            encode_json_string(member.key.substr(0, 60))));
            }
            variables[static_cast<std::size_t>(found - config_.variables.begin())] = member.value;
        }
    }

    // One deadline for parsing and rendering together.
    const auto deadline = start + config_.render_timeout;
    Template parsed;
    if (!cached) {
        // It may be cached: hold no more memory than it needs.
        source.shrink_to_fit();
        TemplateError template_error;
        if (!parsed.parse(std::move(source), template_error, config_.max_nesting, deadline, config_.variables)) {
            if (template_error.kind == TemplateError::Kind::deadline) {
                return fail(error_reply(422, "render_timeout", template_error.message,
                                        ErrorPosition{template_error.position.line, template_error.position.column}));
            }
            return fail(error_reply(422, "template_invalid", template_error.message,
                                    ErrorPosition{template_error.position.line, template_error.position.column},
                                    invalid_reason(template_error.reason)));
        }
        // Only a template that parses is cached, whether or not it renders. It
        // is inserted before the render, never during it: an insert may evict
        // the template being rendered. One too big for the cache is rendered
        // as it is.
        cached = cache_.insert(hash, std::move(parsed));
        if (!cached) cached = &parsed;
    }

    if (validate) {
        Reply reply;
        reply.status = 204;
        reply.hash = hash;
        reply.template_bytes = template_bytes;
        return reply;
    }

    RenderLimits limits;
    limits.max_steps = config_.max_steps;
    limits.max_output = config_.max_output;
    limits.deadline = deadline;
    Reply reply;
    RenderError render_error;
    std::vector<Problem> problems;
    if (!templater::render(*cached, data.root(), format, dialect, limits, reply.body, render_error,
                           json ? &problems : nullptr, &variables)) {
        return fail(error_reply(422, render_error_code(render_error.kind), render_error.message,
                                ErrorPosition{render_error.position.line, render_error.position.column}));
    }
    reply.status = 200;
    reply.hash = hash;
    reply.template_bytes = template_bytes;
    // The output alone: the limits apply to it, and not to the JSON around it.
    reply.output_bytes = reply.body.size();
    if (!json) {
        reply.content_type = format == OutputFormat::html ? "text/html; charset=utf-8" : "text/plain; charset=utf-8";
        return reply;
    }
    std::string out = "{\"output\":" + encode_json_string(reply.body) + ",\"problems\":[";
    std::string().swap(reply.body);
    for (std::size_t i = 0; i < problems.size(); ++i) {
        if (i != 0) out += ',';
        out += "{\"code\":\"";
        out += problem_code(problems[i].code);
        out += "\",\"name\":" + encode_json_string(problems[i].name) + "}";
    }
    out += "]}";
    reply.body = std::move(out);
    reply.content_type = json_type;
    return reply;
}

} // namespace templater
