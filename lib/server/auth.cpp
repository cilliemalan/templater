#include "templater/auth.h"

#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <memory>

namespace templater {

namespace {

// Far more than any sensible number of keys.
constexpr std::size_t max_keys_file = std::size_t{1} << 20;

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r'; }

std::string_view trim(std::string_view text) {
    while (!text.empty() && is_space(text.front())) text.remove_prefix(1);
    while (!text.empty() && is_space(text.back())) text.remove_suffix(1);
    return text;
}

// RFC 6750's b64token: 1*( ALPHA / DIGIT / "-" / "." / "_" / "~" / "+" / "/" ) *"="
bool is_token(std::string_view text) {
    std::size_t i = 0;
    for (; i < text.size(); ++i) {
        const char c = text[i];
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (!alnum && c != '-' && c != '.' && c != '_' && c != '~' && c != '+' && c != '/') break;
    }
    if (i == 0) return false;
    for (; i < text.size(); ++i) {
        if (text[i] != '=') return false;
    }
    return true;
}

std::array<unsigned char, 32> sha256(std::string_view text) {
    std::array<unsigned char, 32> digest{};
    unsigned int size = 0;
    if (EVP_Digest(text.data(), text.size(), digest.data(), &size, EVP_sha256(), nullptr) != 1 ||
        size != digest.size()) {
        ERR_clear_error();
        throw std::runtime_error("SHA-256 failed");
    }
    return digest;
}

bool equals_ignoring_case(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
        if (lower(a[i]) != lower(b[i])) return false;
    }
    return true;
}

} // namespace

KeySet KeySet::load(const std::string &path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) throw AuthError(std::string("cannot read TEMPLATER_KEYS_FILE: ") + std::strerror(errno));
    std::string text;
    char buffer[4096];
    for (;;) {
        const ssize_t n = ::read(fd, buffer, sizeof buffer);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            const int error = errno;
            ::close(fd);
            throw AuthError(std::string("cannot read TEMPLATER_KEYS_FILE: ") + std::strerror(error));
        }
        if (n == 0) break;
        text.append(buffer, static_cast<std::size_t>(n));
        if (text.size() > max_keys_file) {
            ::close(fd);
            throw AuthError("TEMPLATER_KEYS_FILE is larger than " + std::to_string(max_keys_file) + " bytes");
        }
    }
    ::close(fd);
    KeySet keys = from_text(text);
    OPENSSL_cleanse(text.data(), text.size());
    return keys;
}

KeySet KeySet::from_text(std::string_view text) {
    KeySet keys;
    std::size_t line = 0;
    while (!text.empty()) {
        ++line;
        const std::size_t end = text.find('\n');
        const std::string_view key = trim(text.substr(0, end));
        text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
        if (key.empty()) continue;
        const std::string where = "TEMPLATER_KEYS_FILE line " + std::to_string(line);
        if (key.size() < min_key_length) {
            throw AuthError(where + ": a key must be at least " + std::to_string(min_key_length) + " characters");
        }
        if (key.size() > max_key_length) {
            throw AuthError(where + ": a key must be at most " + std::to_string(max_key_length) + " characters");
        }
        if (!is_token(key)) {
            throw AuthError(where + ": a key may hold only letters, digits and - . _ ~ + /, and trailing =");
        }
        keys.digests_.push_back(sha256(key));
    }
    if (keys.digests_.empty()) throw AuthError("TEMPLATER_KEYS_FILE holds no keys");
    return keys;
}

bool KeySet::authorizes(std::string_view authorization) const {
    constexpr std::string_view scheme = "bearer";
    if (authorization.size() <= scheme.size() || !equals_ignoring_case(authorization.substr(0, scheme.size()), scheme) ||
        authorization[scheme.size()] != ' ') {
        return false;
    }
    const std::string_view key = trim(authorization.substr(scheme.size()));
    // Hashed whatever it is, so that a key's validity does not show in the time taken.
    const Digest presented = sha256(key);
    unsigned char mismatch = 1;
    for (const Digest &digest : digests_) {
        // Every key is compared, so the time does not tell which matched.
        const bool same = CRYPTO_memcmp(presented.data(), digest.data(), digest.size()) == 0;
        mismatch &= static_cast<unsigned char>(!same);
    }
    return mismatch == 0;
}

void check_client_ca_file(const std::string &path) {
    ERR_clear_error();
    const std::unique_ptr<BIO, decltype(&BIO_free)> file(BIO_new_file(path.c_str(), "r"), BIO_free);
    if (!file) {
        const unsigned long code = ERR_peek_error();
        ERR_clear_error();
        const std::string reason = ERR_SYSTEM_ERROR(code) ? std::strerror(ERR_GET_REASON(code)) : "cannot open it";
        throw AuthError("cannot read TEMPLATER_TLS_CLIENT_CA_FILE: " + reason);
    }
    std::size_t count = 0;
    while (X509 *cert = PEM_read_bio_X509(file.get(), nullptr, nullptr, nullptr)) {
        X509_free(cert);
        ++count;
    }
    // Reading stops with "no start line" at the end of the file; anything
    // else is a broken certificate.
    const unsigned long code = ERR_peek_last_error();
    ERR_clear_error();
    if (code != 0 && !(ERR_GET_LIB(code) == ERR_LIB_PEM && ERR_GET_REASON(code) == PEM_R_NO_START_LINE)) {
        throw AuthError("TEMPLATER_TLS_CLIENT_CA_FILE holds a certificate that cannot be loaded");
    }
    if (count == 0) throw AuthError("TEMPLATER_TLS_CLIENT_CA_FILE holds no PEM certificates");
}

bool has_verified_client_certificate(const SSL *ssl) {
    return ssl != nullptr && SSL_get0_peer_certificate(ssl) != nullptr && SSL_get_verify_result(ssl) == X509_V_OK;
}

} // namespace templater
