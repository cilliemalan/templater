// Test certificates, made with OpenSSL at test time.
#pragma once

#include "harness.h"

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace server_test {

using KeyPtr = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
using X509Ptr = std::unique_ptr<X509, decltype(&X509_free)>;

struct CertificateOptions {
    std::string common_name = "localhost";
    long valid_from_seconds = -3600; // relative to now
    long valid_for_seconds = 86400;  // from valid_from
    bool ca = false;
    // Extensions besides basicConstraints, as name and value, such as
    // {"subjectAltName", "DNS:localhost"} or {"keyUsage", "critical,keyCertSign"}.
    std::vector<std::pair<std::string, std::string>> extensions = {{"subjectAltName", "DNS:localhost,IP:127.0.0.1"}};
};

// A certificate and its private key: self-signed, or signed by an issuer.
class Certificate {
public:
    explicit Certificate(const CertificateOptions &options = {}, const Certificate *issuer = nullptr)
        : key_(EVP_EC_gen("P-256"), EVP_PKEY_free), cert_(X509_new(), X509_free) {
        static long serial = 1;
        if (!key_ || !cert_) throw std::runtime_error("cannot make a certificate");
        X509 *x = cert_.get();
        X509_set_version(x, 2);
        ASN1_INTEGER_set(X509_get_serialNumber(x), serial++);
        X509_gmtime_adj(X509_getm_notBefore(x), options.valid_from_seconds);
        X509_gmtime_adj(X509_getm_notAfter(x), options.valid_from_seconds + options.valid_for_seconds);
        X509_set_pubkey(x, key_.get());
        X509_NAME *name = X509_get_subject_name(x);
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char *>(options.common_name.c_str()), -1, -1, 0);
        X509 *signer = issuer != nullptr ? issuer->cert_.get() : x;
        X509_set_issuer_name(x, X509_get_subject_name(signer));
        X509V3_CTX context;
        X509V3_set_ctx(&context, signer, x, nullptr, nullptr, 0);
        auto extensions = options.extensions;
        extensions.emplace_back("basicConstraints", options.ca ? "critical,CA:TRUE" : "CA:FALSE");
        for (const auto &[extension, value] : extensions) {
            X509_EXTENSION *ext = X509V3_EXT_conf(nullptr, &context, extension.c_str(), value.c_str());
            if (ext == nullptr) throw std::runtime_error("bad extension " + extension);
            X509_add_ext(x, ext, -1);
            X509_EXTENSION_free(ext);
        }
        EVP_PKEY *signing_key = issuer != nullptr ? issuer->key_.get() : key_.get();
        if (X509_sign(x, signing_key, EVP_sha256()) == 0) throw std::runtime_error("cannot sign a certificate");
    }

    X509 *x509() const { return cert_.get(); }
    EVP_PKEY *key() const { return key_.get(); }

    std::string cert_pem() const {
        return to_pem([this](BIO *bio) { return PEM_write_bio_X509(bio, cert_.get()); });
    }

    // Unencrypted, unless a passphrase is given.
    std::string key_pem(const std::string &passphrase = "") const {
        return to_pem([&](BIO *bio) {
            if (passphrase.empty()) return PEM_write_bio_PrivateKey(bio, key_.get(), nullptr, nullptr, 0, nullptr, nullptr);
            return PEM_write_bio_PrivateKey(bio, key_.get(), EVP_aes_256_cbc(),
                                            reinterpret_cast<const unsigned char *>(passphrase.data()),
                                            static_cast<int>(passphrase.size()), nullptr, nullptr);
        });
    }

private:
    template <typename Write> static std::string to_pem(Write write) {
        std::unique_ptr<BIO, decltype(&BIO_free)> bio(BIO_new(BIO_s_mem()), BIO_free);
        if (!bio || write(bio.get()) != 1) throw std::runtime_error("cannot write PEM");
        char *data = nullptr;
        const long size = BIO_get_mem_data(bio.get(), &data);
        return std::string(data, static_cast<std::size_t>(size));
    }

    KeyPtr key_;
    X509Ptr cert_;
};

inline void write_file(const std::string &path, const std::string &contents) {
    std::ofstream(path, std::ios::binary) << contents;
}

using ContextPtr = std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)>;

// A client context that trusts `ca` only, between the given TLS versions.
inline ContextPtr client_context(const Certificate &ca, int min_version = 0, int max_version = 0) {
    ContextPtr context(SSL_CTX_new(TLS_client_method()), SSL_CTX_free);
    X509_STORE_add_cert(SSL_CTX_get_cert_store(context.get()), ca.x509());
    SSL_CTX_set_verify(context.get(), SSL_VERIFY_PEER, nullptr);
    // So that the server, and not this client, decides what is too old.
    SSL_CTX_set_security_level(context.get(), 0);
    SSL_CTX_set_min_proto_version(context.get(), min_version);
    SSL_CTX_set_max_proto_version(context.get(), max_version);
    SSL_CTX_set_options(context.get(), SSL_OP_IGNORE_UNEXPECTED_EOF);
    return context;
}

// Presents `certificate` as the client's from `context`.
inline void use_client_certificate(SSL_CTX *context, const Certificate &certificate) {
    if (SSL_CTX_use_certificate(context, certificate.x509()) != 1 ||
        SSL_CTX_use_PrivateKey(context, certificate.key()) != 1) {
        throw std::runtime_error("cannot use the client certificate");
    }
}

// A certificate and key written to files, and a server configured with them.
class TlsFiles {
public:
    explicit TlsFiles(const Certificate &certificate)
        : cert_(directory_.path() + "/cert.pem"), key_(directory_.path() + "/key.pem") {
        write_file(cert_, certificate.cert_pem());
        write_file(key_, certificate.key_pem());
    }

    std::string cert() const { return cert_; }
    std::string key() const { return key_; }

    // A config serving TLS with them.
    templater::Config config() const {
        templater::Config config;
        config.tls_cert_file = cert_;
        config.tls_key_file = key_;
        return config;
    }

private:
    TempDirectory directory_;
    std::string cert_;
    std::string key_;
};

} // namespace server_test
