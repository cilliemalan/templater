#include "certificates.h"
#include "harness.h"

#include "templater/auth.h"

#include <gtest/gtest.h>

namespace {

using namespace server_test;
using templater::AuthError;
using templater::KeySet;

const std::string kKey1 = "k1-0123456789abcdef";
const std::string kKey2 = "K2/abcdefghijklmnop+_.~==";

// The message of the AuthError `action` throws, or "" when it throws none.
template <typename Action> std::string refusal(Action action) {
    try {
        action();
    } catch (const AuthError &error) {
        return error.what();
    }
    return "";
}

// --- Keys ---------------------------------------------------------------

TEST(Keys, AuthorizesOnlyBearerWithAKnownKey) {
    const KeySet keys = KeySet::from_text(kKey1 + "\n" + kKey2 + "\n");
    EXPECT_EQ(keys.size(), 2u);
    EXPECT_TRUE(keys.authorizes("Bearer " + kKey1));
    EXPECT_TRUE(keys.authorizes("Bearer " + kKey2));
    // The scheme in any case, and spaces around the key.
    EXPECT_TRUE(keys.authorizes("bearer " + kKey1));
    EXPECT_TRUE(keys.authorizes("BEARER   " + kKey1 + "  "));

    for (const std::string &header : std::vector<std::string>{
             std::string(), kKey1, "Bearer", "Bearer ", "Bearer" + kKey1, "Basic " + kKey1, "Bearer " + kKey1 + "x",
             "Bearer " + kKey1.substr(1), "Bearer " + kKey1 + " " + kKey2, "Bearer x" + kKey1, " Bearer " + kKey1,
             "Bearer\t" + kKey1, "Bearers " + kKey1, "Bearer k1-0123456789ABCDEF",
         }) {
        EXPECT_FALSE(keys.authorizes(header)) << header;
    }
}

TEST(Keys, IgnoresBlankLinesAndWhitespace) {
    const KeySet keys = KeySet::from_text("\n  \r\n\t" + kKey1 + " \r\n\n" + kKey2);
    EXPECT_EQ(keys.size(), 2u);
    EXPECT_TRUE(keys.authorizes("Bearer " + kKey1));
    EXPECT_TRUE(keys.authorizes("Bearer " + kKey2));
}

TEST(Keys, RefusesBadKeysNamingTheLineButNotTheKey) {
    EXPECT_EQ(refusal([] { KeySet::from_text(""); }), "TEMPLATER_KEYS_FILE holds no keys");
    EXPECT_EQ(refusal([] { KeySet::from_text("\n \r\n\t\n"); }), "TEMPLATER_KEYS_FILE holds no keys");
    EXPECT_EQ(refusal([] { KeySet::from_text(kKey1 + "\n\nshort-secret\n"); }),
              "TEMPLATER_KEYS_FILE line 3: a key must be at least 16 characters");
    EXPECT_EQ(refusal([] { KeySet::from_text(std::string(513, 'a')); }),
              "TEMPLATER_KEYS_FILE line 1: a key must be at most 512 characters");
    EXPECT_EQ(refusal([] { KeySet::from_text(std::string(512, 'a')); }), "");
    for (const std::string &bad : {
             std::string("0123456789 abcdef"), std::string("0123456789abcdef!"), std::string("==0123456789abcdef"),
             std::string("0123456789=abcdef"), std::string("0123456789abcdef\x01"), std::string("0123456789abcdéf"),
         }) {
        const std::string message = refusal([&] { KeySet::from_text(kKey1 + "\n" + bad); });
        EXPECT_EQ(message,
                  "TEMPLATER_KEYS_FILE line 2: a key may hold only letters, digits and - . _ ~ + /, and trailing =")
            << bad;
    }
}

TEST(Keys, LoadsFromAFile) {
    TempDirectory directory;
    const std::string path = directory.path() + "/keys";
    write_file(path, kKey1 + "\n");
    EXPECT_TRUE(KeySet::load(path).authorizes("Bearer " + kKey1));

    EXPECT_EQ(refusal([&] { KeySet::load(directory.path() + "/missing"); }),
              "cannot read TEMPLATER_KEYS_FILE: No such file or directory");
    EXPECT_EQ(refusal([&] { KeySet::load(directory.path()); }), "cannot read TEMPLATER_KEYS_FILE: Is a directory");
    write_file(path, "");
    EXPECT_EQ(refusal([&] { KeySet::load(path); }), "TEMPLATER_KEYS_FILE holds no keys");
    write_file(path, std::string((1 << 20) + 1, '\n'));
    EXPECT_EQ(refusal([&] { KeySet::load(path); }), "TEMPLATER_KEYS_FILE is larger than 1048576 bytes");
}

// --- Client CA file -----------------------------------------------------

CertificateOptions ca_options(const std::string &name) {
    CertificateOptions options;
    options.common_name = name;
    options.ca = true;
    options.extensions = {{"keyUsage", "critical,keyCertSign,cRLSign"}};
    return options;
}

TEST(ClientCaFile, MustHoldCertificates) {
    const Certificate ca(ca_options("Client CA"));
    const Certificate other(ca_options("Other CA"));
    TempDirectory directory;
    const std::string dir = directory.path();
    write_file(dir + "/one.pem", ca.cert_pem());
    write_file(dir + "/two.pem", ca.cert_pem() + other.cert_pem());
    write_file(dir + "/empty.pem", "");
    write_file(dir + "/garbage.pem", "not a certificate\n");
    write_file(dir + "/key.pem", ca.key_pem());
    std::string broken = ca.cert_pem();
    broken[broken.size() / 2] = '!';
    write_file(dir + "/broken.pem", broken);

    EXPECT_EQ(refusal([&] { templater::check_client_ca_file(dir + "/one.pem"); }), "");
    EXPECT_EQ(refusal([&] { templater::check_client_ca_file(dir + "/two.pem"); }), "");
    EXPECT_EQ(refusal([&] { templater::check_client_ca_file(dir + "/missing.pem"); }),
              "cannot read TEMPLATER_TLS_CLIENT_CA_FILE: No such file or directory");
    for (const std::string name : {"empty.pem", "garbage.pem", "key.pem"}) {
        EXPECT_EQ(refusal([&] { templater::check_client_ca_file(dir + "/" + name); }),
                  "TEMPLATER_TLS_CLIENT_CA_FILE holds no PEM certificates")
            << name;
    }
    EXPECT_EQ(refusal([&] { templater::check_client_ca_file(dir + "/broken.pem"); }),
              "TEMPLATER_TLS_CLIENT_CA_FILE holds a certificate that cannot be loaded");
}

// --- Over HTTPS ---------------------------------------------------------

templater::Logger quiet_log() {
    return templater::Logger([](std::string_view) {}, [] { return std::chrono::system_clock::now(); });
}

TEST(Auth, ServerRefusesToStartWithUnusableAuthFiles) {
    const Certificate server_cert;
    const TlsFiles files(server_cert);
    TempDirectory directory;
    auto log = quiet_log();

    templater::Config keyed = files.config();
    keyed.auth = templater::AuthMode::key;
    keyed.keys_file = directory.path() + "/keys";
    keyed.cache_directory = directory.path() + "/cache";
    write_file(keyed.keys_file, "\n");
    EXPECT_THROW(templater::Server(keyed, log), AuthError);
    keyed.keys_file = directory.path() + "/missing";
    EXPECT_THROW(templater::Server(keyed, log), AuthError);

    templater::Config certified = files.config();
    certified.auth = templater::AuthMode::client_cert;
    certified.client_ca_file = directory.path() + "/missing.pem";
    certified.cache_directory = directory.path() + "/cache";
    EXPECT_THROW(templater::Server(certified, log), AuthError);
    // Before the cache is opened.
    EXPECT_FALSE(fs::exists(directory.path() + "/cache"));

    // Never in the clear, even when the config is made by hand.
    write_file(directory.path() + "/keys", kKey1);
    templater::Config plain;
    plain.auth = templater::AuthMode::key;
    plain.keys_file = directory.path() + "/keys";
    plain.cache_directory = directory.path() + "/cache";
    EXPECT_EQ(refusal([&] { templater::Server(plain, log); }), "authentication needs TLS");
    plain.auth = templater::AuthMode::client_cert;
    plain.keys_file.clear();
    write_file(directory.path() + "/ca.pem", server_cert.cert_pem());
    plain.client_ca_file = directory.path() + "/ca.pem";
    EXPECT_EQ(refusal([&] { templater::Server(plain, log); }), "authentication needs TLS");
}

class KeyAuth : public ::testing::Test {
protected:
    KeyAuth() : files_(server_cert_), context_(client_context(server_cert_)) {
        write_file(keys_.path() + "/keys", kKey1 + "\n" + kKey2 + "\n");
        templater::Config config = files_.config();
        config.auth = templater::AuthMode::key;
        config.keys_file = keys_.path() + "/keys";
        server_ = std::make_unique<RunningServer>(config);
    }

