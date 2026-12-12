#include "realmmesh/game/gateway/gateway_frame.hpp"

#include "realmmesh/cluster/budget_publisher.hpp"
#include "realmmesh/cluster/service_registry.hpp"
#include "realmmesh/cluster/service_resolver.hpp"
#include "realmmesh/common/v1/envelope.pb.h"
#include "realmmesh/edge/edge_runtime.hpp"
#include "realmmesh/game/common/admission_grant.hpp"
#include "realmmesh/game/common/edge_protocol.hpp"
#include "realmmesh/game/common/identity_token.hpp"
#include "realmmesh/game/common/session_ticket.hpp"
#include "realmmesh/game/gateway/account_fetch_port.hpp"
#include "realmmesh/game/gateway/admission_consumption_store.hpp"
#include "realmmesh/game/gateway/gateway_admission.hpp"
#include "realmmesh/game/gateway/gateway_config.hpp"
#include "realmmesh/game/gateway/gateway_login_config.hpp"
#include "realmmesh/game/gateway/gateway_login_pipeline.hpp"
#include "realmmesh/game/gateway/gateway_primary_transport.hpp"
#include "realmmesh/network/codec/length_field_codec.hpp"
#include "realmmesh/observability/logger.hpp"
#include "realmmesh/observability/metrics_registry.hpp"
#include "realmmesh/test_support/edge_raw_frame.hpp"
#include "realmmesh/test_support/fake_service_registry.hpp"
#include "realmmesh/test_support/temporary_directory.hpp"

#include <gtest/gtest.h>
#include <openssl/ssl.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace realm::game::gateway {
namespace {

using cluster::InstanceBudgetSnapshot;

constexpr std::string_view identity_seed_hex =
    "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60";
constexpr std::string_view grant_seed_hex =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
constexpr std::string_view consumption_digest_key_hex =
    "c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7";
constexpr std::string_view grant_kid = "admission-grant-v1";
constexpr std::string_view grant_issuer_name = "realmmesh/queue";
constexpr std::string_view deployment_id = "development";
constexpr std::string_view ticket_key_hex =
    "0102030405060708090a0b0c0d0e0f10"
    "1112131415161718191a1b1c1d1e1f20";

[[nodiscard]] game::common::AdmissionGrantPolicy grant_policy() {
    return {
        .issuer = std::string{grant_issuer_name},
        .deployment_id = std::string{deployment_id},
        .grant_window = std::chrono::seconds{300},
    };
}

class ScopedEdgeEnvironment final {
public:
    ScopedEdgeEnvironment() {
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
                "REALMMESH_IDENTITY_KEY_SEED", identity_seed_hex.data(), 1),
            0);
    }
    ~ScopedEdgeEnvironment() {
        static_cast<void>(::unsetenv("REALMMESH_TLS_CERTIFICATE_FILE"));
        static_cast<void>(::unsetenv("REALMMESH_TLS_PRIVATE_KEY_FILE"));
        static_cast<void>(::unsetenv("REALMMESH_SESSION_TICKET_KEY"));
        static_cast<void>(::unsetenv("REALMMESH_IDENTITY_KEY_SEED"));
    }
};

struct ContextDeleter {
    void operator()(SSL_CTX* value) const noexcept { SSL_CTX_free(value); }
};
struct SslDeleter {
    void operator()(SSL* value) const noexcept { SSL_free(value); }
};

class AttachClient final {
public:
    explicit AttachClient(std::uint16_t port)
        : descriptor_(::socket(AF_INET, SOCK_STREAM, 0)),
          context_(SSL_CTX_new(TLS_client_method())) {
        if (descriptor_ < 0 || !context_) {
            throw std::runtime_error("failed to create TLS test client");
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::connect(
                descriptor_,
                reinterpret_cast<sockaddr*>(&address),
                sizeof(address)) < 0) {
            throw std::runtime_error("failed to connect TLS test client");
        }
        if (SSL_CTX_load_verify_locations(
                context_.get(), REALMMESH_TEST_TLS_CERTIFICATE, nullptr) != 1) {
            throw std::runtime_error("failed to load test CA");
        }
        SSL_CTX_set_verify(context_.get(), SSL_VERIFY_PEER, nullptr);
        ssl_.reset(SSL_new(context_.get()));
        const std::array<unsigned char, 17> alpn{
            16,
            'r',
            'e',
            'a',
            'l',
            'm',
            'm',
            'e',
            's',
            'h',
            '-',
            'e',
            'd',
            'g',
            'e',
            '/',
            '1'};
        if (!ssl_ || SSL_set_fd(ssl_.get(), descriptor_) != 1 ||
            SSL_set_tlsext_host_name(ssl_.get(), "localhost") != 1 ||
            SSL_set1_host(ssl_.get(), "localhost") != 1 ||
            SSL_set_alpn_protos(ssl_.get(), alpn.data(), alpn.size()) != 0 ||
            SSL_connect(ssl_.get()) != 1) {
            throw std::runtime_error("TLS test handshake failed");
        }
        const int flags = ::fcntl(descriptor_, F_GETFL, 0);
        if (flags < 0 ||
            ::fcntl(descriptor_, F_SETFL, flags | O_NONBLOCK) < 0) {
            throw std::runtime_error("failed to set nonblocking mode");
        }
    }

    ~AttachClient() {
        if (descriptor_ >= 0) static_cast<void>(::close(descriptor_));
    }
    AttachClient(const AttachClient&) = delete;
    AttachClient& operator=(const AttachClient&) = delete;

