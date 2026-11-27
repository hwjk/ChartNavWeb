#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace chartnav {

// PEM material for the LAN HTTPS listener. The leaf is reissued on every
// start so newly assigned LAN addresses are always covered; the local CA is
// kept stable so a phone only has to trust it once.
struct TlsCertificate {
    bool valid = false;
    std::string certChainPem;  // leaf first, then the local CA
    std::string privateKeyPem;
    std::string caPem;
    std::string caSha256;
    std::string leafSha256;
    std::string leafNotAfter;  // YYYY-MM-DD
    std::vector<std::string> sans;
    std::string warning;
};

// Loads ca.crt/ca.key from certDir when usable, otherwise creates them, and
// always writes a freshly signed server.crt/server.key pair. Returns valid
// false with a human-readable error when no certificate could be produced.
TlsCertificate ensureLocalCertificates(const std::filesystem::path& certDir,
                                       std::string& error);

}  // namespace chartnav