    std::unique_ptr<Client> connect() {
        auto client = std::make_unique<Client>(server_->port(), context_.get());
        EXPECT_TRUE(client->connected());
        return client;
    }

    std::optional<Response> request(Client &client, const std::string &bytes) {
        if (!client.send(bytes)) return std::nullopt;
        return client.receive();
    }

    Certificate server_cert_;
    TlsFiles files_;
    TempDirectory keys_;
    ContextPtr context_;
    std::unique_ptr<RunningServer> server_;
};

const std::string kBody = R"({"template": "Hello {{name}}", "data": {"name": "Ann"}})";

TEST_F(KeyAuth, RendersWithEitherKeyOnOneConnection) {
    auto client = connect();
    for (const std::string &key : {kKey1, kKey2, kKey1}) {
        const auto response = request(*client, post("/render", kBody, "Authorization: Bearer " + key + "\r\n"));
        ASSERT_TRUE(response);
        EXPECT_EQ(response->status, 200) << response->body;
        EXPECT_EQ(response->body, "Hello Ann");
    }
}

TEST_F(KeyAuth, RefusesMissingOrWrongKeysAndCloses) {
    for (const std::string &headers : std::vector<std::string>{
             std::string(), "Authorization: Bearer wrong-key-0123456789\r\n", "Authorization: Basic " + kKey1 + "\r\n",
             "Authorization: " + kKey1 + "\r\n", "Authorization: Bearer " + kKey1 + "x\r\n",
             "X-Authorization: Bearer " + kKey1 + "\r\n",
         }) {
        auto client = connect();
        const auto response = request(*client, post("/render", kBody, headers));
        ASSERT_TRUE(response) << headers;
        EXPECT_EQ(response->status, 401) << headers;
        EXPECT_EQ(error_code(*response), "unauthorized");
        EXPECT_EQ(response->header("www-authenticate"), "Bearer");
        EXPECT_EQ(response->header("template-hash"), "");
        EXPECT_TRUE(client->closed()) << headers;
    }
    // The key is never logged, right or wrong.
    for (const std::string &line : server_->lines()) {
        EXPECT_EQ(line.find(kKey1), std::string::npos) << line;
        EXPECT_EQ(line.find("wrong-key"), std::string::npos) << line;
    }
    EXPECT_GE(count_lines(*server_, "unauthorized"), 6u);
}

TEST_F(KeyAuth, RefusesBeforeTheBodyIsRead) {
    auto client = connect();
    // Headers promising a body that never comes: the answer does not wait for it.
    const auto start = std::chrono::steady_clock::now();
    const auto response = request(*client, "POST /render HTTP/1.1\r\nHost: x\r\nContent-Length: 1000\r\n\r\n");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 401);
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(2));
    EXPECT_TRUE(client->closed());
}