    void send(std::span<const std::byte> bytes) {
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            std::size_t written = 0;
            if (SSL_write_ex(
                    ssl_.get(),
                    bytes.data() + offset,
                    bytes.size() - offset,
                    &written) != 1) {
                throw std::runtime_error("TLS test write failed");
            }
            offset += written;
        }
    }

    [[nodiscard]] std::optional<std::vector<std::byte>> receive(
        std::chrono::milliseconds budget) {
        const auto deadline = std::chrono::steady_clock::now() + budget;
        for (;;) {
            if (auto frame = take_frame()) {
                return frame;
            }
            const auto remaining =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - std::chrono::steady_clock::now())
                    .count();
            if (remaining <= 0) return std::nullopt;
            std::array<::pollfd, 1> fds{{descriptor_, POLLIN, 0}};
            if (::poll(fds.data(), 1, static_cast<int>(remaining)) <= 0) {
                continue;
            }
            std::array<std::byte, 2048> chunk{};
            std::size_t received = 0;
            const int result =
                SSL_read_ex(ssl_.get(), chunk.data(), chunk.size(), &received);
            if (result != 1) {
                const int error = SSL_get_error(ssl_.get(), result);
                if (error == SSL_ERROR_WANT_READ ||
                    error == SSL_ERROR_WANT_WRITE) {
                    continue;
                }
                return std::nullopt;
            }
            pending_.insert(
                pending_.end(),
                chunk.begin(),
                chunk.begin() + static_cast<std::ptrdiff_t>(received));
        }
    }

    [[nodiscard]] bool saw_close(std::chrono::milliseconds budget) {
        const auto deadline = std::chrono::steady_clock::now() + budget;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto remaining =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - std::chrono::steady_clock::now())
                    .count();
            if (remaining <= 0) return false;
            std::array<::pollfd, 1> fds{{descriptor_, POLLIN, 0}};
            if (::poll(fds.data(), 1, static_cast<int>(remaining)) <= 0) {
                continue;
            }
            std::array<std::byte, 512> chunk{};
            std::size_t received = 0;
            const int result =
                SSL_read_ex(ssl_.get(), chunk.data(), chunk.size(), &received);
            if (result == 1) {
                continue;
            }
            const int error = SSL_get_error(ssl_.get(), result);
            if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) {
                continue;
            }
            return true;
        }
        return false;
    }

    [[nodiscard]] std::optional<std::vector<std::byte>> take_frame() {
        if (pending_.empty()) return std::nullopt;
        network::ByteBuffer buffer;
        buffer.append(pending_);
        const network::LengthFieldCodec codec(1024);
        const auto result = codec.try_decode(buffer);
        if (result.status != network::DecodeStatus::FrameReady) {
            return std::nullopt;
        }
        const auto consumed = pending_.size() - buffer.readable_bytes();
        pending_.erase(
            pending_.begin(),
            pending_.begin() + static_cast<std::ptrdiff_t>(consumed));
        return result.payload;
    }

private:
    int descriptor_;
    std::unique_ptr<SSL_CTX, ContextDeleter> context_;
    std::unique_ptr<SSL, SslDeleter> ssl_;
    std::vector<std::byte> pending_;
};

[[nodiscard]] network::TransportConfig tls_transport() {
    return {
        .name = "client_tls_tcp",
        .protocol = network::TransportProtocol::TlsTcp,
        .listen_address = "127.0.0.1",
        .listen_port = 0,
        .max_sessions = 16,
        .max_payload_size = 1024,
        .tls =
            network::TransportConfig::TlsServerIdentity{
                .certificate_chain_file = REALMMESH_TEST_TLS_CERTIFICATE,
                .private_key_file = REALMMESH_TEST_TLS_PRIVATE_KEY,
            },
    };
}

class FixedOutcomeAccountFetchPort final
    : public game::gateway::AccountFetchPort {
public:
    FixedOutcomeAccountFetchPort(bool ok, std::chrono::milliseconds duration)
        : ok_(ok),
          duration_(duration) {}

    [[nodiscard]] game::gateway::AccountFetchSubmitResult submit(
        game::gateway::AccountFetchRequest request,
        std::chrono::steady_clock::time_point now) override {
        if (stopped_) {
            return game::gateway::AccountFetchSubmitResult::Stopped;
        }
        pending_.insert_or_assign(request.attempt_id.value, now + duration_);
        return game::gateway::AccountFetchSubmitResult::Submitted;
    }

    [[nodiscard]] std::vector<game::gateway::AccountFetchCompletion>
    drain_completions(
        std::chrono::steady_clock::time_point now,
        std::size_t max_completions) override {
        std::vector<game::gateway::AccountFetchCompletion> completions;
        for (auto entry = pending_.begin();
             entry != pending_.end() && completions.size() < max_completions;) {
            if (entry->second > now) {
                ++entry;
                continue;
            }
            completions.push_back(
                {game::gateway::AccountFetchAttemptId{entry->first},
                 ok_,
                 duration_});
            entry = pending_.erase(entry);
        }
        return completions;
    }

    void cancel(game::gateway::AccountFetchAttemptId attempt_id) override {
        pending_.erase(attempt_id.value);
    }

    void stop() noexcept { stopped_ = true; }

private:
    bool ok_{false};
    std::chrono::milliseconds duration_{0};
    bool stopped_{false};
    std::unordered_map<std::uint64_t, std::chrono::steady_clock::time_point>
        pending_;
};

