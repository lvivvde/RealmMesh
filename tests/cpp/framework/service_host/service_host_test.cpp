#include "realmmesh/service_host/service_host.hpp"

#include "realmmesh/edge/edge_runtime.hpp"
#include "realmmesh/network/tcp/tcp_listener.hpp"
#include "realmmesh/test_support/mongod_process.hpp"
#include "test_service_modules.hpp"

#include <gtest/gtest.h>
#include <httplib.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

namespace realm::service_host {
namespace {

using test_modules::edge_runtime;

[[nodiscard]] std::string read_file(const std::filesystem::path& path) {
    std::ifstream input(path);
    return std::string(
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>());
}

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

class ServiceHostTest : public ::testing::Test {
protected:
    std::filesystem::path root_;
    ServiceModuleRegistry modules_ = test_modules::test_service_modules({"host_test"});

    void SetUp() override {
        root_ =
            std::filesystem::temp_directory_path() /
            ("service-host-" +
             std::to_string(::testing::UnitTest::GetInstance()->random_seed()));
        std::filesystem::create_directories(root_ / "common");
        std::filesystem::create_directories(root_ / "services");
        write(
            root_ / "common" / "discovery.lua",
            "return { service_discovery = { enabled = false, instance_id = \"host-test-01\", endpoint = \"http://etcd:2379\", lease_ttl_seconds = 9 } }");
        write(
            root_ / "services" / "host_test.lua",
            "return { " + transport_lua() + " }");
    }

    void TearDown() override {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
    }

    static std::string transport_lua() {
        return "transports = { { name = \"client_tls_tcp\", protocol = "
               "\"tls_tcp\", enabled = true, listen_address = "
               "\"127.0.0.1\", listen_port = 0, "
               "certificate_chain_file_environment = "
               "\"REALMMESH_TLS_CERTIFICATE_FILE\", "
               "private_key_file_environment = "
               "\"REALMMESH_TLS_PRIVATE_KEY_FILE\" } }";
    }

    static std::string realm_section_lua() {
        return "realm = { training_rule_file = \"" REALMMESH_SOURCE_DIR
               "/configs/services/realm/training.lua\" }, ";
    }