TEST_F(KeyAuth, OtherPathsNeedNoKey) {
    auto client = connect();
    auto response = request(*client, get("/nothing-here"));
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 404);
    response = request(*client, get("/render"));
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 405);
    for (const std::string path : {"/healthz", "/metrics"}) {
        response = request(*client, get(path));
        ASSERT_TRUE(response) << path;
        EXPECT_EQ(response->status, 200) << path;
    }
}

class ClientCertAuth : public ::testing::Test {
protected:
    ClientCertAuth() : client_ca_(ca_options("Client CA")), files_(server_cert_) {
        write_file(ca_directory_.path() + "/ca.pem", client_ca_.cert_pem());
        templater::Config config = files_.config();
        config.auth = templater::AuthMode::client_cert;
        config.client_ca_file = ca_directory_.path() + "/ca.pem";
        server_ = std::make_unique<RunningServer>(config);
    }

    // A client context trusting the server, presenting `certificate` when given.
    ContextPtr context(const Certificate *certificate, int version = 0) const {
        ContextPtr context = client_context(server_cert_, version, version);
        if (certificate != nullptr) use_client_certificate(context.get(), *certificate);
        return context;
    }

    // Asks to render on a new connection, presenting `certificate` when
    // given. Nothing when the handshake fails, which in TLS 1.3 can show only
    // once the client reads.
    std::optional<Response> render(const Certificate *certificate, int version = 0) const {
        const ContextPtr ctx = context(certificate, version);
        Client client(server_->port(), ctx.get());
        if (!client.connected() || !client.send(post("/render", kBody))) return std::nullopt;
        return client.receive();
    }

