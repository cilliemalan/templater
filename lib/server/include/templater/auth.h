#pragma once

#include <openssl/types.h>

#include <array>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace templater {

// A keys file, or a client CA file, that cannot be used.
class AuthError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// The bearer keys a client may present, read from a file at startup.
//
// The file holds one key per line. Blank lines, and whitespace around a key,
// are ignored. A key is 16 to 512 characters from the RFC 6750 token alphabet
// (letters, digits and - . _ ~ + /, then optionally trailing =). Several keys
// let clients move from an old key to a new one without downtime: add the new
// key and restart, move every client over, then remove the old one and
// restart.
class KeySet {
public:
    static constexpr std::size_t min_key_length = 16;
    static constexpr std::size_t max_key_length = 512;

    // Throws AuthError naming the file's setting and, for a bad key, its line,
    // but never the key. A file with no key is refused.
    static KeySet load(const std::string &path);

    // Keys given directly, validated as the file's are.
    static KeySet from_text(std::string_view text);

    // Whether an Authorization header value carries one of the keys, as
    // "Bearer <key>" (the scheme in any case). Takes the same time whether or
    // not, and whichever, key matches.
    bool authorizes(std::string_view authorization) const;

    std::size_t size() const { return digests_.size(); }

private:
    using Digest = std::array<unsigned char, 32>;
    std::vector<Digest> digests_; // SHA-256 of each key, so comparisons do not depend on its length
};

// Checks that the PEM file of client CA certificates loads and holds at least
// one certificate. Throws AuthError.
void check_client_ca_file(const std::string &path);

// Whether the client of a TLS connection presented a certificate that
// verified: there must be a peer certificate, and its verification result
// must be X509_V_OK. The result alone is X509_V_OK when no certificate was
// sent, so it is not enough.
bool has_verified_client_certificate(const SSL *ssl);

} // namespace templater