class GatewayFrameTest : public ::testing::Test {
protected:
    void SetUp() override {
        environment_.emplace();

        log_directory_.emplace("realmmesh-frame-budget-");
        observability::LoggerConfig logger_config;
        logger_config.file_path = log_directory_->path() / "frame.log";
        logger_.emplace(
            logger_config,
            observability::ServiceIdentity{.service_name = "gateway"});

        cluster::ServiceInstance instance{
            .type = std::string{"gateway"},
            .instance_id = instance_id_,
            .node_id = "test-node",
            .zone = "test-zone",
        };
        network::TransportEndpoint endpoint;
        endpoint.name = "client_tls_tcp";
        endpoint.protocol = network::TransportProtocol::TlsTcp;
        endpoint.address = "127.0.0.1";
        endpoint.port = 8443;
        instance.endpoints.push_back(endpoint);
        const auto registration =
            registry_.register_instance(instance, std::chrono::seconds(60));
        ASSERT_EQ(registration.status, cluster::RegistryStatus::Success);
        registration_id_ = registration.id;
        reporter_.emplace(
            registry_,
            registration_id_,
            std::string{"gateway"},
            instance_id_);

        runtime_.emplace(
            std::vector{tls_transport()},
            edge::EdgeRuntimeOptions{
                .inbound_capacity = 64,
                .outbound_capacity = 64,
                .io_poll_interval = std::chrono::milliseconds{1}});
        rebuild_frame(
            false, std::chrono::milliseconds{0}, std::chrono::seconds{5});
        runtime_->start();

        identity_codec_.emplace(
            game::common::parse_identity_seed_hex(identity_seed_hex),
            "login-verify-v1");
        grant_issuer_.emplace(
            game::common::AdmissionGrantSigningKey{
                .kid = std::string{grant_kid},
                .seed = game::common::parse_identity_seed_hex(grant_seed_hex)},
            grant_policy());
    }

    void TearDown() override {
        frame_.reset();
        pipeline_.reset();
        admission_.reset();
        consumption_store_.reset();
        fetch_port_.reset();
        primary_transport_.reset();
        runtime_->stop();
        reporter_.reset();
        environment_.reset();
    }

    void rebuild_frame(
        bool fetch_ok,
        std::chrono::milliseconds fetch_duration,
        std::chrono::milliseconds retry_base,
        std::chrono::milliseconds handoff_grace = std::chrono::seconds{5},
        std::string downstream_address = "",
        std::uint16_t downstream_port = 0) {
        frame_.reset();
        pipeline_.reset();
        admission_.reset();
        consumption_store_.reset();
        fetch_port_.reset();
        primary_transport_.reset();
        primary_transport_.emplace(*runtime_);
        fetch_port_ = std::make_unique<FixedOutcomeAccountFetchPort>(
            fetch_ok, fetch_duration);
        game::gateway::GatewayLoginConfig login_config{
            .conn_capacity = 4,
            .fetch_capacity = 2,
            .fetch_retry_base = retry_base,
            .fetch_retry_max = 3,
            .handoff_grace = handoff_grace,
        };
        if (!downstream_address.empty() && downstream_port != 0) {
            login_config.static_realm = game::gateway::RealmEndpoint{
                std::move(downstream_address), downstream_port};
        }
        consumption_store_ =
            std::make_unique<game::gateway::InMemoryAdmissionConsumptionStore>(
                game::gateway::AdmissionConsumptionOptions{
                    .key_prefix = "/realmmesh/admission/test",
                    .reservation_ttl = std::chrono::seconds{10},
                    .digest_key =
                        game::gateway::parse_admission_consumption_digest_key(
                            consumption_digest_key_hex)});
        admission_ = std::make_unique<game::gateway::GatewayAdmission>(
            game::common::IdentityTokenCodec(
                game::common::parse_identity_seed_hex(identity_seed_hex),
                "login-verify-v1"),
            "realmmesh/login-verify",
            game::common::AdmissionGrantVerifier(
                {{.kid = std::string{grant_kid},
                  .public_key = game::common::ed25519_public_key_from_seed(
                      game::common::parse_identity_seed_hex(grant_seed_hex))}},
                grant_policy()),
            *consumption_store_);
        pipeline_.emplace(
            game::gateway::GatewayLoginPipeline::create(
                std::move(login_config),
                game::common::parse_ticket_key_hex(ticket_key_hex),
                *admission_,
                instance_id_,
                *primary_transport_,
                *fetch_port_,
                &*logger_,
                &metrics_));
        frame_.emplace(*pipeline_);
    }

    [[nodiscard]] std::unique_ptr<AttachClient> attach_with_tokens(
        std::string identity_token,
        std::string grant_token,
        std::uint64_t request_id) {
        auto client = std::make_unique<AttachClient>(static_cast<std::uint16_t>(
            runtime_->local_endpoints().front().port));
        game::common::EdgeAttach message;
        message.set_identity_token(std::move(identity_token));
        message.set_admission_grant(std::move(grant_token));
        const network::LengthFieldCodec codec(1024);
        client->send(codec.encode(game::common::encode(message, request_id)));
        client_ = client.get();
        return client;
    }

    [[nodiscard]] std::unique_ptr<AttachClient> attach(
        std::string_view jti, std::uint64_t request_id = 5) {
        return attach_with_tokens(
            identity_token(jti), grant_token(jti), request_id);
    }

    [[nodiscard]] std::optional<std::vector<std::byte>> receive_while_driving(
        std::chrono::milliseconds budget,
        cluster::ServiceResolver* resolver = nullptr) {
        const auto deadline = std::chrono::steady_clock::now() + budget;
        while (std::chrono::steady_clock::now() < deadline) {
            frame_->tick(*logger_, *runtime_, resolver, &*reporter_);
            if (auto frame = client_->receive(std::chrono::milliseconds{20})) {
                return frame;
            }
        }
        return std::nullopt;
    }

