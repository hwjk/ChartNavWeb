#include "server/TlsCertificate.h"

#include "server/NetworkInfo.h"

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecp.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/oid.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>
#include <mbedtls/x509_crt.h>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <memory>
#include <system_error>
#include <vector>

namespace chartnav {
namespace {

constexpr const char* kCaSubject = "CN=ChartNav Web Local CA,O=ChartNav,C=CN";
constexpr const char* kLeafSubject = "CN=ChartNav Web,O=ChartNav,C=CN";

struct Entropy {
    mbedtls_entropy_context ctx;
    Entropy() { mbedtls_entropy_init(&ctx); }
    ~Entropy() { mbedtls_entropy_free(&ctx); }
    Entropy(const Entropy&) = delete;
    Entropy& operator=(const Entropy&) = delete;
};

struct Drbg {
    mbedtls_ctr_drbg_context ctx;
    Drbg() { mbedtls_ctr_drbg_init(&ctx); }
    ~Drbg() { mbedtls_ctr_drbg_free(&ctx); }
    Drbg(const Drbg&) = delete;
    Drbg& operator=(const Drbg&) = delete;
};

struct Pk {
    mbedtls_pk_context ctx;
    Pk() { mbedtls_pk_init(&ctx); }
    ~Pk() { mbedtls_pk_free(&ctx); }
    Pk(const Pk&) = delete;
    Pk& operator=(const Pk&) = delete;
};

struct CrtWriter {
    mbedtls_x509write_cert ctx;
    CrtWriter() { mbedtls_x509write_crt_init(&ctx); }
    ~CrtWriter() { mbedtls_x509write_crt_free(&ctx); }
    CrtWriter(const CrtWriter&) = delete;
    CrtWriter& operator=(const CrtWriter&) = delete;
};

struct X509 {
    mbedtls_x509_crt ctx;
    X509() { mbedtls_x509_crt_init(&ctx); }
    ~X509() { mbedtls_x509_crt_free(&ctx); }
    X509(const X509&) = delete;
    X509& operator=(const X509&) = delete;
};

std::string mbedError(int code) {
    char text[160] = {};
    mbedtls_strerror(code, text, sizeof(text));
    return std::string(text) + " (-0x" +
           [](int value) {
               char hex[16];
               std::snprintf(hex, sizeof(hex), "%04X", static_cast<unsigned>(value < 0 ? -value : value));
               return std::string(hex);
           }(code) + ")";
}

bool readFile(const std::filesystem::path& path, std::string& out) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    out.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    return !out.empty();
}

bool writeFile(const std::filesystem::path& path, const std::string& content) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) return false;
    output.write(content.data(), static_cast<std::streamsize>(content.size()));
    return output.good();
}

std::string utcStamp(std::time_t when, const char* format) {
    std::tm tm{};
    gmtime_s(&tm, &when);
    char buffer[32] = {};
    std::strftime(buffer, sizeof(buffer), format, &tm);
    return buffer;
}

template <std::size_t N>
std::string pemBufferToString(const std::array<unsigned char, N>& buffer) {
    return std::string(reinterpret_cast<const char*>(buffer.data()));
}

std::string fingerprint(const unsigned char* data, std::size_t size) {
    unsigned char digest[32] = {};
    if (mbedtls_sha256(data, size, digest, 0) != 0) return {};
    std::string out;
    out.reserve(95);
    char part[4] = {};
    for (std::size_t i = 0; i < sizeof(digest); ++i) {
        std::snprintf(part, sizeof(part), "%02X", digest[i]);
        if (!out.empty()) out.push_back(':');
        out.append(part, 2);
    }
    return out;
}

std::string computerDnsName() {
    wchar_t wide[256] = {};
    DWORD length = static_cast<DWORD>(std::size(wide));
    if (!GetComputerNameExW(ComputerNameDnsHostname, wide, &length)) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(length), nullptr, 0,
                                          nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string text(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(length), text.data(), bytes, nullptr,
                        nullptr);
    for (const char c : text) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '.';
        if (!ok) return {};
    }
    return text;
}

int generateKey(Pk& key, Drbg& drbg, std::string& error) {
    int rc = mbedtls_pk_setup(&key.ctx, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
    if (rc != 0) {
        error = "无法创建私钥: " + mbedError(rc);
        return rc;
    }
    rc = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(key.ctx),
                             mbedtls_ctr_drbg_random, &drbg.ctx);
    if (rc != 0) {
        error = "无法生成私钥: " + mbedError(rc);
    }
    return rc;
}

