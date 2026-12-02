#include "templater/tls.h"

#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>

#include <cstring>
#include <memory>

namespace templater {

namespace {

// OpenSSL's reason for the earliest error queued, usually the cause, and
// clears the queue.
std::string openssl_error() {
    const unsigned long code = ERR_peek_error();
    ERR_clear_error();
    if (code == 0) return "unknown error";
    if (ERR_SYSTEM_ERROR(code)) return std::strerror(ERR_GET_REASON(code));
    const char *reason = ERR_reason_error_string(code);
    return reason != nullptr ? reason : "error " + std::to_string(code);
}

// Refuses an encrypted key, rather than prompting on the terminal for its
// passphrase as OpenSSL would by default.
int no_passphrase(char *, int, int, void *) { return -1; }

} // namespace

void check_tls_files(const std::string &cert_file, const std::string &key_file) {
    ERR_clear_error();
    const std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> context(SSL_CTX_new(TLS_server_method()), SSL_CTX_free);
    if (!context) throw TlsError("cannot create a TLS context: " + openssl_error());
    if (SSL_CTX_use_certificate_chain_file(context.get(), cert_file.c_str()) != 1) {
        throw TlsError("cannot load the certificate in TEMPLATER_TLS_CERT_FILE: " + openssl_error());
    }

    const std::unique_ptr<BIO, decltype(&BIO_free)> file(BIO_new_file(key_file.c_str(), "r"), BIO_free);
    if (!file) throw TlsError("cannot read TEMPLATER_TLS_KEY_FILE: " + openssl_error());
    const std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
        PEM_read_bio_PrivateKey(file.get(), nullptr, no_passphrase, nullptr), EVP_PKEY_free);
    if (!key) {
        throw TlsError("cannot load the private key in TEMPLATER_TLS_KEY_FILE, which must be unencrypted PEM: " +
                       openssl_error());
    }
    if (X509_check_private_key(SSL_CTX_get0_certificate(context.get()), key.get()) != 1) {
        ERR_clear_error();
        throw TlsError("the private key in TEMPLATER_TLS_KEY_FILE does not match the certificate in "
                       "TEMPLATER_TLS_CERT_FILE");
    }
}

} // namespace templater