    void register_realm_endpoint(
        std::string address = "127.0.0.1", std::uint16_t port = 7100) {
        cluster::ServiceInstance instance{
            .type = std::string{"realm"},
            .instance_id = "realm-test-01",
            .node_id = "test-node",
            .zone = "test-zone",
        };
        network::TransportEndpoint endpoint;
        endpoint.name = "realm_tls_tcp";
        endpoint.protocol = network::TransportProtocol::TlsTcp;
        endpoint.address = std::move(address);
        endpoint.port = port;
        instance.endpoints.push_back(endpoint);
        const auto registration =
            registry_.register_instance(instance, std::chrono::seconds(60));
        EXPECT_EQ(registration.status, cluster::RegistryStatus::Success);
        realm_resolver_.emplace(
            registry_,
            std::string{"realm"},
            network::TransportProtocol::TlsTcp);
    }

    [[nodiscard]] std::optional<InstanceBudgetSnapshot> observed_budget() {
        const auto leased = registry_.leased_keys(registration_id_);
        const auto found = leased.find(
            cluster::budget_key(std::string{"gateway"}, instance_id_));
        if (found == leased.end()) {
            return std::nullopt;
        }
        const auto budget = nlohmann::json::parse(found->second);
        return InstanceBudgetSnapshot{
            static_cast<std::uint64_t>(budget["conn_free"]),
            static_cast<std::uint64_t>(budget["fetch_free"]),
            true,
        };
    }

    template <typename Pred>
    bool drive_until(
        Pred matches,
        std::chrono::milliseconds budget,
        cluster::ServiceResolver* resolver = nullptr) {
        const auto deadline = std::chrono::steady_clock::now() + budget;
        while (std::chrono::steady_clock::now() < deadline) {
            frame_->tick(*logger_, *runtime_, resolver, &*reporter_);
            if (matches(observed_budget())) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
        }
        return false;
    }

    template <typename Pred>
    bool drive_until_metrics(
        Pred matches,
        std::chrono::milliseconds budget,
        cluster::ServiceResolver* resolver = nullptr) {
        const auto deadline = std::chrono::steady_clock::now() + budget;
        while (std::chrono::steady_clock::now() < deadline) {
            frame_->tick(*logger_, *runtime_, resolver, &*reporter_);
            if (matches(metrics_.render())) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
        }
        return false;
    }

    std::string instance_id_{"gateway-test-01"};
    cluster::RegistrationId registration_id_{cluster::invalid_registration_id};
    test_support::FakeServiceRegistry registry_;
    std::optional<ScopedEdgeEnvironment> environment_;
    std::optional<test_support::TemporaryDirectory> log_directory_;
    std::optional<observability::Logger> logger_;
    std::optional<cluster::InstanceBudgetReporter> reporter_;
    std::optional<edge::EdgeRuntime> runtime_;
    std::optional<game::gateway::EdgeRuntimePrimaryTransport>
        primary_transport_;
    std::unique_ptr<FixedOutcomeAccountFetchPort> fetch_port_;
    std::optional<game::gateway::GatewayLoginPipeline> pipeline_;
    std::unique_ptr<game::gateway::InMemoryAdmissionConsumptionStore>
        consumption_store_;
    std::unique_ptr<game::gateway::GatewayAdmission> admission_;
    std::optional<cluster::ServiceResolver> realm_resolver_;
    AttachClient* client_{nullptr};
    std::optional<GatewayFrame> frame_;
    observability::MetricsRegistry metrics_;
    std::optional<game::common::IdentityTokenCodec> identity_codec_;
    std::optional<game::common::AdmissionGrantIssuer> grant_issuer_;

    [[nodiscard]] std::string identity_token(std::string_view jti) const {
        const auto now = std::chrono::system_clock::now();
        return identity_codec_->issue(
            game::common::IdentityClaims{
                .issuer = "realmmesh/login-verify",
                .account_id = 42,
                .jti = std::string(jti),
                .issued_at = now,
                .expires_at = now + std::chrono::minutes{30}});
    }

    [[nodiscard]] std::string grant_token(std::string_view identity_jti) const {
        const auto now = std::chrono::system_clock::now();
        return grant_issuer_->issue(
            game::common::AdmissionGrantIssue{
                .grant_jti = "aaaa0000000000ffaaaa0000000000ff",
                .identity_jti = std::string{identity_jti},
                .queue_number = 7,
                .released_at = now,
                .issued_at = now,
                .identity_expires_at = now + std::chrono::minutes{30}});
    }
};

TEST_F(GatewayFrameTest, PublishesCapacityThenConsumesOnAttach) {
    frame_->tick(*logger_, *runtime_, nullptr, &*reporter_);
    const auto initial = observed_budget();
    ASSERT_TRUE(initial.has_value());
    EXPECT_EQ(*initial, InstanceBudgetSnapshot({4, 2, true}));

    const auto client = attach("aaaa000000000001aaaa000000000001");
    ASSERT_TRUE(drive_until(
        [](const std::optional<InstanceBudgetSnapshot>& budget) {
            return budget.has_value() && budget->fetch_free == 1;
        },
        std::chrono::seconds{2}));
    EXPECT_EQ(*observed_budget(), InstanceBudgetSnapshot({3, 1, true}));
}