    Certificate client_ca_;
    Certificate server_cert_;
    TlsFiles files_;
    TempDirectory ca_directory_;
    std::unique_ptr<RunningServer> server_;
};

TEST_F(ClientCertAuth, OnlyAValidCertificateMayRender) {
    const Certificate valid({"client"}, &client_ca_);
    const Certificate other_ca(ca_options("Other CA"));
    const Certificate wrong_ca({"client"}, &other_ca);
    CertificateOptions expired_options{"client"};
    expired_options.valid_from_seconds = -2 * 86400;
    expired_options.valid_for_seconds = 86400;
    const Certificate expired(expired_options, &client_ca_);
    CertificateOptions future_options{"client"};
    future_options.valid_from_seconds = 86400;
    const Certificate not_yet_valid(future_options, &client_ca_);
    const Certificate self_signed({"client"});
    CertificateOptions server_only_options{"client"};
    server_only_options.extensions = {{"extendedKeyUsage", "serverAuth"}};
    const Certificate server_only(server_only_options, &client_ca_);
    CertificateOptions no_signing_options{"client"};
    no_signing_options.extensions = {{"keyUsage", "critical,cRLSign"}};
    const Certificate no_signing(no_signing_options, &client_ca_);
    // A certificate the client CA signed, posing as a CA itself.
    CertificateOptions sub_ca_options{"client"};
    sub_ca_options.extensions = {{"keyUsage", "critical,keyCertSign"}};
    const Certificate not_a_ca(sub_ca_options, &client_ca_);
    const Certificate signed_by_leaf({"client"}, &not_a_ca);

    for (const int version : {TLS1_2_VERSION, TLS1_3_VERSION}) {
        const auto ok = render(&valid, version);
        ASSERT_TRUE(ok) << version;
        EXPECT_EQ(ok->status, 200) << version;
        EXPECT_EQ(ok->body, "Hello Ann");

        // A certificate that fails verification fails the handshake.
        for (const auto &[name, certificate] : std::vector<std::pair<std::string, const Certificate *>>{
                 {"wrong CA", &wrong_ca},
                 {"expired", &expired},
                 {"not yet valid", &not_yet_valid},
                 {"self-signed", &self_signed},
                 {"server use only", &server_only},
                 {"no signing key usage", &no_signing},
                 {"signed by a leaf", &signed_by_leaf},
             }) {
            EXPECT_FALSE(render(certificate, version)) << name << ", version " << version;
        }

        // No certificate at all: the handshake succeeds, and /render says 401.
        const auto refused = render(nullptr, version);
        ASSERT_TRUE(refused) << version;
        EXPECT_EQ(refused->status, 401);
        EXPECT_EQ(error_code(*refused), "unauthorized");
        EXPECT_EQ(refused->header("www-authenticate"), "");
    }
}

