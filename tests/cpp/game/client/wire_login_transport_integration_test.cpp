#include "realmmesh/edge/edge_runtime.hpp"
#include "realmmesh/game/client/wire_login_transport.hpp"
#include "realmmesh/game/common/edge_protocol.hpp"
#include "realmmesh/game/common/session_ticket.hpp"
#include "realmmesh/game/realm/realm_frame.hpp"
#include "realmmesh/game/realm/realm_sessions.hpp"
#include "realmmesh/game/realm/training_rule.hpp"
#include "realmmesh/network/http/http_server.hpp"
#include "realmmesh/network/transport/transport_factory.hpp"
#include "realmmesh/observability/logger.hpp"
#include "realmmesh/test_support/in_memory_character_store.hpp"
#include "realmmesh/test_support/temporary_directory.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace realm::game::client {
namespace {

namespace common = ::realm::game::common;
namespace edge_v1 = ::realmmesh::protocol::edge::v1;
namespace net_client = ::realm::network::client;

using std::chrono::milliseconds;

constexpr std::string_view kSharedTicketKeyHex =
    "0102030405060708090a0b0c0d0e0f10"
    "1112131415161718191a1b1c1d1e1f20";

[[nodiscard]] std::string mint_enter_realm_ticket(std::uint32_t realm_id) {
    const common::SessionTickets tickets{
        common::parse_ticket_key_hex(std::string{kSharedTicketKeyHex})};
    const auto ticket = tickets.issue(
        common::TicketPurpose::EnterRealm,
        42,
        realm_id,
        std::chrono::seconds{60});
    return std::string{
        reinterpret_cast<const char*>(ticket.data()), ticket.size()};
}

[[nodiscard]] network::Http1Response json_response(
    int status, std::string body) {
    network::Http1Response response;
    response.status = status;
    response.headers.emplace_back("Content-Type", "application/json");
    response.body = std::move(body);
    return response;
}

class HttpStub final {
public:
    struct Observed final {
        std::string method;
        std::string target;
        std::string authorization;
        std::string body;
    };

    HttpStub()
        : server_(
              "127.0.0.1",
              0,
              stub_config(),
              [this](const network::Http1Request& request) {
                  return handle(request);
              }) {}

    [[nodiscard]] std::uint16_t port() const noexcept {
        return server_.local_port();
    }

    void poll(milliseconds timeout) { server_.poll_once(timeout); }

    std::atomic<int> unauthorized_remaining{1};
    std::atomic<int> unauthorized_code{2001};
    std::atomic<int> queued_remaining{1};
    std::optional<network::Http1Response> first_ticket_failure;
    int admit_grace_seconds{300};

    [[nodiscard]] int count_of(std::string_view target) const {
        std::lock_guard lock(mutex_);
        return static_cast<int>(std::count_if(
            observed_.begin(),
            observed_.end(),
            [target](const Observed& entry) {
                return entry.target == target;
            }));
    }

    [[nodiscard]] std::vector<Observed> observed() const {
        std::lock_guard lock(mutex_);
        return observed_;
    }

private:
    [[nodiscard]] static network::HttpServerConfig stub_config() {
        network::HttpServerConfig config;
        config.tls_identity.certificate_chain_file =
            REALMMESH_TEST_TLS_CERTIFICATE;
        config.tls_identity.private_key_file = REALMMESH_TEST_TLS_PRIVATE_KEY;
        config.tls_identity.alpn = "http/1.1";
        return config;
    }