TEST_F(GatewayFrameTest, AttachAcceptancePreservesWireContract) {
    constexpr std::uint64_t request_id = 0x1020'3040;
    const auto client =
        attach("aaaa000000000013aaaa000000000013", request_id);

    const auto response = receive_while_driving(std::chrono::seconds{2});
    ASSERT_TRUE(response.has_value());
    EXPECT_EQ(
        game::common::edge_message_id(*response),
        game::common::EdgeMessageId::MESSAGE_ID_S2C_EDGE_ATTACH_ACCEPTED);
    EXPECT_EQ(game::common::edge_request_id(*response), request_id);
    const auto accepted = game::common::decode_edge_attach_accepted(*response);
    ASSERT_TRUE(accepted.has_value());
    EXPECT_EQ(accepted->account_id(), 42U);
}

TEST_F(GatewayFrameTest, AttachRejectionsPreserveWireContract) {
    constexpr std::uint64_t identity_request_id = 41;
    const auto invalid_identity = attach_with_tokens(
        "not-an-identity-token", "not-a-grant", identity_request_id);
    const auto identity_response =
        receive_while_driving(std::chrono::seconds{2});
    ASSERT_TRUE(identity_response.has_value());
    EXPECT_EQ(
        game::common::edge_message_id(*identity_response),
        game::common::EdgeMessageId::MESSAGE_ID_S2C_ERROR);
    EXPECT_EQ(
        game::common::edge_request_id(*identity_response), identity_request_id);
    const auto identity_error =
        game::common::decode_edge_error(*identity_response);
    ASSERT_TRUE(identity_error.has_value());
    EXPECT_EQ(
        identity_error->code(), game::common::edge_error_invalid_credentials);

    constexpr std::uint64_t splice_request_id = 43;
    const auto spliced = attach_with_tokens(
        identity_token("aaaa000000000014aaaa000000000014"),
        grant_token("bbbb000000000014bbbb000000000014"),
        splice_request_id);
    const auto splice_response = receive_while_driving(std::chrono::seconds{2});
    ASSERT_TRUE(splice_response.has_value());
    EXPECT_EQ(
        game::common::edge_message_id(*splice_response),
        game::common::EdgeMessageId::MESSAGE_ID_S2C_ERROR);
    EXPECT_EQ(
        game::common::edge_request_id(*splice_response), splice_request_id);
    const auto splice_error = game::common::decode_edge_error(*splice_response);
    ASSERT_TRUE(splice_error.has_value());
    EXPECT_EQ(
        splice_error->code(), game::common::edge_error_invalid_credentials);
    const auto metrics = metrics_.render();
    EXPECT_NE(
        metrics.find("# TYPE edge_jti_replay_rejected_total counter\n"),
        std::string::npos);
    EXPECT_NE(
        metrics.find("edge_jti_replay_rejected_total 0\n"), std::string::npos);
}

TEST_F(
    GatewayFrameTest,
    CredentialFailuresKeepRawCredentialsAndJtiOutOfTelemetry) {
    const std::string raw_identity = "raw-secret-identity-token";
    const std::string raw_grant = "raw-secret-admission-grant-token";
    const std::string identity_jti = "aaaa000000000079aaaa000000000079";

    const auto invalid_identity_client =
        attach_with_tokens(raw_identity, raw_grant, 79);
    ASSERT_TRUE(receive_while_driving(std::chrono::seconds{2}).has_value());

    const auto now = std::chrono::system_clock::now();
    const auto valid_identity = identity_codec_->issue(
        game::common::IdentityClaims{
            .issuer = "realmmesh/login-verify",
            .account_id = 42,
            .jti = identity_jti,
            .issued_at = now,
            .expires_at = now + std::chrono::minutes{30}});
    const auto invalid_grant_client =
        attach_with_tokens(valid_identity, raw_grant, 80);
    ASSERT_TRUE(receive_while_driving(std::chrono::seconds{2}).has_value());

    ASSERT_TRUE(logger_->flush(std::chrono::seconds{2}));
    std::ifstream log_stream(log_directory_->path() / "frame.log");
    const std::string logs{
        std::istreambuf_iterator<char>{log_stream},
        std::istreambuf_iterator<char>{}};
    const auto metrics = metrics_.render();
    for (const auto& secret :
         {raw_identity, raw_grant, valid_identity, identity_jti}) {
        EXPECT_EQ(logs.find(secret), std::string::npos);
        EXPECT_EQ(metrics.find(secret), std::string::npos);
    }
}

TEST_F(GatewayFrameTest, ReplayedJtiPreservesWireRejection) {
    const auto first = attach("aaaa000000000002aaaa000000000002");
    ASSERT_TRUE(drive_until(
        [](const std::optional<InstanceBudgetSnapshot>& budget) {
            return budget.has_value() && budget->fetch_free == 1;
        },
        std::chrono::seconds{2}));

    constexpr std::uint64_t request_id = 53;
    const auto replayed =
        attach("aaaa000000000002aaaa000000000002", request_id);
    const auto response = receive_while_driving(std::chrono::seconds{2});
    ASSERT_TRUE(response.has_value());
    EXPECT_EQ(
        game::common::edge_message_id(*response),
        game::common::EdgeMessageId::MESSAGE_ID_S2C_ERROR);
    EXPECT_EQ(game::common::edge_request_id(*response), request_id);
    const auto error = game::common::decode_edge_error(*response);
    ASSERT_TRUE(error.has_value());
    EXPECT_EQ(error->code(), game::common::edge_error_invalid_credentials);
    ASSERT_TRUE(drive_until(
        [](const std::optional<InstanceBudgetSnapshot>& budget) {
            return budget.has_value() && budget->conn_free == 3;
        },
        std::chrono::seconds{2}));
    EXPECT_EQ(*observed_budget(), InstanceBudgetSnapshot({3, 1, true}));
}