bool writeKeyPem(Pk& key, std::string& pem, std::string& error) {
    std::array<unsigned char, 8192> buffer{};
    const int rc = mbedtls_pk_write_key_pem(&key.ctx, buffer.data(), buffer.size());
    if (rc != 0) {
        error = "无法导出私钥: " + mbedError(rc);
        return false;
    }
    pem = pemBufferToString(buffer);
    return true;
}

bool buildSanNodes(std::vector<mbedtls_x509_san_list>& nodes,
                   std::vector<std::string>& dnsNames,
                   std::vector<std::array<unsigned char, 4>>& ipBytes,
                   std::vector<std::string>& labels) {
    dnsNames.clear();
    ipBytes.clear();
    labels.clear();

    dnsNames.emplace_back("localhost");
    const std::string host = computerDnsName();
    if (!host.empty()) {
        dnsNames.push_back(host);
    }
    std::vector<std::string> ips;
    ips.emplace_back("127.0.0.1");
    for (const auto& address : localIPv4Addresses()) {
        if (std::find(ips.begin(), ips.end(), address) == ips.end()) {
            ips.push_back(address);
        }
    }
    for (const auto& address : ips) {
        std::array<unsigned char, 4> bytes{};
        if (InetPtonA(AF_INET, address.c_str(), bytes.data()) != 1) continue;
        ipBytes.push_back(bytes);
        labels.push_back(address);
    }
    for (const auto& name : dnsNames) {
        labels.push_back(name);
    }

    nodes.assign(dnsNames.size() + ipBytes.size(), mbedtls_x509_san_list{});
    std::size_t index = 0;
    for (const auto& bytes : ipBytes) {
        auto& node = nodes[index];
        node.node.type = MBEDTLS_X509_SAN_IP_ADDRESS;
        node.node.san.unstructured_name.p =
            const_cast<unsigned char*>(reinterpret_cast<const unsigned char*>(bytes.data()));
        node.node.san.unstructured_name.len = bytes.size();
        node.next = index + 1 < nodes.size() ? &nodes[index + 1] : nullptr;
        ++index;
    }
    for (const auto& name : dnsNames) {
        auto& node = nodes[index];
        node.node.type = MBEDTLS_X509_SAN_DNS_NAME;
        node.node.san.unstructured_name.p =
            reinterpret_cast<unsigned char*>(const_cast<char*>(name.data()));
        node.node.san.unstructured_name.len = name.size();
        node.next = index + 1 < nodes.size() ? &nodes[index + 1] : nullptr;
        ++index;
    }
    return !nodes.empty();
}

