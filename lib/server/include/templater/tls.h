#pragma once

#include <stdexcept>
#include <string>

namespace templater {

// A certificate or key that cannot be used.
class TlsError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Checks that the PEM certificate chain and the unencrypted PEM private key
// load, and that the key belongs to the certificate. Throws TlsError saying
// which does not, and why. Never asks for a passphrase.
void check_tls_files(const std::string &cert_file, const std::string &key_file);

} // namespace templater