TEST_F(GatewayFrameTest, RetiredMessageIdIsRefused) {
    auto client = std::make_unique<AttachClient>(
        static_cast<std::uint16_t>(runtime_->local_endpoints().front().port));
    client_ = client.get();
    const network::LengthFieldCodec codec(1024);
    client->send(codec.encode(test_support::edge_raw_frame(1101, 6)));

    const auto response = receive_while_driving(std::chrono::seconds{2});
    ASSERT_TRUE(response.has_value());
    const auto error = game::common::decode_edge_error(*response);
    ASSERT_TRUE(error.has_value());
    EXPECT_EQ(
        game::common::edge_message_id(*response),
        game::common::EdgeMessageId::MESSAGE_ID_S2C_ERROR);
    EXPECT_EQ(game::common::edge_request_id(*response), 0U);
    EXPECT_EQ(error->code(), game::common::edge_error_not_authenticated);
    EXPECT_TRUE(client->saw_close(std::chrono::seconds{2}));
}

TEST_F(
    GatewayFrameTest, OutOfBudgetAttachIsRejectedWithoutConsuming) {
    const auto first = attach("aaaa000000000003aaaa000000000003");
    ASSERT_TRUE(drive_until(
        [](const std::optional<InstanceBudgetSnapshot>& budget) {
            return budget.has_value() && budget->fetch_free == 1;
        },
        std::chrono::seconds{2}));
    const auto second = attach("aaaa000000000004aaaa000000000004");
    ASSERT_TRUE(drive_until(
        [](const std::optional<InstanceBudgetSnapshot>& budget) {
            return budget.has_value() && budget->fetch_free == 0;
        },
        std::chrono::seconds{2}));

    constexpr std::uint64_t request_id = 47;
    const auto third =
        attach("aaaa000000000005aaaa000000000005", request_id);
    const auto response = receive_while_driving(std::chrono::seconds{2});
    ASSERT_TRUE(response.has_value());
    EXPECT_EQ(
        game::common::edge_message_id(*response),
        game::common::EdgeMessageId::MESSAGE_ID_S2C_ERROR);
    EXPECT_EQ(game::common::edge_request_id(*response), request_id);
    const auto error = game::common::decode_edge_error(*response);
    ASSERT_TRUE(error.has_value());
    EXPECT_EQ(error->code(), game::common::edge_error_attach_out_of_budget);
    ASSERT_TRUE(drive_until(
        [](const std::optional<InstanceBudgetSnapshot>& budget) {
            return budget.has_value() && budget->conn_free == 2 &&
                   budget->fetch_free == 0;
        },
        std::chrono::seconds{2}));
    EXPECT_EQ(*observed_budget(), InstanceBudgetSnapshot({2, 0, true}));
}

TEST_F(
    GatewayFrameTest,
    StoppedFetchPublishesUnavailableBudgetAndStopsGateway) {
    fetch_port_->stop();
    const auto client = attach("aaaa000000000017aaaa000000000017");

    ASSERT_TRUE(drive_until(
        [](const std::optional<InstanceBudgetSnapshot>& budget) {
            return budget.has_value() && budget->conn_free == 0 &&
                   budget->fetch_free == 0;
        },
        std::chrono::seconds{2}));
    EXPECT_FALSE(runtime_->running());
}

TEST_F(GatewayFrameTest, FetchSuccessTransitionsToHandedOff) {
    register_realm_endpoint();
    rebuild_frame(true, std::chrono::milliseconds{0}, std::chrono::seconds{2});

    const auto client = attach("aaaa000000000006aaaa000000000006");
    ASSERT_TRUE(drive_until(
        [](const std::optional<InstanceBudgetSnapshot>& budget) {
            return budget.has_value() && budget->conn_free == 3 &&
                   budget->fetch_free == 2;
        },
        std::chrono::seconds{2},
        &*realm_resolver_));
    EXPECT_EQ(*observed_budget(), InstanceBudgetSnapshot({3, 2, true}));
}