    [[nodiscard]] network::Http1Response handle(
        const network::Http1Request& request) {
        const std::string* authorization = request.header("authorization");
        {
            std::lock_guard lock(mutex_);
            observed_.push_back(
                Observed{
                    request.method,
                    request.target,
                    authorization == nullptr ? std::string{} : *authorization,
                    request.body,
                });
        }

        if (request.method == "POST" && request.target == "/v1/login/verify") {
            return json_response(
                200,
                R"({"identity_token":"identity-1","account_id":"42",)"
                R"("expires_in":600})");
        }
        if (request.method == "POST" && request.target == "/v1/queue/tickets") {
            if (first_ticket_failure)
                return *std::exchange(first_ticket_failure, std::nullopt);
            const auto issued = ++tickets_issued_;
            return json_response(
                202,
                "{\"queue_number_token\":\"number-token-" +
                    std::to_string(issued) +
                    "\",\"number\":100,\"estimated_wait_seconds\":1}");
        }
        if (request.method == "GET" && request.target == "/v1/queue/progress") {
            const auto calls = ++progress_calls_;
            const int released = calls >= 2 ? 100 : 0;
            return json_response(
                200,
                "{\"released_number\":" + std::to_string(released) +
                    ",\"admit_rate\":100,\"server_time\":0}");
        }
        if (request.method == "GET" &&
            request.target == "/v1/queue/tickets/me") {
            ++me_calls_;
            if (unauthorized_remaining.load() > 0) {
                --unauthorized_remaining;
                return json_response(
                    401,
                    "{\"code\":" + std::to_string(unauthorized_code.load()) +
                        ",\"message\":\"number token rejected\"}");
            }
            if (queued_remaining.load() > 0) {
                --queued_remaining;
                return json_response(
                    200,
                    R"({"status":"queued","position":100,)"
                    R"("estimated_wait_seconds":1})");
            }
            return json_response(
                200,
                "{\"admit_grant\":{\"admission_grant\":\"grant-1\","
                "\"number\":100,\"expires_in\":" +
                    std::to_string(admit_grace_seconds) +
                    "},\"status\":\"admitted\",\"position\":0,"
                    "\"estimated_wait_seconds\":0}");
        }
        return json_response(404, R"({"code":1404,"message":"unknown route"})");
    }

    mutable std::mutex mutex_;
    std::vector<Observed> observed_;
    std::atomic<int> tickets_issued_{0};
    std::atomic<int> progress_calls_{0};
    std::atomic<int> me_calls_{0};
    network::HttpServer server_;
};

class EdgeStub final {
public:
    EdgeStub(network::IMessageTransport& transport, std::uint16_t realm_port)
        : transport_(transport),
          realm_port_(realm_port) {}

    void poll(milliseconds timeout) {
        for (const auto& event : transport_.poll_once(timeout)) {
            if (event.kind == network::TransportEventKind::MessageReceived) {
                handle_frame(event.session_id, event.payload);
            }
        }
    }

    std::atomic<int> reject_attach_remaining{0};
    std::atomic<int> decline_after_accept_remaining{0};
    std::atomic<std::uint32_t> decline_code{0};
    std::atomic<int> attach_calls{0};
    std::atomic<int> handoff_sent{0};
    std::atomic<std::uint32_t> ticket_realm_id{1};

