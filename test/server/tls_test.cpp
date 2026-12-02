#include "certificates.h"
#include "harness.h"

#include "templater/tls.h"

#include <gtest/gtest.h>

namespace {

using namespace server_test;

using ContextPtr = std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)>;

// A client context that trusts `ca` only, between the given TLS versions.
ContextPtr client_context(const Certificate &ca, int min_version = 0, int max_version = 0) {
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

TEST(Tls, RendersOverTlsOnOneConnection) {
    const Certificate certificate;
    const TlsFiles files(certificate);
    RunningServer server(files.config());
    const auto context = client_context(certificate);
    Client client(server.port(), context.get());
    ASSERT_TRUE(client.connected());

    for (const std::string name : {"Ann", "Bo"}) {
        ASSERT_TRUE(client.send(post("/render", R"({"template": "Hello {{name}}!", "data": {"name": ")" + name + "\"}}")));
        auto response = client.receive();
        ASSERT_TRUE(response);
        EXPECT_EQ(response->status, 200) << response->body;
        EXPECT_EQ(response->body, "Hello " + name + "!");
        EXPECT_EQ(response->header("template-hash"), template_hash("Hello {{name}}!"));
    }
    ASSERT_TRUE(client.send(get("/render")));
    auto response = client.receive();
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 405);
}

TEST(Tls, AcceptsTls12And13) {
    const Certificate certificate;
    const TlsFiles files(certificate);
    RunningServer server(files.config());
    for (const int version : {TLS1_2_VERSION, TLS1_3_VERSION}) {
        const auto context = client_context(certificate, version, version);
        Client client(server.port(), context.get());
        ASSERT_TRUE(client.connected()) << version;
        EXPECT_EQ(SSL_version(client.ssl()), version);
        ASSERT_TRUE(client.send(post("/render", R"({"template": "ok"})")));
        auto response = client.receive();
        ASSERT_TRUE(response) << version;
        EXPECT_EQ(response->body, "ok");
    }
    // The newest by default.
    const auto context = client_context(certificate);
    Client client(server.port(), context.get());
    ASSERT_TRUE(client.connected());
    EXPECT_EQ(SSL_version(client.ssl()), TLS1_3_VERSION);
}

TEST(Tls, RefusesTlsOlderThan12) {
    const Certificate certificate;
    const TlsFiles files(certificate);
    RunningServer server(files.config());
    for (const int version : {TLS1_VERSION, TLS1_1_VERSION}) {
        const auto context = client_context(certificate, version, version);
        Client client(server.port(), context.get());
        EXPECT_FALSE(client.connected()) << version;
    }
    // And carries on.
    const auto context = client_context(certificate);
    Client client(server.port(), context.get());
    EXPECT_TRUE(client.connected());
}

TEST(Tls, RefusesPlainHttpOnATlsPort) {
    const Certificate certificate;
    const TlsFiles files(certificate);
    RunningServer server(files.config());
    EXPECT_FALSE(try_round_trip(server.port(), post("/render", R"({"template": "ok"})")));
}

TEST(Tls, ServesTheWholeChain) {
    CertificateOptions ca_options;
    ca_options.common_name = "Test CA";
    ca_options.ca = true;
    ca_options.extensions = {{"keyUsage", "critical,keyCertSign,cRLSign"}};
    const Certificate ca(ca_options);
    CertificateOptions intermediate_options = ca_options;
    intermediate_options.common_name = "Test intermediate";
    const Certificate intermediate(intermediate_options, &ca);
    const Certificate leaf({}, &intermediate);

    TempDirectory directory;
    templater::Config config;
    config.tls_cert_file = directory.path() + "/chain.pem";
    config.tls_key_file = directory.path() + "/key.pem";
    write_file(config.tls_cert_file, leaf.cert_pem() + intermediate.cert_pem());
    write_file(config.tls_key_file, leaf.key_pem());
    RunningServer server(config);
    // The client trusts only the root, so it needs the intermediate from the server.
    const auto context = client_context(ca);
    Client client(server.port(), context.get());
    ASSERT_TRUE(client.connected());
    EXPECT_EQ(SSL_get_verify_result(client.ssl()), X509_V_OK);
}

// The message of the TlsError checking these files throws, or "" when they are fine.
std::string refusal(const std::string &cert_file, const std::string &key_file) {
    try {
        templater::check_tls_files(cert_file, key_file);
    } catch (const templater::TlsError &error) {
        return error.what();
    }
    return "";
}

TEST(Tls, RefusesUnusableFilesAtStartup) {
    const Certificate certificate;
    const Certificate other;
    const TlsFiles files(certificate);
    const std::string cert = files.cert();
    const std::string key = files.key();
    EXPECT_EQ(refusal(cert, key), "");

    TempDirectory directory;
    const std::string dir = directory.path();
    write_file(dir + "/garbage.pem", "not a certificate\n");
    write_file(dir + "/empty.pem", "");
    write_file(dir + "/other-key.pem", other.key_pem());
    write_file(dir + "/encrypted-key.pem", certificate.key_pem("secret passphrase"));

    for (const std::string &bad_cert : {dir + "/missing.pem", dir + "/garbage.pem", dir + "/empty.pem", key, dir}) {
        const std::string message = refusal(bad_cert, key);
        EXPECT_NE(message.find("cannot load the certificate in TEMPLATER_TLS_CERT_FILE: "), std::string::npos)
            << bad_cert << ": " << message;
    }
    EXPECT_EQ(refusal(dir + "/missing.pem", key),
              "cannot load the certificate in TEMPLATER_TLS_CERT_FILE: No such file or directory");
    EXPECT_EQ(refusal(cert, dir + "/missing.pem"), "cannot read TEMPLATER_TLS_KEY_FILE: No such file or directory");
    for (const std::string &bad_key : {dir + "/garbage.pem", dir + "/empty.pem", cert, dir + "/encrypted-key.pem"}) {
        const std::string message = refusal(cert, bad_key);
        EXPECT_NE(message.find("cannot load the private key in TEMPLATER_TLS_KEY_FILE, which must be unencrypted PEM: "),
                  std::string::npos)
            << bad_key << ": " << message;
    }
    // A key that is not the certificate's.
    const std::string mismatch = refusal(cert, dir + "/other-key.pem");
    EXPECT_EQ(mismatch, "the private key in TEMPLATER_TLS_KEY_FILE does not match the certificate in "
                        "TEMPLATER_TLS_CERT_FILE");
    // Paths and file contents are never repeated.
    EXPECT_EQ(mismatch.find(dir), std::string::npos) << mismatch;

    // The server refuses them too, before opening its cache.
    templater::Config config = files.config();
    config.tls_key_file = dir + "/other-key.pem";
    config.cache_directory = dir + "/cache";
    templater::Logger log([](std::string_view) {}, [] { return std::chrono::system_clock::now(); });
    EXPECT_THROW(templater::Server(config, log), templater::TlsError);
    EXPECT_FALSE(fs::exists(dir + "/cache"));
}

} // namespace
