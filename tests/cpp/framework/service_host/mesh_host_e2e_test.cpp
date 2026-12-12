#include "realmmesh/service_host/mesh_host.hpp"

#include "realmmesh/edge/edge_runtime.hpp"
#include "realmmesh/network/tcp/tcp_listener.hpp"
#include "realmmesh/test_support/mongod_process.hpp"
#include "realmmesh/test_support/temporary_directory.hpp"
#include "test_service_modules.hpp"

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdint>
#include <cstdlib>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

namespace realm::service_host {
namespace {

class ScopedTlsEnvironment final {
public:
    ScopedTlsEnvironment() {
        EXPECT_EQ(
            ::setenv(
                "REALMMESH_TLS_CERTIFICATE_FILE",
                REALMMESH_TEST_TLS_CERTIFICATE,
                1),
            0);
        EXPECT_EQ(
            ::setenv(
                "REALMMESH_TLS_PRIVATE_KEY_FILE",
                REALMMESH_TEST_TLS_PRIVATE_KEY,
                1),
            0);
        EXPECT_EQ(
            ::setenv(
                "REALMMESH_SESSION_TICKET_KEY",
                "0102030405060708090a0b0c0d0e0f10"
                "1112131415161718191a1b1c1d1e1f20",
                1),
            0);
        EXPECT_EQ(
            ::setenv(
                "REALMMESH_IDENTITY_KEY_SEED",
                "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
                1),
            0);
        EXPECT_EQ(
            ::setenv(
                "REALMMESH_ADMISSION_GRANT_PUBLIC_KEY",
                "207a067892821e25d770f1fba0c47c11ff4b813e54162ece9eb839e076231ab6",
                1),
            0);
        EXPECT_EQ(
            ::setenv(
                "REALMMESH_ADMISSION_CONSUMPTION_DIGEST_KEY",
                "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210",
                1),
            0);
    }
    ~ScopedTlsEnvironment() {
        static_cast<void>(::unsetenv("REALMMESH_TLS_CERTIFICATE_FILE"));
        static_cast<void>(::unsetenv("REALMMESH_TLS_PRIVATE_KEY_FILE"));
        static_cast<void>(::unsetenv("REALMMESH_SESSION_TICKET_KEY"));
        static_cast<void>(::unsetenv("REALMMESH_IDENTITY_KEY_SEED"));
        static_cast<void>(::unsetenv("REALMMESH_ADMISSION_GRANT_PUBLIC_KEY"));
        static_cast<void>(
            ::unsetenv("REALMMESH_ADMISSION_CONSUMPTION_DIGEST_KEY"));
    }
};

[[nodiscard]] bool tcp_port_accepts_connections(std::uint16_t port) {
    const int descriptor = ::socket(AF_INET, SOCK_STREAM, 0);
    if (descriptor < 0) return false;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const bool connected = ::connect(
                               descriptor,
                               reinterpret_cast<const sockaddr*>(&address),
                               sizeof(address)) == 0;
    ::close(descriptor);
    return connected;
}

[[nodiscard]] std::string read_file(const std::filesystem::path& path) {
    std::ifstream input(path);
    return std::string(
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>());
}

[[nodiscard]] bool write_file(
    const std::filesystem::path& path, std::string_view contents) {
    std::ofstream output(path, std::ios::trunc);
    output << contents;
    return static_cast<bool>(output);
}

[[nodiscard]] std::string replace_all(
    std::string contents, std::string_view from, std::string_view to) {
    for (auto position = contents.find(from); position != std::string::npos;
         position = contents.find(from, position + to.size())) {
        contents.replace(position, from.size(), to);
    }
    return contents;
}

[[nodiscard]] std::vector<std::uint16_t> unused_tcp_ports(std::size_t count) {
    std::vector<std::unique_ptr<network::TcpListener>> listeners;
    std::vector<std::uint16_t> ports;
    listeners.reserve(count);
    ports.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        listeners.push_back(
            std::make_unique<network::TcpListener>("127.0.0.1", 0));
        ports.push_back(listeners.back()->local_port());
    }
    return ports;
}

void use_free_ports(
    const std::filesystem::path& root,
    std::uint16_t realm_port,
    std::uint16_t gateway_port) {
    const auto realm_path = root / "services" / "realm.lua";
    auto realm = read_file(realm_path);
    realm = replace_all(realm, "listen_port = 7100",
                        "listen_port = " + std::to_string(realm_port));
    realm = replace_all(realm, "metrics_port = 9102", "metrics_port = 0");
    ASSERT_TRUE(write_file(realm_path, realm));

    const auto gateway_path = root / "services" / "gateway.lua";
    auto gateway = read_file(gateway_path);
    gateway = replace_all(gateway, "listen_port = 8000",
                          "listen_port = " + std::to_string(gateway_port));
    gateway = replace_all(gateway, "downstream_port = 7100",
                          "downstream_port = " + std::to_string(realm_port));
    gateway = replace_all(gateway, "metrics_port = 9103", "metrics_port = 0");
    ASSERT_TRUE(write_file(gateway_path, gateway));
}

[[nodiscard]] bool copy_configs_with_discovery_disabled(
    const std::filesystem::path& source, const std::filesystem::path& target) {
    std::error_code error;
    std::filesystem::create_directories(target / "common", error);
    if (error) return false;
    std::filesystem::create_directories(target / "services", error);
    if (error) return false;
    std::filesystem::copy(
        source / "common",
        target / "common",
        std::filesystem::copy_options::recursive,
        error);
    if (error) return false;
    std::filesystem::copy(
        source / "services",
        target / "services",
        std::filesystem::copy_options::recursive,
        error);
    if (error) return false;
    std::filesystem::copy_file(
        source / "main.config", target / "main.config", error);
    if (error) return false;

    auto contents = read_file(target / "common" / "discovery.lua");
    constexpr std::string_view enabled_true = "enabled = true";
    for (auto position = contents.find(enabled_true);
         position != std::string::npos;
         position = contents.find(enabled_true)) {
        contents.replace(position, enabled_true.size(), "enabled = false");
    }
    if (contents.find("enabled = false") == std::string::npos) return false;
    std::ofstream output(target / "common" / "discovery.lua", std::ios::trunc);
    output << contents;
    if (!output) return false;

    realm::test_support::point_player_data_at(
        target,
        realm::test_support::MongodProcess::shared(),
        realm::test_support::MongodProcess::fresh_database());
    return true;
}

TEST(MeshHostE2ETest, AllInOneStartsAndStopsCleanly) {
    const ScopedTlsEnvironment tls_environment;
    const std::filesystem::path source = REALMMESH_SOURCE_DIR "/configs";
    const test_support::TemporaryDirectory scratch("mesh-host-e2e-");
    ASSERT_TRUE(copy_configs_with_discovery_disabled(source, scratch.path()));

    const auto ports = unused_tcp_ports(2);
    const auto realm_port = ports.at(0);
    const auto gateway_port = ports.at(1);
    use_free_ports(scratch.path(), realm_port, gateway_port);

    const std::vector<ServiceSpec> specs{
        {"realm", {}, false},
        {"gateway", {"realm"}, true},
    };
    MeshHost mesh(scratch.path(), specs, mesh_host::game_service_modules());
    ASSERT_TRUE(mesh.start_all());
    EXPECT_TRUE(mesh.entry_ready());
    EXPECT_TRUE(tcp_port_accepts_connections(realm_port));

    std::string metrics_text;
    for (int attempt = 0; attempt < 1000; ++attempt) {
        mesh.tick();
        metrics_text = mesh.service("gateway").prometheus_metrics();
        if (metrics_text.find("edge_sessions{stage=") != std::string::npos) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    const auto sessions_at = metrics_text.find("edge_sessions{stage=");
    const auto ready_at =
        metrics_text.find("# TYPE realmmesh_service_ready gauge");
    ASSERT_NE(ready_at, std::string::npos);
    ASSERT_NE(sessions_at, std::string::npos);
    EXPECT_TRUE(sessions_at < ready_at);
    EXPECT_NE(
        metrics_text.find("edge_budget{kind=\"conn_free\"}"),
        std::string::npos);

    mesh.shutdown();
    EXPECT_FALSE(test_modules::edge_runtime(mesh.service("realm")).running());
}

}
}