bool createCa(Pk& caKey, std::string& caPem, std::string& caKeyPem, Drbg& drbg,
              std::string& error) {
    if (generateKey(caKey, drbg, error) != 0) return false;

    CrtWriter writer;
    mbedtls_x509write_crt_set_version(&writer.ctx, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_subject_key(&writer.ctx, &caKey.ctx);
    mbedtls_x509write_crt_set_issuer_key(&writer.ctx, &caKey.ctx);
    int rc = mbedtls_x509write_crt_set_subject_name(&writer.ctx, kCaSubject);
    if (rc == 0) rc = mbedtls_x509write_crt_set_issuer_name(&writer.ctx, kCaSubject);

    unsigned char serial[16] = {};
    if (rc == 0) rc = mbedtls_ctr_drbg_random(&drbg.ctx, serial, sizeof(serial));
    if (rc == 0) {
        serial[0] = static_cast<unsigned char>((serial[0] & 0x7F) | 0x01);
        rc = mbedtls_x509write_crt_set_serial_raw(&writer.ctx, serial, sizeof(serial));
    }

    const std::time_t now = std::time(nullptr);
    const std::string notBefore = utcStamp(now - 86400, "%Y%m%d%H%M%S");
    const std::string notAfter = utcStamp(now + 3650LL * 86400, "%Y%m%d%H%M%S");
    if (rc == 0) {
        rc = mbedtls_x509write_crt_set_validity(&writer.ctx, notBefore.c_str(),
                                                notAfter.c_str());
    }
    if (rc == 0) rc = mbedtls_x509write_crt_set_basic_constraints(&writer.ctx, 1, 0);
    if (rc == 0) {
        rc = mbedtls_x509write_crt_set_key_usage(
            &writer.ctx, MBEDTLS_X509_KU_DIGITAL_SIGNATURE | MBEDTLS_X509_KU_KEY_CERT_SIGN |
                             MBEDTLS_X509_KU_CRL_SIGN);
    }
    mbedtls_x509write_crt_set_md_alg(&writer.ctx, MBEDTLS_MD_SHA256);

    std::array<unsigned char, 8192> buffer{};
    if (rc == 0) {
        rc = mbedtls_x509write_crt_pem(&writer.ctx, buffer.data(), buffer.size(),
                                       mbedtls_ctr_drbg_random, &drbg.ctx);
    }
    if (rc != 0) {
        error = "无法生成本机 CA 证书: " + mbedError(rc);
        return false;
    }
    caPem = pemBufferToString(buffer);
    if (!writeKeyPem(caKey, caKeyPem, error)) return false;
    return true;
}

bool createLeaf(Pk& caKey, const std::string& caPem, Pk& leafKey, std::string& chainPem,
                std::string& leafKeyPem, std::vector<std::string>& sans, std::string& error,
                Drbg& drbg) {
    if (generateKey(leafKey, drbg, error) != 0) return false;

    CrtWriter writer;
    mbedtls_x509write_crt_set_version(&writer.ctx, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_subject_key(&writer.ctx, &leafKey.ctx);
    mbedtls_x509write_crt_set_issuer_key(&writer.ctx, &caKey.ctx);
    int rc = mbedtls_x509write_crt_set_subject_name(&writer.ctx, kLeafSubject);
    if (rc == 0) rc = mbedtls_x509write_crt_set_issuer_name(&writer.ctx, kCaSubject);

    unsigned char serial[16] = {};
    if (rc == 0) rc = mbedtls_ctr_drbg_random(&drbg.ctx, serial, sizeof(serial));
    if (rc == 0) {
        serial[0] = static_cast<unsigned char>((serial[0] & 0x7F) | 0x01);
        rc = mbedtls_x509write_crt_set_serial_raw(&writer.ctx, serial, sizeof(serial));
    }

    const std::time_t now = std::time(nullptr);
    const std::string notBefore = utcStamp(now - 86400, "%Y%m%d%H%M%S");
    const std::string notAfter = utcStamp(now + 800LL * 86400, "%Y%m%d%H%M%S");
    if (rc == 0) {
        rc = mbedtls_x509write_crt_set_validity(&writer.ctx, notBefore.c_str(),
                                                notAfter.c_str());
    }
    if (rc == 0) rc = mbedtls_x509write_crt_set_basic_constraints(&writer.ctx, 0, -1);
    if (rc == 0) {
        rc = mbedtls_x509write_crt_set_key_usage(&writer.ctx,
                                                 MBEDTLS_X509_KU_DIGITAL_SIGNATURE);
    }
    if (rc == 0) {
        mbedtls_asn1_sequence serverAuth{};
        serverAuth.buf.tag = MBEDTLS_ASN1_OID;
        serverAuth.buf.p = reinterpret_cast<unsigned char*>(
            const_cast<char*>(MBEDTLS_OID_SERVER_AUTH));
        serverAuth.buf.len = MBEDTLS_OID_SIZE(MBEDTLS_OID_SERVER_AUTH);
        rc = mbedtls_x509write_crt_set_ext_key_usage(&writer.ctx, &serverAuth);
    }

    std::vector<mbedtls_x509_san_list> nodes;
    std::vector<std::string> dnsNames;
    std::vector<std::array<unsigned char, 4>> ipBytes;
    if (rc == 0) {
        if (!buildSanNodes(nodes, dnsNames, ipBytes, sans)) {
            error = "没有可用于证书的局域网地址";
            return false;
        }
        rc = mbedtls_x509write_crt_set_subject_alternative_name(&writer.ctx, nodes.data());
    }
    mbedtls_x509write_crt_set_md_alg(&writer.ctx, MBEDTLS_MD_SHA256);

    std::array<unsigned char, 8192> buffer{};
    if (rc == 0) {
        rc = mbedtls_x509write_crt_pem(&writer.ctx, buffer.data(), buffer.size(),
                                       mbedtls_ctr_drbg_random, &drbg.ctx);
    }
    if (rc != 0) {
        error = "无法生成 HTTPS 服务器证书: " + mbedError(rc);
        return false;
    }
    chainPem = pemBufferToString(buffer);
    if (!caPem.empty()) {
        chainPem += caPem;
    }
    if (!writeKeyPem(leafKey, leafKeyPem, error)) return false;
    return true;
}

}  // namespace

TlsCertificate ensureLocalCertificates(const std::filesystem::path& certDir,
                                       std::string& error) {
    error.clear();
    TlsCertificate result;

    std::error_code ec;
    std::filesystem::create_directories(certDir, ec);
    if (ec) {
        error = "无法创建证书目录: " + ec.message();
        return result;
    }

    Entropy entropy;
    Drbg drbg;
    const char* personalization = "chartnav-web-tls";
    int rc = mbedtls_ctr_drbg_seed(&drbg.ctx, mbedtls_entropy_func, &entropy.ctx,
                                   reinterpret_cast<const unsigned char*>(personalization),
                                   std::strlen(personalization));
    if (rc != 0) {
        error = "无法初始化随机数: " + mbedError(rc);
        return result;
    }

    const std::filesystem::path caPath = certDir / "ca.crt";
    const std::filesystem::path caKeyPath = certDir / "ca.key";
    Pk caKey;
    std::string caPem;
    std::string caKeyPem;
    std::string loadError;

    std::string storedCa;
    std::string storedCaKey;
    if (readFile(caPath, storedCa) && readFile(caKeyPath, storedCaKey)) {
        X509 parsed;
        const int certRc = mbedtls_x509_crt_parse(
            &parsed.ctx, reinterpret_cast<const unsigned char*>(storedCa.c_str()),
            storedCa.size() + 1);
        const int keyRc = mbedtls_pk_parse_key(
            &caKey.ctx, reinterpret_cast<const unsigned char*>(storedCaKey.c_str()),
            storedCaKey.size() + 1, nullptr, 0, mbedtls_ctr_drbg_random, &drbg.ctx);
        if (certRc == 0 && keyRc == 0 &&
            mbedtls_pk_can_do(&caKey.ctx, MBEDTLS_PK_ECKEY)) {
            caPem = std::move(storedCa);
            caKeyPem = std::move(storedCaKey);
        } else {
            loadError = "现有 CA 证书无法读取，将重新生成";
            mbedtls_pk_free(&caKey.ctx);
            mbedtls_pk_init(&caKey.ctx);
        }
    }

    if (caPem.empty() || caKeyPem.empty()) {
        caPem.clear();
        caKeyPem.clear();
        if (!createCa(caKey, caPem, caKeyPem, drbg, error)) {
            return result;
        }
        writeFile(caPath, caPem);
        writeFile(caKeyPath, caKeyPem);
    }

    Pk leafKey;
    std::string chainPem;
    std::string leafKeyPem;
    std::vector<std::string> sans;
    if (!createLeaf(caKey, caPem, leafKey, chainPem, leafKeyPem, sans, error, drbg)) {
        return result;
    }

    X509 leafChain;
    X509 caCert;
    std::string leafFingerprint;
    if (mbedtls_x509_crt_parse(&leafChain.ctx,
                               reinterpret_cast<const unsigned char*>(chainPem.c_str()),
                               chainPem.size() + 1) == 0 &&
        mbedtls_x509_crt_parse(&caCert.ctx,
                               reinterpret_cast<const unsigned char*>(caPem.c_str()),
                               caPem.size() + 1) == 0) {
        leafFingerprint = fingerprint(leafChain.ctx.raw.p, leafChain.ctx.raw.len);
        result.caSha256 = fingerprint(caCert.ctx.raw.p, caCert.ctx.raw.len);
    }

    writeFile(certDir / "server.crt", chainPem);
    writeFile(certDir / "server.key", leafKeyPem);

    result.valid = true;
    result.certChainPem = std::move(chainPem);
    result.privateKeyPem = std::move(leafKeyPem);
    result.caPem = std::move(caPem);
    result.leafSha256 = std::move(leafFingerprint);
    result.leafNotAfter = utcStamp(std::time(nullptr) + 800LL * 86400, "%Y-%m-%d");
    result.sans = std::move(sans);
    if (!loadError.empty()) {
        result.warning = loadError;
    }
    return result;
}

}  // namespace chartnav