TEST_F(GatewayFrameTest, GrantIssuedThenGraceCloses) {
    register_realm_endpoint();
    rebuild_frame(
        true,
        std::chrono::milliseconds{0},
        std::chrono::seconds{2},
        std::chrono::milliseconds{1});

    const auto client = attach("aaaa000000000008aaaa000000000008");

    const auto accepted_payload =
        receive_while_driving(std::chrono::seconds{2}, &*realm_resolver_);
    ASSERT_TRUE(accepted_payload.has_value());
    const auto accepted =
        game::common::decode_edge_attach_accepted(*accepted_payload);
    ASSERT_TRUE(accepted.has_value());
    EXPECT_EQ(
        game::common::edge_message_id(*accepted_payload),
        game::common::EdgeMessageId::MESSAGE_ID_S2C_EDGE_ATTACH_ACCEPTED);
    EXPECT_EQ(game::common::edge_request_id(*accepted_payload), 5U);
    EXPECT_EQ(accepted->account_id(), 42U);

    const auto granted_payload =
        receive_while_driving(std::chrono::seconds{2}, &*realm_resolver_);
    ASSERT_TRUE(granted_payload.has_value());
    const auto granted =
        game::common::decode_enter_realm_granted(*granted_payload);
    ASSERT_TRUE(granted.has_value());
    EXPECT_EQ(
        game::common::edge_message_id(*granted_payload),
        game::common::EdgeMessageId::MESSAGE_ID_S2C_ENTER_REALM_GRANTED);
    EXPECT_EQ(game::common::edge_request_id(*granted_payload), 0U);
    ASSERT_EQ(granted->realm_endpoints_size(), 1);
    EXPECT_EQ(granted->realm_endpoints(0).address(), "127.0.0.1");
    EXPECT_EQ(granted->realm_endpoints(0).port(), 7100);
    EXPECT_EQ(
        granted->realm_endpoints(0).protocol(),
        ::realmmesh::protocol::edge::v1::TRANSPORT_PROTOCOL_TLS_TCP);
    EXPECT_EQ(granted->realm_endpoints(0).priority(), 0U);
    game::common::SessionTickets verifier(
        game::common::parse_ticket_key_hex(
            "0102030405060708090a0b0c0d0e0f10"
            "1112131415161718191a1b1c1d1e1f20"));
    const auto redeemed = verifier.redeem(
        game::common::protobuf_bytes(granted->enter_realm_ticket()),
        game::common::TicketPurpose::EnterRealm);
    ASSERT_EQ(redeemed.status, game::common::RedeemStatus::Accepted);
    EXPECT_EQ(redeemed.claims.account_id, 42U);
    EXPECT_EQ(redeemed.claims.realm_id, 1U);

    ASSERT_TRUE(observed_budget().has_value());
    EXPECT_EQ(*observed_budget(), InstanceBudgetSnapshot({3, 2, true}));

    ASSERT_TRUE(drive_until(
        [](const std::optional<InstanceBudgetSnapshot>& budget) {
            return budget.has_value() && budget->conn_free == 4 &&
                   budget->fetch_free == 2;
        },
        std::chrono::seconds{3},
        &*realm_resolver_));
    EXPECT_TRUE(client->saw_close(std::chrono::seconds{2}));
}

TEST_F(GatewayFrameTest, RealPeerCloseReturnsBothBudgets) {
    auto client = attach("aaaa000000000016aaaa000000000016");
    ASSERT_TRUE(drive_until(
        [](const std::optional<InstanceBudgetSnapshot>& budget) {
            return budget.has_value() && budget->conn_free == 3 &&
                   budget->fetch_free == 1;
        },
        std::chrono::seconds{2}));

    client.reset();
    ASSERT_TRUE(drive_until(
        [](const std::optional<InstanceBudgetSnapshot>& budget) {
            return budget.has_value() && budget->conn_free == 4 &&
                   budget->fetch_free == 2;
        },
        std::chrono::seconds{2}));
    EXPECT_EQ(*observed_budget(), InstanceBudgetSnapshot({4, 2, true}));
}

TEST_F(GatewayFrameTest, NoEndpointClosesWithoutGrant) {
    rebuild_frame(true, std::chrono::milliseconds{0}, std::chrono::seconds{2});

    const auto client = attach("aaaa000000000009aaaa000000000009");
    ASSERT_TRUE(drive_until(
        [](const std::optional<InstanceBudgetSnapshot>& budget) {
            return budget.has_value() && budget->conn_free == 3 &&
                   budget->fetch_free == 1;
        },
        std::chrono::seconds{2}));
    ASSERT_TRUE(drive_until(
        [](const std::optional<InstanceBudgetSnapshot>& budget) {
            return budget.has_value() && budget->conn_free == 4 &&
                   budget->fetch_free == 2;
        },
        std::chrono::seconds{2}));
    EXPECT_TRUE(client->saw_close(std::chrono::seconds{2}));
}

TEST_F(GatewayFrameTest, StaticDownstreamGrantsWithoutDiscovery) {
    rebuild_frame(
        true,
        std::chrono::milliseconds{0},
        std::chrono::seconds{2},
        std::chrono::seconds{5},
        "127.0.0.1",
        7100);

    const auto client = attach("aaaa000000000010aaaa000000000010");
    ASSERT_TRUE(receive_while_driving(std::chrono::seconds{2}).has_value());
    const auto granted_payload = receive_while_driving(std::chrono::seconds{2});
    ASSERT_TRUE(granted_payload.has_value());
    const auto granted =
        game::common::decode_enter_realm_granted(*granted_payload);
    ASSERT_TRUE(granted.has_value());
    ASSERT_EQ(granted->realm_endpoints_size(), 1);
    EXPECT_EQ(granted->realm_endpoints(0).address(), "127.0.0.1");
    EXPECT_EQ(granted->realm_endpoints(0).port(), 7100);
    EXPECT_EQ(granted->realm_endpoints(0).priority(), 0U);

    ASSERT_TRUE(drive_until(
        [](const std::optional<InstanceBudgetSnapshot>& budget) {
            return budget.has_value() && budget->conn_free == 3 &&
                   budget->fetch_free == 2;
        },
        std::chrono::seconds{2}));
    EXPECT_EQ(*observed_budget(), InstanceBudgetSnapshot({3, 2, true}));
}

TEST_F(
    GatewayFrameTest, DiscoveredRealmEndpointWinsOverStaticFallback) {
    register_realm_endpoint("127.0.0.2", 7101);
    rebuild_frame(
        true,
        std::chrono::milliseconds{0},
        std::chrono::seconds{2},
        std::chrono::seconds{5},
        "192.0.2.10",
        7200);

    const auto client = attach("aaaa000000000015aaaa000000000015");
    ASSERT_TRUE(
        receive_while_driving(std::chrono::seconds{2}, &*realm_resolver_)
            .has_value());
    const auto granted_payload =
        receive_while_driving(std::chrono::seconds{2}, &*realm_resolver_);
    ASSERT_TRUE(granted_payload.has_value());
    const auto granted =
        game::common::decode_enter_realm_granted(*granted_payload);
    ASSERT_TRUE(granted.has_value());
    ASSERT_EQ(granted->realm_endpoints_size(), 1);
    EXPECT_EQ(granted->realm_endpoints(0).address(), "127.0.0.2");
    EXPECT_EQ(granted->realm_endpoints(0).port(), 7101);
    EXPECT_EQ(granted->realm_endpoints(0).priority(), 0U);
}

