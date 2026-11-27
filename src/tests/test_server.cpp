#include "tests/TestHarness.h"
#include "tests/Tests.h"

#include "core/TelemetryIpc.h"
#include "server/TlsCertificate.h"
#include "server/WebConfig.h"

#include <mbedtls/x509_crt.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace {

std::filesystem::path makeTempDir(const char* tag) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    std::error_code ec;
    const auto dir = std::filesystem::temp_directory_path(ec) /
                     (std::string("chartnav-test-") + tag + "-" + std::to_string(stamp));
    std::filesystem::create_directories(dir, ec);
    return dir;
}

bool writeText(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    return out.good();
}

std::size_t countPemCertificates(const std::string& pem) {
    std::size_t count = 0;
    std::size_t pos = 0;
    const std::string marker = "-----BEGIN CERTIFICATE-----";
    while ((pos = pem.find(marker, pos)) != std::string::npos) {
        ++count;
        pos += marker.size();
    }
    return count;
}

bool contains(const std::vector<std::string>& values, const std::string& needle) {
    for (const auto& value : values) {
        if (value == needle) return true;
    }
    return false;
}

void testTlsCertificates() {
    const auto root = makeTempDir("tls");
    const auto certDir = root / "certs";
    std::string error;
    const chartnav::TlsCertificate first = chartnav::ensureLocalCertificates(certDir, error);

    CHECK(error.empty());
    CHECK(first.valid);
    CHECK(!first.certChainPem.empty());
    CHECK(!first.privateKeyPem.empty());
    CHECK(!first.caPem.empty());
    CHECK_EQ(countPemCertificates(first.certChainPem), 2u);
    CHECK_EQ(first.caSha256.size(), 95u);
    CHECK_EQ(first.leafSha256.size(), 95u);
    CHECK_EQ(first.leafNotAfter.size(), 10u);
    CHECK(contains(first.sans, "localhost"));
    CHECK(contains(first.sans, "127.0.0.1"));
    CHECK(std::filesystem::exists(certDir / "ca.crt"));
    CHECK(std::filesystem::exists(certDir / "ca.key"));
    CHECK(std::filesystem::exists(certDir / "server.crt"));
    CHECK(std::filesystem::exists(certDir / "server.key"));

    mbedtls_x509_crt chain;
    mbedtls_x509_crt_init(&chain);
    mbedtls_x509_crt ca;
    mbedtls_x509_crt_init(&ca);
    const int chainRc = mbedtls_x509_crt_parse(
        &chain, reinterpret_cast<const unsigned char*>(first.certChainPem.c_str()),
        first.certChainPem.size() + 1);
    const int caRc = mbedtls_x509_crt_parse(
        &ca, reinterpret_cast<const unsigned char*>(first.caPem.c_str()), first.caPem.size() + 1);
    CHECK_EQ(chainRc, 0);
    CHECK_EQ(caRc, 0);
    CHECK(chain.next != nullptr);
    CHECK(chain.next->next == nullptr);

    std::uint32_t flags = 0xFFFFFFFF;
    const int verifyRc =
        mbedtls_x509_crt_verify(&chain, &ca, nullptr, "localhost", &flags, nullptr, nullptr);
    CHECK_EQ(verifyRc, 0);
    CHECK_EQ(flags, 0u);
    mbedtls_x509_crt_free(&chain);
    mbedtls_x509_crt_free(&ca);

    std::string reuseError;
    const chartnav::TlsCertificate second = chartnav::ensureLocalCertificates(certDir, reuseError);
    CHECK(reuseError.empty());
    CHECK(second.valid);
    CHECK_EQ(second.caSha256, first.caSha256);
    CHECK(second.leafSha256 != first.leafSha256);

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

void testWebConfigDefaults() {
    const auto root = makeTempDir("webconfig");
    const chartnav::WebConfig defaults =
        chartnav::defaultWebConfig(root / "plugin", root / "pdfium.dll");
    CHECK(defaults.https);
    CHECK_EQ(defaults.httpsPort, 8443);
    CHECK_EQ(defaults.ipcPort, 9555);
    CHECK(!defaults.httpLocalOnly);

    const auto configPath = root / "Data" / "config.json";
    chartnav::WebConfig loaded = defaults;
    std::string error;
    CHECK(chartnav::loadWebConfigFile(configPath, loaded, error));
    CHECK(error.empty());
    CHECK(std::filesystem::exists(configPath));

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

void testWebConfigParsing() {
    const auto root = makeTempDir("webconfig-parse");
    const chartnav::WebConfig defaults =
        chartnav::defaultWebConfig(root / "plugin", root / "pdfium.dll");
    const auto configPath = root / "Data" / "config.json";
    CHECK(writeText(configPath,
                    R"({"port": 9010, "bind": "127.0.0.1", "https": false,)"
                    R"( "https_port": 9443, "ipc_port": 9666, "http_local_only": false,)"
                    R"( "chart_cache_mb": 4096, "max_chart_width": 100})"));

    chartnav::WebConfig parsed = defaults;
    std::string error;
    CHECK(chartnav::loadWebConfigFile(configPath, parsed, error));
    CHECK_EQ(parsed.port, 9010);
    CHECK_EQ(parsed.bindAddress, std::string("127.0.0.1"));
    CHECK(!parsed.https);
    CHECK_EQ(parsed.httpsPort, 9443);
    CHECK_EQ(parsed.ipcPort, 9666);
    CHECK(!parsed.httpLocalOnly);
    CHECK_EQ(parsed.chartCacheMb, 512);
    CHECK_EQ(parsed.maxChartWidth, 1024);

    CHECK(writeText(configPath, R"({"ipc_port": 70000})"));
    chartnav::WebConfig badIpc = defaults;
    error.clear();
    CHECK(!chartnav::loadWebConfigFile(configPath, badIpc, error));
    CHECK_EQ(badIpc.ipcPort, 9555);
    CHECK(!error.empty());

    CHECK(writeText(configPath, R"({"port": 70000})"));
    chartnav::WebConfig invalid = defaults;
    error.clear();
    CHECK(!chartnav::loadWebConfigFile(configPath, invalid, error));
    CHECK_EQ(invalid.port, defaults.port);
    CHECK(!error.empty());

    CHECK(writeText(configPath, "{ not json"));
    chartnav::WebConfig broken = defaults;
    error.clear();
    CHECK(!chartnav::loadWebConfigFile(configPath, broken, error));
    CHECK(!error.empty());

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

void testTelemetryIpc() {
    const auto root = makeTempDir("ipc");
    const auto dataDir = root / "Data";
    CHECK_EQ(chartnav::loadTelemetryPort(dataDir), chartnav::kDefaultTelemetryPort);

    CHECK(writeText(dataDir / "config.json", R"({"ipc_port": 9666})"));
    CHECK_EQ(chartnav::loadTelemetryPort(dataDir), 9666);

    CHECK(writeText(dataDir / "config.json", R"({"ipc_port": 70000})"));
    CHECK_EQ(chartnav::loadTelemetryPort(dataDir), chartnav::kDefaultTelemetryPort);

    CHECK(writeText(dataDir / "config.json", "{ not json"));
    CHECK_EQ(chartnav::loadTelemetryPort(dataDir), chartnav::kDefaultTelemetryPort);

    char field[8] = {};
    chartnav::setTelemetryIcao(field, "ZBAA");
    CHECK_EQ(chartnav::telemetryIcao(field), std::string("ZBAA"));
    chartnav::setTelemetryIcao(field, "TOOLONGICAO");
    CHECK_EQ(chartnav::telemetryIcao(field), std::string("TOOLONG"));
    const char control[8] = {'Z', 'B', '\x01', 'A', 'A', '\0', '\0', '\0'};
    CHECK_EQ(chartnav::telemetryIcao(control), std::string("ZBAA"));

    chartnav::TelemetryPacket packet{};
    packet.valid = 1;
    packet.latitude = 39.5093;
    packet.longitude = 116.4109;
    packet.headingTrueDeg = 178.5f;
    packet.groundspeedMps = 12.25f;
    packet.aglFeet = 7.0f;
    chartnav::setTelemetryIcao(packet.nearestIcao, "ZBAD");
    packet.nearestDistanceNm = 2.5f;
    chartnav::setTelemetryIcao(packet.fmsDestination, "ZBAA");

    chartnav::AircraftSnapshot snapshot;
    CHECK(chartnav::telemetryPacketToSnapshot(packet, snapshot));
    CHECK(snapshot.valid);
    CHECK_NEAR(snapshot.latitude, 39.5093, 1e-9);
    CHECK_NEAR(snapshot.longitude, 116.4109, 1e-9);
    CHECK_NEAR(snapshot.headingTrueDeg, 178.5f, 1e-4);
    CHECK_EQ(snapshot.nearestIcao, std::string("ZBAD"));
    CHECK_EQ(snapshot.fmsDestination, std::string("ZBAA"));

    packet.magic = 0;
    CHECK(!chartnav::telemetryPacketToSnapshot(packet, snapshot));
    packet.magic = chartnav::kTelemetryMagic;
    packet.packetBytes = 0;
    CHECK(!chartnav::telemetryPacketToSnapshot(packet, snapshot));
    packet.packetBytes = sizeof(chartnav::TelemetryPacket);
    packet.latitude = 999.0;
    CHECK(chartnav::telemetryPacketToSnapshot(packet, snapshot));
    CHECK(!snapshot.valid);

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

}  // namespace

void runServerTests() {
    testTlsCertificates();
    testWebConfigDefaults();
    testWebConfigParsing();
    testTelemetryIpc();
}