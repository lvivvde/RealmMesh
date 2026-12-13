#include "realmmesh/service_host/mesh_host.hpp"

#include "realmmesh/edge/edge_runtime.hpp"
#include "realmmesh/network/transport/transport_capabilities.hpp"
#include "realmmesh/test_support/etcd_process.hpp"
#include "realmmesh/test_support/gateway_ports.hpp"
#include "realmmesh/test_support/mongod_process.hpp"
#include "realmmesh/test_support/temporary_directory.hpp"
#include "test_service_modules.hpp"

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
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

class GatewayUdpConflict final {
public:
    GatewayUdpConflict() = default;
    ~GatewayUdpConflict() { if (socket_ >= 0) ::close(socket_); }
    GatewayUdpConflict(const GatewayUdpConflict&) = delete;
    GatewayUdpConflict& operator=(const GatewayUdpConflict&) = delete;

    [[nodiscard]] std::uint16_t reserve_gateway_port(
        test_support::LoopbackPortReservations& tcp) {
        if (!network::platform_transport_capabilities().quic) return tcp.reserve();
        socket_ = ::socket(AF_INET6, SOCK_DGRAM, 0);
        if (socket_ < 0 || ::fcntl(socket_, F_SETFD, FD_CLOEXEC) < 0)
            throw std::system_error(errno, std::generic_category(), "open UDP socket");
        sockaddr_in6 address{};
        address.sin6_family = AF_INET6;
        address.sin6_addr = in6addr_any;
        for (int attempt = 0; attempt < 32; ++attempt) {
            const auto port = tcp.reserve();
            address.sin6_port = htons(port);
            if (::bind(socket_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0)
                return port;
            if (errno != EADDRINUSE)
                throw std::system_error(errno, std::generic_category(), "bind UDP socket");
        }
        throw std::runtime_error("cannot reserve a matching TCP and UDP port");
    }

private:
    int socket_{-1};
};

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
    test_support::set_gateway_listener_ports(gateway, gateway_port);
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

    test_support::LoopbackPortReservations tcp;
    const auto realm_port = tcp.reserve();
    GatewayUdpConflict conflict;
    const auto gateway_port = conflict.reserve_gateway_port(tcp);
    use_free_ports(scratch.path(), realm_port, gateway_port);

    const std::vector<ServiceSpec> specs{
        {"realm", {}, false},
        {"gateway", {"realm"}, true},
    };
    MeshHost mesh(scratch.path(), specs, mesh_host::game_service_modules());
    tcp.release();
    ASSERT_TRUE(mesh.start_all());
    EXPECT_TRUE(mesh.entry_ready());
    EXPECT_TRUE(tcp_port_accepts_connections(realm_port));
    const auto& gateway = test_modules::edge_runtime(mesh.service("gateway"));
    const auto tls = gateway.local_endpoint("client_tls_tcp");
    ASSERT_TRUE(tls);
    EXPECT_EQ(tls->protocol, network::TransportProtocol::TlsTcp);
    EXPECT_EQ(tls->port, gateway_port);
    if (network::platform_transport_capabilities().quic) {
        const auto quic = gateway.local_endpoint("client_quic");
        ASSERT_TRUE(quic);
        EXPECT_EQ(quic->protocol, network::TransportProtocol::Quic);
        EXPECT_NE(quic->port, 0);
        EXPECT_NE(quic->port, gateway_port);
    }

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