TEST_F(GatewayFrameTest, ExhaustedFetchClosesAndReturnsBudgets) {
    rebuild_frame(
        false, std::chrono::milliseconds{0}, std::chrono::milliseconds{30});

    const auto client = attach("aaaa000000000007aaaa000000000007");
    ASSERT_TRUE(drive_until(
        [](const std::optional<InstanceBudgetSnapshot>& budget) {
            return budget.has_value() && budget->fetch_free == 1;
        },
        std::chrono::seconds{2}));
    ASSERT_TRUE(drive_until(
        [](const std::optional<InstanceBudgetSnapshot>& budget) {
            return budget.has_value() && budget->conn_free == 4 &&
                   budget->fetch_free == 2;
        },
        std::chrono::seconds{2}));
    EXPECT_EQ(*observed_budget(), InstanceBudgetSnapshot({4, 2, true}));
    EXPECT_EQ(
        metrics_.render().find("edge_fetch_duration_seconds_count"),
        std::string::npos);
}

TEST_F(GatewayFrameTest, MetricsFollowPipelineStagesAndFetch) {
    register_realm_endpoint();
    rebuild_frame(
        true, std::chrono::milliseconds{600}, std::chrono::seconds{2});

    frame_->tick(*logger_, *runtime_, nullptr, &*reporter_);
    const auto idle = metrics_.render();
    EXPECT_NE(idle.find("# TYPE edge_sessions gauge\n"), std::string::npos);
    EXPECT_NE(idle.find("# TYPE edge_budget gauge\n"), std::string::npos);
    EXPECT_NE(
        idle.find("# TYPE edge_fetch_retry_total counter\n"),
        std::string::npos);
    EXPECT_NE(
        idle.find("edge_sessions{stage=\"pending\"} 0\n"), std::string::npos);
    EXPECT_NE(
        idle.find("edge_sessions{stage=\"fetching\"} 0\n"), std::string::npos);
    EXPECT_NE(
        idle.find("edge_sessions{stage=\"handed_off\"} 0\n"),
        std::string::npos);
    EXPECT_NE(
        idle.find("edge_budget{kind=\"conn_free\"} 4\n"), std::string::npos);
    EXPECT_NE(
        idle.find("edge_budget{kind=\"fetch_free\"} 2\n"), std::string::npos);
    EXPECT_NE(idle.find("edge_fetch_retry_total 0\n"), std::string::npos);

    const auto client = attach("aaaa000000000011aaaa000000000011");
    ASSERT_TRUE(drive_until_metrics(
        [](const std::string& text) {
            return text.find("edge_sessions{stage=\"fetching\"} 1\n") !=
                       std::string::npos &&
                   text.find("edge_budget{kind=\"fetch_free\"} 1\n") !=
                       std::string::npos;
        },
        std::chrono::seconds{2},
        &*realm_resolver_));

    ASSERT_TRUE(drive_until_metrics(
        [](const std::string& text) {
            return text.find("edge_sessions{stage=\"handed_off\"} 1\n") !=
                       std::string::npos &&
                   text.find("edge_fetch_duration_seconds_count 1\n") !=
                       std::string::npos;
        },
        std::chrono::seconds{2},
        &*realm_resolver_));
    const auto delivered = metrics_.render();
    EXPECT_NE(
        delivered.find("# TYPE edge_fetch_duration_seconds histogram\n"),
        std::string::npos);
    EXPECT_NE(
        delivered.find("# TYPE edge_jti_replay_rejected_total counter\n"),
        std::string::npos);
    EXPECT_NE(
        delivered.find("edge_sessions{stage=\"fetching\"} 0\n"),
        std::string::npos);
    EXPECT_NE(
        delivered.find("edge_budget{kind=\"fetch_free\"} 2\n"),
        std::string::npos);
    EXPECT_NE(
        delivered.find("edge_fetch_duration_seconds_bucket{le=\"1\"} 1\n"),
        std::string::npos);
    EXPECT_NE(
        delivered.find("edge_fetch_duration_seconds_sum 0.6\n"),
        std::string::npos);
}

TEST_F(GatewayFrameTest, MetricsCountRetriesAndReplayRejections) {
    rebuild_frame(
        false, std::chrono::milliseconds{0}, std::chrono::milliseconds{30});

    const auto first = attach("aaaa000000000012aaaa000000000012");
    ASSERT_TRUE(drive_until_metrics(
        [](const std::string& text) {
            return text.find("edge_fetch_retry_total 3\n") != std::string::npos;
        },
        std::chrono::seconds{2}));
    ASSERT_TRUE(drive_until_metrics(
        [](const std::string& text) {
            return text.find("edge_budget{kind=\"conn_free\"} 4\n") !=
                       std::string::npos &&
                   text.find("edge_budget{kind=\"fetch_free\"} 2\n") !=
                       std::string::npos;
        },
        std::chrono::seconds{2}));

    const auto replayed = attach("aaaa000000000012aaaa000000000012");
    ASSERT_TRUE(drive_until_metrics(
        [](const std::string& text) {
            return text.find("edge_jti_replay_rejected_total 1\n") !=
                   std::string::npos;
        },
        std::chrono::seconds{2}));
}

}
}