    [[nodiscard]] std::string last_identity_token() const {
        std::lock_guard lock(mutex_);
        return last_identity_token_;
    }
    [[nodiscard]] std::string last_number_token() const {
        std::lock_guard lock(mutex_);
        return last_number_token_;
    }
    [[nodiscard]] std::string last_enter_realm_ticket() const {
        std::lock_guard lock(mutex_);
        return last_enter_realm_ticket_;
    }

private:
    void handle_frame(
        network::SessionId session_id, std::span<const std::byte> payload) {
        const auto message_id = common::edge_message_id(payload);
        if (!message_id.has_value() ||
            *message_id != edge_v1::MESSAGE_ID_C2S_EDGE_ATTACH) {
            return;
        }
        attach_calls.fetch_add(1);
        const auto attach = common::decode_edge_attach(payload);
        {
            std::lock_guard lock(mutex_);
            last_identity_token_ =
                attach.has_value() ? attach->identity_token() : std::string{};
            last_number_token_ = attach.has_value()
                                     ? attach->admission_grant()
                                     : std::string{};
        }

        if (reject_attach_remaining.load() > 0) {
            reject_attach_remaining.fetch_sub(1);
            common::EdgeError error;
            error.set_code(
                static_cast<std::uint32_t>(
                    common::edge_error_invalid_credentials));
            error.set_message("admission grant expired");
            send(session_id, common::encode(error));
            return;
        }

        common::EdgeAttachAccepted accepted;
        accepted.set_account_id(42);
        send(session_id, common::encode(accepted));

        if (decline_after_accept_remaining.load() > 0) {
            decline_after_accept_remaining.fetch_sub(1);
            common::EdgeError error;
            error.set_code(decline_code.load());
            error.set_message("declined while fetching");
            error.set_retry_after_seconds(1);
            send(session_id, common::encode(error));
            return;
        }

        common::EnterRealmGranted granted;
        const std::string ticket =
            mint_enter_realm_ticket(ticket_realm_id.load());
        granted.set_enter_realm_ticket(ticket);
        {
            std::lock_guard lock(mutex_);
            last_enter_realm_ticket_ = ticket;
        }
        auto* quic = granted.add_realm_endpoints();
        quic->set_address("127.0.0.1");
        quic->set_port(realm_port_);
        quic->set_protocol(edge_v1::TRANSPORT_PROTOCOL_QUIC);
        quic->set_priority(1);
        auto* tls_tcp = granted.add_realm_endpoints();
        tls_tcp->set_address("127.0.0.1");
        tls_tcp->set_port(realm_port_);
        tls_tcp->set_protocol(edge_v1::TRANSPORT_PROTOCOL_TLS_TCP);
        tls_tcp->set_priority(0);
        send(session_id, common::encode(granted));
        handoff_sent.fetch_add(1);
    }

    void send(
        network::SessionId session_id, std::span<const std::byte> payload) {
        static_cast<void>(transport_.send(session_id, payload));
    }

    network::IMessageTransport& transport_;
    std::uint16_t realm_port_{0};
    mutable std::mutex mutex_;
    std::string last_identity_token_;
    std::string last_number_token_;
    std::string last_enter_realm_ticket_;
};

class RealmServiceFixture final {
public:
    RealmServiceFixture() {
        static_cast<void>(::setenv(
            "REALMMESH_SESSION_TICKET_KEY",
            std::string{kSharedTicketKeyHex}.c_str(),
            1));
        log_directory_.emplace("realmmesh-client-realm-");
        observability::LoggerConfig logger_config;
        logger_config.file_path = log_directory_->path() / "realm.log";
        logger_.emplace(
            logger_config,
            observability::ServiceIdentity{.service_name = "realm"});
        runtime_.emplace(
            std::vector{realm_transport()},
            edge::EdgeRuntimeOptions{
                .inbound_capacity = 64,
                .outbound_capacity = 64,
                .io_poll_interval = milliseconds{1}});
        runtime_->start();
        outbox_.emplace(*runtime_);
        sessions_.emplace(
            characters_, rule_, *outbox_, game::realm::RealmConfig{});
        frame_.emplace(64, 4, *sessions_);
    }

    ~RealmServiceFixture() {
        frame_.reset();
        sessions_.reset();
        runtime_->stop();
        static_cast<void>(::unsetenv("REALMMESH_SESSION_TICKET_KEY"));
    }

    RealmServiceFixture(const RealmServiceFixture&) = delete;
    RealmServiceFixture& operator=(const RealmServiceFixture&) = delete;

    [[nodiscard]] std::uint16_t port() const {
        return runtime_->local_endpoints().front().port;
    }

    void poll(milliseconds timeout) {
        static_cast<void>(timeout);
        frame_->tick(*logger_, *runtime_);
    }

private:
    [[nodiscard]] static network::TransportConfig realm_transport() {
        network::TransportConfig config{
            .name = "realm",
            .protocol = network::TransportProtocol::TlsTcp,
            .listen_address = "127.0.0.1",
            .listen_port = 0,
            .max_sessions = 16,
            .max_payload_size = 16 * 1024,
        };
        config.tls = network::TransportConfig::TlsServerIdentity{
            .certificate_chain_file = REALMMESH_TEST_TLS_CERTIFICATE,
            .private_key_file = REALMMESH_TEST_TLS_PRIVATE_KEY,
        };
        return config;
    }

