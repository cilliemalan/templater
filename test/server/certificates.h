// Test certificates, made with OpenSSL at test time.
#pragma once

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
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

} // namespace server_test