    static void write(
        const std::filesystem::path& path, std::string_view text) {
        std::ofstream output(path);
        output << text;
    }
};

TEST_F(ServiceHostTest, StartsRuntimeAndReadiesWithoutDiscovery) {
    const ScopedTlsEnvironment tls_environment;
    ServiceHost host(root_, "host_test", modules_);

    EXPECT_NE(
        host.prometheus_metrics().find(
            "realmmesh_service_ready{service_name=\"host_test\","
            "service_instance=\"host-test-01\"} 0"),
        std::string::npos);

    EXPECT_TRUE(host.start());
    EXPECT_TRUE(host.ready());
    EXPECT_NE(edge_runtime(host).local_port(), std::uint16_t{0});

    const auto metrics = host.prometheus_metrics();
    EXPECT_NE(
        metrics.find("realmmesh_log_events_accepted_total"), std::string::npos);
    EXPECT_NE(
        metrics.find(
            "realmmesh_service_ready{service_name=\"host_test\","
            "service_instance=\"host-test-01\"} 1"),
        std::string::npos);

    host.stop();
    EXPECT_FALSE(edge_runtime(host).running());
    host.stop();
}

TEST_F(ServiceHostTest, RuntimeStopClearsReadinessOnNextTick) {
    const ScopedTlsEnvironment tls_environment;
    ServiceHost host(root_, "host_test", modules_);

    ASSERT_TRUE(host.start());
    ASSERT_TRUE(host.ready());

    edge_runtime(host).stop();
    host.tick();

    EXPECT_FALSE(host.ready());
}

TEST_F(ServiceHostTest, PublishesFrameTimingAndOverrunMetrics) {
    using namespace std::chrono_literals;
    const ScopedTlsEnvironment tls_environment;
    ServiceHost host(root_, "host_test", modules_);

    EXPECT_NE(
        host.prometheus_metrics().find("\nframe_overrun_total 0\n"),
        std::string::npos);

    ASSERT_TRUE(host.start());
    host.tick();
    host.record_frame(300us, 50ms);
    host.record_frame(70ms, 50ms);

    const auto metrics = host.prometheus_metrics();
    EXPECT_NE(
        metrics.find("frame_work_duration_seconds_bucket{le=\"0.0005\"} 1\n"),
        std::string::npos);
    EXPECT_NE(
        metrics.find("frame_work_duration_seconds_count 2\n"),
        std::string::npos);
    EXPECT_NE(metrics.find("\nframe_overrun_total 1\n"), std::string::npos);
    EXPECT_NE(metrics.find("\nframe_budget_seconds 0.05\n"), std::string::npos);
    EXPECT_NE(
        metrics.find("service_tick_duration_seconds_count 1\n"),
        std::string::npos);
    host.stop();
}

TEST_F(ServiceHostTest, GatewayIdentitySeedFailsModuleConstruction) {
    const ScopedTlsEnvironment tls_environment;
    write(
        root_ / "services" / "gateway.lua",
        "return { " + transport_lua() + " }");
    ASSERT_EQ(::unsetenv("REALMMESH_IDENTITY_KEY_SEED"), 0);

    try {
        ServiceHost host(root_, "gateway", modules_);
        FAIL() << "missing Gateway signing material must fail construction";
    } catch (const std::runtime_error& error) {
        EXPECT_NE(
            std::string_view(error.what())
                .find("REALMMESH_IDENTITY_KEY_SEED is not set"),
            std::string_view::npos);
    }
}

TEST_F(ServiceHostTest, UnregisteredServiceNameThrows) {
    EXPECT_THROW(
        ServiceHost(root_, "mystery", modules_), std::invalid_argument);
}

TEST_F(ServiceHostTest, RequiredRegistrationFailureThrows) {
    const ScopedTlsEnvironment tls_environment;
    const auto& mongod = test_support::MongodProcess::shared();
    write(
        root_ / "services" / "realm.lua",
        "return { " + transport_lua() +
            ", " +
            realm_section_lua() +
            "player_data = { uri = \"" + mongod.uri() + "\", database = \"" +
            test_support::MongodProcess::fresh_database() + "\" }, "
            "service_discovery = { enabled = true, required = true, "
            "instance_id = \"realm-test-01\", endpoint = "
            "\"http://127.0.0.1:1\", request_timeout_ms = 200, "
            "watch_interval_ms = 200 } }");
    ServiceHost host(root_, "realm", modules_);
    EXPECT_THROW(static_cast<void>(host.start()), std::runtime_error);
    EXPECT_FALSE(host.ready());
    host.stop();
    const auto log =
        read_file(root_ / "logs" / "realm" / "realm-realm-test-01.jsonl");
    EXPECT_EQ(
        log.find("\"event_name\":\"service_stopped\""), std::string::npos);
    EXPECT_EQ(
        log.find("\"event_name\":\"service_started\""), std::string::npos);
}

TEST_F(ServiceHostTest, RealmWithoutPlayerDataThrows) {
    const ScopedTlsEnvironment tls_environment;
    write(
        root_ / "services" / "realm.lua",
        "return { " + transport_lua() +
            ", " +
            realm_section_lua() + "}");
    EXPECT_THROW(ServiceHost(root_, "realm", modules_), std::invalid_argument);
}

TEST_F(ServiceHostTest, EscapesGaugeLabelSpecialCharacters) {
    const ScopedTlsEnvironment tls_environment;
    write(
        root_ / "services" / "host_test.lua",
        "return { " + transport_lua() +
            ", service_discovery = { enabled = false, instance_id = "
            "\"we\\\"ird\\\\name\" } }");
    ServiceHost host(root_, "host_test", modules_);

    EXPECT_TRUE(host.start());
    const auto metrics = host.prometheus_metrics();
    EXPECT_NE(metrics.find("\\\""), std::string::npos);
    EXPECT_NE(metrics.find("\\\\"), std::string::npos);
    EXPECT_NE(
        metrics.find(
            "realmmesh_service_ready{service_name=\"host_test\","
            "service_instance=\"we\\\"ird\\\\name\"} 1"),
        std::string::npos);

    host.stop();
}

TEST_F(ServiceHostTest, HttpMetricsExposeServiceReadiness) {
    const ScopedTlsEnvironment tls_environment;
    std::uint16_t metrics_port = 0;
    {
        const network::TcpListener reservation("127.0.0.1", 0);
        metrics_port = reservation.local_port();
    }
    write(
        root_ / "services" / "host_test.lua",
        "return { " + transport_lua() +
            ", logging = { metrics_listen_address = \"127.0.0.1\", "
            "metrics_port = " +
            std::to_string(metrics_port) + " } }");

    ServiceHost host(root_, "host_test", modules_);
    ASSERT_TRUE(host.start());
    httplib::Client client("127.0.0.1", metrics_port);
    const auto response = client.Get("/metrics");
    ASSERT_TRUE(response);
    ASSERT_EQ(response->status, 200);
    EXPECT_NE(
        response->body.find(
            "realmmesh_service_ready{service_name=\"host_test\","
            "service_instance=\"host-test-01\"} 1"),
        std::string::npos);
    host.stop();
}

}
}