    std::optional<test_support::TemporaryDirectory> log_directory_;
    std::optional<observability::Logger> logger_;
    std::optional<edge::EdgeRuntime> runtime_;
    test_support::InMemoryCharacterStore characters_;
    game::realm::TrainingRule rule_{
        std::filesystem::path(REALMMESH_TEST_SOURCE_DIR) / "configs" /
        "services" / "realm" / "training.lua"};
    std::optional<game::realm::EdgeRuntimeRealmOutbox> outbox_;
    std::optional<game::realm::RealmSessions> sessions_;
    std::optional<game::realm::RealmFrame> frame_;
};

class PollDriver final {
public:
    PollDriver(HttpStub* http, EdgeStub* edge, RealmServiceFixture* realm)
        : thread_([http, edge, realm](std::stop_token stop) {
              while (!stop.stop_requested()) {
                  if (http == nullptr && edge == nullptr) {
                      std::this_thread::sleep_for(milliseconds{1});
                  }
                  if (http != nullptr) {
                      http->poll(milliseconds{1});
                  }
                  if (edge != nullptr) {
                      edge->poll(milliseconds{1});
                  }
                  if (realm != nullptr) {
                      realm->poll(milliseconds{1});
                  }
              }
          }) {}

private:
    std::jthread thread_;
};

[[nodiscard]] network::TransportConfig gateway_config() {
    network::TransportConfig gateway{
        .name = "gateway-stub",
        .protocol = network::TransportProtocol::TlsTcp,
        .listen_address = "127.0.0.1",
        .listen_port = 0,
    };
    gateway.tls = network::TransportConfig::TlsServerIdentity{
        .certificate_chain_file = REALMMESH_TEST_TLS_CERTIFICATE,
        .private_key_file = REALMMESH_TEST_TLS_PRIVATE_KEY,
    };
    return gateway;
}

[[nodiscard]] LoginChainConfig fast_chain_config(std::uint16_t gateway_port) {
    LoginChainConfig config;
    config.poll.initial_interval = milliseconds{20};
    config.poll.far_interval = milliseconds{20};
    config.poll.near_interval = milliseconds{10};
    config.poll.min_interval = milliseconds{0};
    config.poll.backoff_cap = milliseconds{40};
    config.poll.jitter_ratio = 0.0;
    config.gateway_retry_delay = milliseconds{20};
    config.realm_retry_delay = milliseconds{20};
    config.gateway_endpoints.push_back(
        net_client::EndpointCandidate{
            .protocol = network::TransportProtocol::Quic,
            .host = "127.0.0.1",
            .port = gateway_port,
            .priority = 0,
        });
    config.gateway_endpoints.push_back(
        net_client::EndpointCandidate{
            .protocol = network::TransportProtocol::TlsTcp,
            .host = "127.0.0.1",
            .port = gateway_port,
            .priority = 1,
        });
    return config;
}

[[nodiscard]] WireTransportOptions fast_wire_options() {
    WireTransportOptions options;
    options.request_timeout = std::chrono::seconds{5};
    options.connector.tls_tcp_delay = milliseconds{20};
    return options;
}

TEST(WireLoginTransportIntegrationTest, DrivesLoginChainOverRealTls) {
    const std::array<network::TransportConfig, 1> configs{gateway_config()};
    auto transports = network::TransportFactory::create_enabled(configs);
    ASSERT_EQ(transports.size(), 1U);
    const auto gateway_port = transports.front()->local_endpoint().port;
    ASSERT_NE(gateway_port, 0);

    HttpStub http;
    RealmServiceFixture realm;
    EdgeStub edge(*transports.front(), realm.port());
    const PollDriver driver(&http, &edge, &realm);

    WireEndpoints endpoints;
    endpoints.login_verify_port = http.port();
    endpoints.queue_port = http.port();
    endpoints.verify_peer = false;

    WireEnterRealmRedeemer redeemer;
    WireLoginTransport transport(endpoints, redeemer, fast_wire_options());

    LoginChain chain(transport, fast_chain_config(gateway_port));
    auto result = chain.run(LoginRun::full(
        "alice", "secret", Clock::now() + std::chrono::seconds{10}));

    ASSERT_TRUE(result.succeeded());
    ASSERT_NE(result.success(), nullptr);
    auto* success = std::get_if<FullSuccess>(result.success());
    ASSERT_NE(success, nullptr);
    EXPECT_NE(success->session, nullptr);
    EXPECT_EQ(success->number, 100U);

    EXPECT_EQ(http.count_of("/v1/login/verify"), 2);
    EXPECT_EQ(http.count_of("/v1/queue/tickets"), 2);
    EXPECT_EQ(http.count_of("/v1/queue/progress"), 2);
    EXPECT_EQ(http.count_of("/v1/queue/tickets/me"), 3);

    const auto observed = http.observed();
    for (const auto& entry : observed) {
        if (entry.target == "/v1/queue/tickets") {
            EXPECT_EQ(entry.authorization, "Bearer identity-1");
        } else if (entry.target == "/v1/queue/tickets/me") {
            EXPECT_TRUE(
                entry.authorization == "Bearer number-token-1" ||
                entry.authorization == "Bearer number-token-2")
                << entry.authorization;
        } else if (entry.target == "/v1/login/verify") {
            EXPECT_EQ(
                entry.body, R"({"account":"alice","credential":"secret"})");
        }
    }

    EXPECT_EQ(edge.attach_calls.load(), 1);
    EXPECT_EQ(edge.last_identity_token(), "identity-1");
    EXPECT_EQ(edge.last_number_token(), "grant-1");
    EXPECT_EQ(edge.handoff_sent.load(), 1);

    EXPECT_FALSE(edge.last_enter_realm_ticket().empty());
    ASSERT_TRUE(success->session->heartbeat(
        Clock::now() + std::chrono::seconds{2}));
    success->session->close();
    EXPECT_FALSE(success->session->heartbeat(
        Clock::now() + std::chrono::milliseconds{20}));
}

TEST(WireLoginTransportIntegrationTest, AttachRejectionRestartsLogin) {
    const std::array<network::TransportConfig, 1> configs{gateway_config()};
    auto transports = network::TransportFactory::create_enabled(configs);
    ASSERT_EQ(transports.size(), 1U);
    const auto gateway_port = transports.front()->local_endpoint().port;

    HttpStub http;
    http.unauthorized_remaining.store(0);
    http.queued_remaining.store(0);
    RealmServiceFixture realm;
    EdgeStub edge(*transports.front(), realm.port());
    edge.reject_attach_remaining.store(1);
    const PollDriver driver(&http, &edge, &realm);

    WireEndpoints endpoints;
    endpoints.login_verify_port = http.port();
    endpoints.queue_port = http.port();
    endpoints.verify_peer = false;

    WireEnterRealmRedeemer redeemer;
    WireLoginTransport transport(endpoints, redeemer, fast_wire_options());

    LoginChain chain(transport, fast_chain_config(gateway_port));
    const auto result = chain.run(LoginRun::full(
        "alice", "secret", Clock::now() + std::chrono::seconds{10}));

    ASSERT_TRUE(result.succeeded());
    ASSERT_NE(result.success(), nullptr);
    const auto* success = std::get_if<FullSuccess>(result.success());
    ASSERT_NE(success, nullptr);
    EXPECT_EQ(edge.attach_calls.load(), 2);
    EXPECT_EQ(edge.handoff_sent.load(), 1);
    EXPECT_EQ(http.count_of("/v1/queue/tickets"), 2);
    EXPECT_EQ(http.count_of("/v1/login/verify"), 2);
    EXPECT_EQ(success->number, 100U);
    EXPECT_FALSE(edge.last_enter_realm_ticket().empty());
}

TEST(WireLoginTransportIntegrationTest, NotEligibleDeclineFailsChainWithoutRetry) {
    const std::array<network::TransportConfig, 1> configs{gateway_config()};
    auto transports = network::TransportFactory::create_enabled(configs);
    ASSERT_EQ(transports.size(), 1U);
    const auto gateway_port = transports.front()->local_endpoint().port;

    HttpStub http;
    http.unauthorized_remaining.store(0);
    http.queued_remaining.store(0);
    RealmServiceFixture realm;
    EdgeStub edge(*transports.front(), realm.port());
    edge.decline_code.store(common::edge_error_not_eligible);
    edge.decline_after_accept_remaining.store(1);
    const PollDriver driver(&http, &edge, &realm);

    WireEndpoints endpoints;
    endpoints.login_verify_port = http.port();
    endpoints.queue_port = http.port();
    endpoints.verify_peer = false;

    WireEnterRealmRedeemer redeemer;
    WireLoginTransport transport(endpoints, redeemer, fast_wire_options());

    LoginChain chain(transport, fast_chain_config(gateway_port));
    const auto result = chain.run(LoginRun::full(
        "alice", "secret", Clock::now() + std::chrono::seconds{10}));

    ASSERT_FALSE(result.succeeded());
    ASSERT_NE(result.failure(), nullptr);
    EXPECT_EQ(result.failure()->stage, LoginStage::Idle);
    EXPECT_EQ(result.failure()->reason, ChainFailure::HandoffRejected);
    EXPECT_EQ(edge.attach_calls.load(), 1);
    EXPECT_EQ(http.count_of("/v1/login/verify"), 1);
}

TEST(WireLoginTransportIntegrationTest, PlayerDataUnavailableDeclineRestartsLogin) {
    const std::array<network::TransportConfig, 1> configs{gateway_config()};
    auto transports = network::TransportFactory::create_enabled(configs);
    ASSERT_EQ(transports.size(), 1U);
    const auto gateway_port = transports.front()->local_endpoint().port;

    HttpStub http;
    http.unauthorized_remaining.store(0);
    http.queued_remaining.store(0);
    RealmServiceFixture realm;
    EdgeStub edge(*transports.front(), realm.port());
    edge.decline_code.store(common::edge_error_player_data_unavailable);
    edge.decline_after_accept_remaining.store(1);
    const PollDriver driver(&http, &edge, &realm);

    WireEndpoints endpoints;
    endpoints.login_verify_port = http.port();
    endpoints.queue_port = http.port();
    endpoints.verify_peer = false;

    WireEnterRealmRedeemer redeemer;
    WireLoginTransport transport(endpoints, redeemer, fast_wire_options());

    LoginChain chain(transport, fast_chain_config(gateway_port));
    const auto result = chain.run(LoginRun::full(
        "alice", "secret", Clock::now() + std::chrono::seconds{10}));

    ASSERT_TRUE(result.succeeded());
    EXPECT_EQ(edge.attach_calls.load(), 2);
    EXPECT_EQ(edge.handoff_sent.load(), 1);
    EXPECT_EQ(http.count_of("/v1/login/verify"), 2);
    EXPECT_EQ(http.count_of("/v1/queue/tickets"), 2);
}

TEST(WireLoginTransportIntegrationTest, BusyQueueRetriesWithTheSameIdentity) {
    HttpStub http;
    http.first_ticket_failure = json_response(503, R"({"code":2002})");
    http.first_ticket_failure->headers.emplace_back("Retry-After", "1");
    const PollDriver driver(&http, nullptr, nullptr);
    WireEndpoints endpoints;
    endpoints.login_verify_port = http.port();
    endpoints.queue_port = http.port();
    endpoints.verify_peer = false;
    WireEnterRealmRedeemer redeemer;
    WireLoginTransport transport(endpoints, redeemer, fast_wire_options());
    LoginChain chain(transport);
    const auto start = Clock::now();
    const auto result = chain.run(LoginRun::tickets(
        "alice", "secret", start + std::chrono::seconds{5}));
    ASSERT_TRUE(result.succeeded());
    EXPECT_GE(Clock::now() - start, std::chrono::seconds{1});
    const auto observed = http.observed();
    ASSERT_EQ(observed.size(), 3U);
    EXPECT_EQ(observed[0].target, "/v1/login/verify");
    EXPECT_EQ(observed[1].target, "/v1/queue/tickets");
    EXPECT_EQ(observed[1].authorization, "Bearer identity-1");
    EXPECT_EQ(observed[2].target, observed[1].target);
    EXPECT_EQ(observed[2].authorization, observed[1].authorization);
}

TEST(WireLoginTransportIntegrationTest, OnlyExplicitQueueBackoffWithinBudgetCanRetry) {
    const auto rejected = [](int status, std::string body, std::string delay) {
        HttpStub http;
        http.first_ticket_failure = json_response(status, std::move(body));
        if (!delay.empty())
            http.first_ticket_failure->headers.emplace_back("Retry-After", std::move(delay));
        const PollDriver driver(&http, nullptr, nullptr);
        WireEndpoints endpoints;
        endpoints.login_verify_port = http.port();
        endpoints.queue_port = http.port();
        endpoints.verify_peer = false;
        WireEnterRealmRedeemer redeemer;
        WireLoginTransport transport(endpoints, redeemer, fast_wire_options());
        LoginChain chain(transport);
        const auto result = chain.run(LoginRun::tickets(
            "alice", "secret", Clock::now() + std::chrono::seconds{3}));
        ASSERT_NE(result.failure(), nullptr);
        EXPECT_EQ(result.failure()->reason, ChainFailure::TicketRejected);
        EXPECT_EQ(http.count_of("/v1/login/verify"), 1);
        EXPECT_EQ(http.count_of("/v1/queue/tickets"), 1);
    };
    rejected(503, R"({"code":2002})", "8");
    rejected(503, R"({"code":2002})", "1s");
    rejected(503, R"({"code":2002})", "");
    rejected(503, R"({"code":2001})", "1");
    rejected(401, R"({"code":2002})", "1");
}

TEST(WireLoginTransportIntegrationTest, NonExpiryUnauthorizedIsTransient) {
    HttpStub http;
    http.unauthorized_remaining.store(1);
    http.unauthorized_code.store(1001);
    std::jthread driver([&http](std::stop_token stop) {
        while (!stop.stop_requested()) {
            http.poll(milliseconds{1});
        }
    });

    WireEndpoints endpoints;
    endpoints.login_verify_port = http.port();
    endpoints.queue_port = http.port();
    endpoints.verify_peer = false;

    WireEnterRealmRedeemer redeemer;
    WireLoginTransport transport(endpoints, redeemer, fast_wire_options());
    const auto me = transport.ticket_me(
        "number-token-1", Clock::now() + std::chrono::seconds{2});

    EXPECT_FALSE(me.status.ok);
    EXPECT_FALSE(me.status.credential_expired);
    EXPECT_EQ(me.status.failure, ChainFailure::ProgressFailed);
}

TEST(WireLoginTransportIntegrationTest, RealmRejectsForeignTicketAtPortLevel) {
    RealmServiceFixture realm;
    const PollDriver driver(nullptr, nullptr, &realm);

    WireEndpoints endpoints;
    endpoints.verify_peer = false;
    WireEnterRealmRedeemer redeemer;
    WireLoginTransport transport(endpoints, redeemer, fast_wire_options());

    const std::array<net_client::EndpointCandidate, 2> candidates{
        net_client::EndpointCandidate{
            .protocol = network::TransportProtocol::Quic,
            .host = "127.0.0.1",
            .port = realm.port(),
            .priority = 0,
        },
        net_client::EndpointCandidate{
            .protocol = network::TransportProtocol::TlsTcp,
            .host = "127.0.0.1",
            .port = realm.port(),
            .priority = 1,
        }};
    const auto deadline = Clock::now() + std::chrono::seconds{5};
    auto connected = transport.connect_realm(candidates, deadline);
    ASSERT_TRUE(connected.status.ok) << connected.status.detail;
    ASSERT_NE(connected.value, nullptr);

    const auto status = transport.enter_realm(
        *connected.value, mint_enter_realm_ticket(2), deadline);

    EXPECT_FALSE(status.ok);
    EXPECT_EQ(status.failure, ChainFailure::EnterRealmRejected);
    EXPECT_NE(status.detail.find("3002"), std::string::npos) << status.detail;
}

[[nodiscard]] std::unique_ptr<RealmSession> enter_realm_directly(
    WireLoginTransport& transport, std::uint16_t realm_port) {
    const std::array<net_client::EndpointCandidate, 1> candidates{
        net_client::EndpointCandidate{
            .protocol = network::TransportProtocol::TlsTcp,
            .host = "127.0.0.1",
            .port = realm_port,
            .priority = 0,
        }};
    const auto deadline = Clock::now() + std::chrono::seconds{5};
    auto connected = transport.connect_realm(candidates, deadline);
    EXPECT_TRUE(connected.status.ok) << connected.status.detail;
    if (!connected.status.ok) return nullptr;
    const auto status = transport.enter_realm(
        *connected.value, mint_enter_realm_ticket(1), deadline);
    EXPECT_TRUE(status.ok) << status.detail;
    if (!status.ok) return nullptr;
    return std::move(connected.value);
}

TEST(WireLoginTransportIntegrationTest, RealmApiRoundTripsOverRealTls) {
    RealmServiceFixture realm;
    const PollDriver driver(nullptr, nullptr, &realm);

    WireEndpoints endpoints;
    endpoints.verify_peer = false;
    WireEnterRealmRedeemer redeemer;
    WireLoginTransport transport(endpoints, redeemer, fast_wire_options());
    auto session = enter_realm_directly(transport, realm.port());
    ASSERT_NE(session, nullptr);
    const auto deadline = [] {
        return Clock::now() + std::chrono::seconds{5};
    };

    const auto empty = session->list_characters(deadline());
    ASSERT_TRUE(empty.ok());
    EXPECT_TRUE(empty.value.characters.empty());
    EXPECT_EQ(empty.value.last_selected_character_id, 0U);

    const auto invalid = session->create_character(" padded", deadline());
    EXPECT_EQ(invalid.status, RealmCallStatus::Rejected);
    EXPECT_EQ(invalid.error_code, common::edge_error_invalid_character_name);

    const auto created = session->create_character("Hero", deadline());
    ASSERT_TRUE(created.ok());
    EXPECT_EQ(created.value.name, "Hero");
    EXPECT_EQ(created.value.exp, 0U);
    EXPECT_EQ(created.value.level, 1U);

    const auto early = session->train(1, deadline());
    EXPECT_EQ(early.status, RealmCallStatus::Rejected);
    EXPECT_EQ(early.error_code, common::edge_error_phase_mismatch);

    const auto selected =
        session->select_character(created.value.character_id, deadline());
    ASSERT_TRUE(selected.ok());
    EXPECT_EQ(selected.value.character.character_id,
              created.value.character_id);
    EXPECT_EQ(selected.value.training_seq, 0U);

    const auto trained = session->train(1, deadline());
    ASSERT_TRUE(trained.ok());
    EXPECT_EQ(trained.value.exp, 10U);
    EXPECT_EQ(trained.value.level, 1U);
    EXPECT_EQ(trained.value.seq, 1U);
    EXPECT_FALSE(trained.value.replayed);

    const auto replayed = session->train(1, deadline());
    ASSERT_TRUE(replayed.ok());
    EXPECT_TRUE(replayed.value.replayed);
    EXPECT_EQ(replayed.value.exp, 10U);

    const auto skipped = session->train(3, deadline());
    EXPECT_EQ(skipped.status, RealmCallStatus::Rejected);
    EXPECT_EQ(skipped.error_code, common::edge_error_invalid_training_seq);

    auto second = enter_realm_directly(transport, realm.port());
    ASSERT_NE(second, nullptr);
    const auto roster = second->list_characters(deadline());
    ASSERT_TRUE(roster.ok());
    ASSERT_EQ(roster.value.characters.size(), 1U);
    EXPECT_EQ(roster.value.characters.front().exp, 10U);
    EXPECT_EQ(roster.value.last_selected_character_id,
              created.value.character_id);

    const auto displaced = session->train(2, deadline());
    EXPECT_EQ(displaced.status, RealmCallStatus::Displaced);
    EXPECT_FALSE(session->heartbeat(deadline()));
}

}
}
