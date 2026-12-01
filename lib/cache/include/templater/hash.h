#pragma once

#include <string>
#include <string_view>

namespace templater {

// The template hash of `bytes`: their SHA3-256 digest as 64 lowercase hex
// characters. Throws std::runtime_error when OpenSSL fails.
std::string template_hash(std::string_view bytes);

} // namespace templater