TEST_F(ClientCertAuth, WithoutACertificateOnlyRenderIsRefused) {
    const ContextPtr ctx = context(nullptr);
    Client client(server_->port(), ctx.get());
    ASSERT_TRUE(client.connected());
    for (const std::string path : {"/nothing-here", "/healthz", "/metrics"}) {
        ASSERT_TRUE(client.send(get(path)));
        const auto response = client.receive();
        ASSERT_TRUE(response) << path;
        EXPECT_EQ(response->status, path == "/nothing-here" ? 404 : 200) << path;
    }
    // Refused before the body is read, and closed.
    ASSERT_TRUE(client.send("POST /render HTTP/1.1\r\nHost: x\r\nContent-Length: 1000\r\n\r\n"));
    const auto response = client.receive();
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 401);
    EXPECT_TRUE(client.closed());
}

TEST_F(ClientCertAuth, ServesManyRequestsOnOneVerifiedConnection) {
    const Certificate valid({"client"}, &client_ca_);
    const ContextPtr ctx = context(&valid);
    Client client(server_->port(), ctx.get());
    ASSERT_TRUE(client.connected());
    for (int i = 0; i < 3; ++i) {
        ASSERT_TRUE(client.send(post("/render", kBody)));
        const auto response = client.receive();
        ASSERT_TRUE(response);
        EXPECT_EQ(response->status, 200);
    }
}

// Connects once, then again offering to resume the first session. The second
// handshake must succeed in full, without resuming, and render.
void expect_no_resumption(int port, SSL_CTX *context, const std::string &what) {
    using SessionPtr = std::unique_ptr<SSL_SESSION, decltype(&SSL_SESSION_free)>;
    SessionPtr session(nullptr, SSL_SESSION_free);
    {
        Client first(port, context);
        ASSERT_TRUE(first.connected()) << what;
        ASSERT_TRUE(first.send(post("/render", kBody))) << what;
        const auto response = first.receive();
        ASSERT_TRUE(response) << what;
        EXPECT_EQ(response->status, 200) << what;
        session.reset(SSL_get1_session(first.ssl()));
        ASSERT_TRUE(session) << what;
        // In TLS 1.3, no ticket is sent to resume with.
        if (SSL_version(first.ssl()) == TLS1_3_VERSION) {
            EXPECT_FALSE(SSL_SESSION_is_resumable(session.get())) << what;
        }
    }
    Client second(port, context, session.get());
    ASSERT_TRUE(second.connected()) << what;
    EXPECT_FALSE(SSL_session_reused(second.ssl())) << what;
    ASSERT_TRUE(second.send(post("/render", kBody))) << what;
    const auto response = second.receive();
    ASSERT_TRUE(response) << what;
    EXPECT_EQ(response->status, 200) << what;
}

TEST_F(ClientCertAuth, SessionsAreNeverResumed) {
    const Certificate valid({"client"}, &client_ca_);
    for (const int version : {TLS1_2_VERSION, TLS1_3_VERSION}) {
        const ContextPtr ctx = context(&valid, version);
        SSL_CTX_set_session_cache_mode(ctx.get(), SSL_SESS_CACHE_CLIENT);
        expect_no_resumption(server_->port(), ctx.get(), "client-cert, version " + std::to_string(version));
    }
}

TEST(Tls, SessionsAreNeverResumedWithoutAuth) {
    const Certificate certificate;
    const TlsFiles files(certificate);
    RunningServer server(files.config());
    for (const int version : {TLS1_2_VERSION, TLS1_3_VERSION}) {
        const ContextPtr ctx = client_context(certificate, version, version);
        SSL_CTX_set_session_cache_mode(ctx.get(), SSL_SESS_CACHE_CLIENT);
        expect_no_resumption(server.port(), ctx.get(), "no auth, version " + std::to_string(version));
    }
}

} // namespace
