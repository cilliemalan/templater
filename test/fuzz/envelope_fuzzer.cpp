// Scans arbitrary bytes as a render request body, and checks the scanner
// against yyjson: both must agree on what is valid JSON, and on what the
// strings we decode hold.

#include "templater/envelope.h"

#include <yyjson.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>

namespace {

struct Free {
    void operator()(yyjson_doc *doc) const { yyjson_doc_free(doc); }
};

void check_string(std::string_view json) {
    std::unique_ptr<yyjson_doc, Free> doc(yyjson_read(json.data(), json.size(), 0));
    if (!doc || !yyjson_is_str(yyjson_doc_get_root(doc.get()))) __builtin_trap();
    yyjson_val *root = yyjson_doc_get_root(doc.get());
    const std::string decoded = templater::decode_json_string(json);
    if (decoded != std::string_view(yyjson_get_str(root), yyjson_get_len(root))) __builtin_trap();
    // Valid UTF-8 survives encoding unchanged.
    const std::string encoded = templater::encode_json_string(decoded);
    if (templater::decode_json_string(encoded) != decoded) __builtin_trap();
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *bytes, std::size_t size) {
    const std::string_view body(reinterpret_cast<const char *>(bytes), size);

    templater::Envelope envelope;
    templater::EnvelopeError error;
    const bool ours = templater::scan_envelope(body, std::numeric_limits<std::size_t>::max(), envelope, error);

    // Numbers as raw text: we do not judge their range.
    std::unique_ptr<yyjson_doc, Free> doc(
        yyjson_read(body.data(), body.size(), YYJSON_READ_NUMBER_AS_RAW));
    const bool theirs = doc && yyjson_is_obj(yyjson_doc_get_root(doc.get()));
    if (ours != theirs) __builtin_trap();
    if (!ours && (error.message.empty() || error.offset > size)) __builtin_trap();

    if (ours) {
        for (const auto &member : {envelope.hash, envelope.template_, envelope.format, envelope.dialect, envelope.validate,
                                    envelope.data, envelope.variables}) {
            if (member && member->front() == '"') check_string(*member);
        }
    }

    templater::Envelope shallow;
    templater::scan_envelope(body, 3, shallow, error);

    // Anything at all encodes to a valid JSON string.
    check_string(templater::encode_json_string(body));
    return 0;
}
