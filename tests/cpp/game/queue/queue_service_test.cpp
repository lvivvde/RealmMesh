#include "realmmesh/game/queue/queue_service.hpp"

#include "realmmesh/game/common/admission_grant.hpp"
#include "realmmesh/game/common/identity_token.hpp"
#include "realmmesh/game/common/json.hpp"
#include "realmmesh/game/common/queue_number_v2.hpp"
#include "realmmesh/observability/metrics_registry.hpp"
#include "realmmesh/test_support/legacy_queue_number.hpp"

#include "queue_test_https.hpp"
#include "queue_test_store.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace realm::game::queue {
namespace {

using common::IdentityClaims;
using common::IdentityTokenCodec;
using common::JsonCodec;
using test_https::https_exchange;

[[nodiscard]] std::string get_request(
    std::string_view target, const std::optional<std::string>& bearer = std::nullopt) {
    std::string request;
    request += "GET ";
    request += target;
    request += " HTTP/1.1\r\n";
    request += "Host: localhost\r\n";
    if (bearer.has_value()) {
        request += "Authorization: Bearer " + *bearer + "\r\n";
    }
    request += "Connection: close\r\n";
    request += "\r\n";
    return request;
}

[[nodiscard]] std::string_view body_of(const std::string& response) {
    const auto header_end = response.find("\r\n\r\n");
    return header_end == std::string::npos
               ? std::string_view{}
               : std::string_view{response}.substr(header_end + 4);
}

[[nodiscard]] int status_of(const std::string& response) {
    return std::stoi(response.substr(response.find(' ') + 1, 3));
}

using FakeStore = TestQueueStateStore;

class QueueServiceTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        ASSERT_EQ(
            ::setenv(
                "REALMMESH_IDENTITY_KEY_SEED",
                std::string{kSeedHex}.c_str(), 1),
            0);
        ASSERT_EQ(
            ::setenv(
                "REALMMESH_QUEUE_NUMBER_KEY_SEED",
                std::string{kSeedHex}.c_str(), 1),
            0);
        ASSERT_EQ(
            ::setenv(
                "REALMMESH_ADMISSION_GRANT_KEY_SEED",
                std::string{kGrantSeedHex}.c_str(), 1),
            0);
    }

    static void TearDownTestSuite() {
        static_cast<void>(::unsetenv("REALMMESH_IDENTITY_KEY_SEED"));
        static_cast<void>(::unsetenv("REALMMESH_QUEUE_NUMBER_KEY_SEED"));
        static_cast<void>(::unsetenv("REALMMESH_ADMISSION_GRANT_KEY_SEED"));
    }

    void SetUp() override {
        store_ = std::make_shared<FakeStore>();
        QueueConfig config;
        config.listen_address = "127.0.0.1";
        config.listen_port = 0;
        config.queue_number_kid = std::string{kKid};
        config.admission_grant_kid = std::string{kGrantKid};
        config.identity_kid = std::string{kIdentityKid};
        config.release_step = 100;
        config.release_interval = std::chrono::milliseconds{20};
        config.budget_interval = std::chrono::milliseconds{20};
        config.tls = network::TransportConfig::TlsServerIdentity{
            .certificate_chain_file = REALMMESH_TEST_TLS_CERTIFICATE,
            .private_key_file = REALMMESH_TEST_TLS_PRIVATE_KEY,
            .alpn = "http/1.1"};
        service_ = std::make_unique<QueueService>(
            std::move(config), store_, &metrics_);
        service_->start();
        driver_ = std::jthread([this] {
            while (!stopping_.load()) {
                service_->tick();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
        port_ = service_->local_endpoints().at(0).port;
    }

    void TearDown() override {
        stopping_.store(true);
        if (driver_.joinable()) driver_.join();
        service_->stop();
        service_.reset();
    }

    [[nodiscard]] IdentityTokenCodec identity_codec() const {
        return IdentityTokenCodec(
            common::parse_identity_seed_hex(kSeedHex),
            std::string{kIdentityKid});
    }

    [[nodiscard]] common::QueueNumberV2Codec queue_number_codec() const {
        const auto seed = common::parse_identity_seed_hex(kSeedHex);
        return common::QueueNumberV2Codec(
            common::QueueNumberV2SigningKey{
                .kid = std::string{kKid}, .seed = seed},
            {{.kid = std::string{kKid},
              .public_key = common::ed25519_public_key_from_seed(seed)}},
            std::chrono::seconds{3600});
    }

    [[nodiscard]] common::AdmissionGrantVerifier admission_grant_verifier()
        const {
        const auto seed = common::parse_identity_seed_hex(kGrantSeedHex);
        return common::AdmissionGrantVerifier(
            {{.kid = std::string{kGrantKid},
              .public_key = common::ed25519_public_key_from_seed(seed)}},
            {.issuer = "realmmesh/queue",
             .deployment_id = "development",
             .grant_window = std::chrono::seconds{300}});
    }

    [[nodiscard]] static std::string jti(std::string_view suffix) {
        std::string hex(32 - suffix.size(), 'a');
        hex += suffix;
        return hex;
    }

    [[nodiscard]] std::string identity_token(std::string_view jti_value) const {
        const auto now = std::chrono::system_clock::now();
        return identity_codec().issue(IdentityClaims{
            .issuer = "realmmesh/login-verify",
            .account_id = 4242,
            .jti = std::string{jti_value},
            .issued_at = now,
            .expires_at = now + std::chrono::seconds{1800},
        });
    }

    [[nodiscard]] std::optional<std::string> post_number(
        std::string_view suffix) const {
        const auto issued = post_number_with_identity(identity_token(jti(suffix)));
        if (!issued.has_value()) return std::nullopt;
        return issued->first;
    }

    [[nodiscard]] std::optional<std::pair<std::string, std::uint64_t>>
    post_number_with_identity(std::string_view identity) const {
        std::string body;
        body += "POST /v1/queue/tickets HTTP/1.1\r\n";
        body += "Host: localhost\r\n";
        body += "Authorization: Bearer " + std::string(identity) + "\r\n";
        body += "Content-Length: 0\r\n";
        body += "Connection: close\r\n";
        body += "\r\n";
        const auto exchanged = https_exchange(port_, body);
        if (!exchanged.has_value()) return std::nullopt;
        if (status_of(*exchanged) != 202) return std::nullopt;
        const auto payload = JsonCodec::decode(body_of(*exchanged));
        if (!payload.has_value()) return std::nullopt;
        const auto* token =
            std::get_if<std::string>(&payload->at("queue_number_token"));
        if (token == nullptr) return std::nullopt;
        const auto* number = std::get_if<std::int64_t>(&payload->at("number"));
        if (number == nullptr || *number <= 0) return std::nullopt;
        return std::pair{
            *token, static_cast<std::uint64_t>(*number)};
    }

    template <typename Predicate>
    static void wait_for(Predicate&& predicate) {
        for (int attempt = 0; attempt < 2000; ++attempt) {
            if (predicate()) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        ADD_FAILURE() << "condition not reached in wait_for";
    }

    static constexpr std::string_view kSeedHex =
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    static constexpr std::string_view kGrantSeedHex =
        "4ccd089b28ff96da9db6c346ec114e0f"
        "5b8a319f35aba624da8cf6ed4fb8a6fb";
    static constexpr std::string_view kKid = "queue-test-1";
    static constexpr std::string_view kGrantKid = "grant-test-1";
    static constexpr std::string_view kIdentityKid = "login-verify-test-1";
    static constexpr std::chrono::seconds kIdentityTtl{1800};

    observability::MetricsRegistry metrics_;
    std::shared_ptr<FakeStore> store_;
    std::unique_ptr<QueueService> service_;
    std::jthread driver_;
    std::atomic_bool stopping_{false};
    std::uint16_t port_{0};
};

TEST_F(QueueServiceTest, ServesHealthzOverTls) {
    const auto exchanged = https_exchange(port_, get_request("/healthz"));
    ASSERT_TRUE(exchanged.has_value());
    EXPECT_EQ(status_of(*exchanged), 200);
    EXPECT_EQ(body_of(*exchanged), "ok");
}

TEST_F(QueueServiceTest, IssuesAndReleasesByBudgetFrame) {
    const auto token = post_number("01");
    ASSERT_TRUE(token.has_value());

    const auto identity_now = std::chrono::system_clock::now();
    const auto number_claims = queue_number_codec().validate(
        *token, jti("01"), identity_now + kIdentityTtl, identity_now);
    ASSERT_TRUE(number_claims.has_value());
    EXPECT_EQ(number_claims->identity_jti, jti("01"));
    EXPECT_EQ(number_claims->number, 1U);

    const auto before = https_exchange(
        port_, get_request("/v1/queue/tickets/me", token));
    ASSERT_TRUE(before.has_value());
    const auto before_payload = JsonCodec::decode(body_of(*before));
    ASSERT_TRUE(before_payload.has_value());
    EXPECT_EQ(
        std::get<std::string>(before_payload->at("status")), "queued");

    store_->set_budgets(
        BudgetAggregate{.gateway_admission = 100, .realm_connections = 100});
    wait_for([this] { return !store_->saved().empty(); });

    const auto saved = store_->saved();
    ASSERT_EQ(saved.size(), 1U);
    EXPECT_EQ(saved.at(0).released_number, 1U);
    EXPECT_EQ(saved.at(0).next_number, 2U);
    ASSERT_EQ(saved.at(0).release_batches.size(), 1U);
    EXPECT_EQ(saved.at(0).release_batches.front().first_number, 1U);
    EXPECT_EQ(saved.at(0).release_batches.front().last_number, 1U);

    const auto after = https_exchange(
        port_, get_request("/v1/queue/tickets/me", token));
    ASSERT_TRUE(after.has_value());
    const std::string_view admitted_body = body_of(*after);
    EXPECT_TRUE(admitted_body.ends_with(R"("status":"admitted"})"));
    static constexpr std::string_view grant_marker = "\"admit_grant\":";
    const auto grant_at = admitted_body.find(grant_marker);
    ASSERT_NE(grant_at, std::string_view::npos);
    const auto grant_start = grant_at + grant_marker.size();
    const auto grant_end = admitted_body.find('}', grant_start);
    ASSERT_NE(grant_end, std::string_view::npos);
    const auto grant_payload = JsonCodec::decode(
        admitted_body.substr(grant_start, grant_end - grant_start + 1));
    ASSERT_TRUE(grant_payload.has_value());
    EXPECT_EQ(std::get<std::int64_t>(grant_payload->at("number")), 1);
    const auto* grant = std::get_if<std::string>(
        &grant_payload->at("admission_grant"));
    ASSERT_NE(grant, nullptr);
    const auto grant_now = std::chrono::system_clock::now();
    const auto grant_claims = admission_grant_verifier().validate(
        *grant, jti("01"), grant_now + kIdentityTtl, grant_now);
    ASSERT_TRUE(grant_claims.has_value());
    EXPECT_EQ(grant_claims->identity_jti, jti("01"));
    EXPECT_EQ(grant_claims->queue_number, 1U);

    const auto progress = https_exchange(port_, get_request("/v1/queue/progress"));
    ASSERT_TRUE(progress.has_value());
    const auto progress_payload = JsonCodec::decode(body_of(*progress));
    ASSERT_TRUE(progress_payload.has_value());
    EXPECT_EQ(
        std::get<std::int64_t>(progress_payload->at("released_number")), 1);
}

TEST_F(QueueServiceTest, RejectsLegacyAdmittedQueueNumberAtQueryBoundary) {
    const test_support::LegacyQueueNumberCodec legacy(
        common::parse_identity_seed_hex(kSeedHex), std::string{kKid});
    const auto now = std::chrono::system_clock::now();
    const auto legacy_token = legacy.issue(
        test_support::LegacyQueueNumberClaims{
            .number = 1,
            .admitted = true,
            .issued_at = now,
            .expires_at = now + std::chrono::seconds{300}});

    const auto response = https_exchange(
        port_, get_request("/v1/queue/tickets/me", legacy_token));
    ASSERT_TRUE(response.has_value());
    EXPECT_EQ(status_of(*response), 401);
    const auto payload = JsonCodec::decode(body_of(*response));
    ASSERT_TRUE(payload.has_value());
    EXPECT_EQ(
        std::get<std::int64_t>(payload->at("code")),
        QueueHandler::error_invalid_number);
}

TEST_F(QueueServiceTest, FailedSnapshotWriteDoesNotPublishRelease) {
    const auto token = post_number("01");
    ASSERT_TRUE(token.has_value());
    store_->set_save_success(false);
    store_->set_budgets(
        BudgetAggregate{.gateway_admission = 100, .realm_connections = 100});
    wait_for([this] { return store_->save_attempts() != 0; });

    const auto blocked = https_exchange(
        port_, get_request("/v1/queue/tickets/me", token));
    ASSERT_TRUE(blocked.has_value());
    const auto blocked_payload = JsonCodec::decode(body_of(*blocked));
    ASSERT_TRUE(blocked_payload.has_value());
    EXPECT_EQ(
        std::get<std::string>(blocked_payload->at("status")), "queued");
    EXPECT_TRUE(store_->saved().empty());

    store_->set_save_success(true);
    wait_for([this] { return !store_->saved().empty(); });
    const auto released = https_exchange(
        port_, get_request("/v1/queue/tickets/me", token));
    ASSERT_TRUE(released.has_value());
    EXPECT_NE(body_of(*released).find(R"("status":"admitted")"),
              std::string_view::npos);
}

TEST_F(QueueServiceTest, MetricsTrackIssueAdmitAndProgress) {
    wait_for([this] {
        return metrics_.render().find("tickets_issued_total 0\n") !=
               std::string::npos;
    });
    const std::string idle = metrics_.render();
    EXPECT_NE(idle.find("released_number 0\n"), std::string::npos);
    EXPECT_NE(idle.find("queue_length_est 0\n"), std::string::npos);
    EXPECT_NE(idle.find("admit_rate "), std::string::npos);

    const auto token = post_number("01");
    ASSERT_TRUE(token.has_value());
    wait_for([this] {
        return metrics_.render().find("tickets_issued_total 1\n") !=
               std::string::npos;
    });
    const std::string issued = metrics_.render();
    EXPECT_NE(issued.find("queue_length_est 1\n"), std::string::npos);
    EXPECT_EQ(issued.find("admit_batches_total"), std::string::npos);

    store_->set_budgets(
        BudgetAggregate{.gateway_admission = 100, .realm_connections = 100});
    wait_for([this] {
        const std::string text = metrics_.render();
        return text.find("admit_batches_total 1\n") != std::string::npos &&
               text.find("released_number 1\n") != std::string::npos;
    });
    const std::string admitted = metrics_.render();
    EXPECT_NE(admitted.find("queue_length_est 0\n"), std::string::npos);

    ASSERT_TRUE(
        https_exchange(port_, get_request("/v1/queue/progress")).has_value());
    wait_for([this] {
        return metrics_.render().find("progress_requests_total 1\n") !=
               std::string::npos;
    });
}

TEST_F(QueueServiceTest, FailClosedWhenBudgetsUnavailable) {
    const auto token = post_number("01");
    ASSERT_TRUE(token.has_value());
    store_->set_budgets(std::nullopt);
    std::this_thread::sleep_for(std::chrono::milliseconds{60});
    EXPECT_TRUE(store_->saved().empty());

    const auto progress = https_exchange(port_, get_request("/v1/queue/progress"));
    ASSERT_TRUE(progress.has_value());
    const auto progress_payload = JsonCodec::decode(body_of(*progress));
    ASSERT_TRUE(progress_payload.has_value());
    EXPECT_EQ(
        std::get<std::int64_t>(progress_payload->at("released_number")), 0);
}

TEST_F(QueueServiceTest, RestoresWaterLevelsFromColdBackup) {
    stopping_.store(true);
    if (driver_.joinable()) driver_.join();
    store_->set_snapshot(QueueSnapshot{
        .released_number = 5,
        .next_number = 6,
        .admit_rate = 0,
        .release_batches_pruned_through = 5,
    });
    service_->stop();
    service_->start();
    port_ = service_->local_endpoints().at(0).port;
    stopping_.store(false);
    driver_ = std::jthread([this] {
        while (!stopping_.load()) {
            service_->tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });

    const auto progress = https_exchange(port_, get_request("/v1/queue/progress"));
    ASSERT_TRUE(progress.has_value());
    const auto progress_payload = JsonCodec::decode(body_of(*progress));
    ASSERT_TRUE(progress_payload.has_value());
    EXPECT_EQ(
        std::get<std::int64_t>(progress_payload->at("released_number")), 5);

    const auto token = post_number("01");
    ASSERT_TRUE(token.has_value());
    const auto claims_now = std::chrono::system_clock::now();
    const auto claims = queue_number_codec().validate(
        *token, jti("01"), claims_now + kIdentityTtl, claims_now);
    ASSERT_TRUE(claims.has_value());
    EXPECT_EQ(claims->number, 6U);
}

TEST_F(QueueServiceTest, RestartRecoversAcknowledgedIssueAndReleasePosition) {
    const auto identity = identity_token(jti("01"));
    const auto first = post_number_with_identity(identity);
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(first->second, 1U);

    store_->set_budgets(
        BudgetAggregate{.gateway_admission = 100, .realm_connections = 100});
    wait_for([this] {
        const auto saved = store_->saved();
        return !saved.empty() && saved.back().released_number == 1U;
    });

    stopping_.store(true);
    if (driver_.joinable()) driver_.join();
    service_->stop();
    service_->start();
    port_ = service_->local_endpoints().at(0).port;
    stopping_.store(false);
    driver_ = std::jthread([this] {
        while (!stopping_.load()) {
            service_->tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });

    const auto replay = post_number_with_identity(identity);
    ASSERT_TRUE(replay.has_value());
    EXPECT_EQ(replay->second, first->second);
    EXPECT_EQ(replay->first, first->first);
    const auto query = https_exchange(
        port_, get_request("/v1/queue/tickets/me", replay->first));
    ASSERT_TRUE(query.has_value());
    EXPECT_EQ(status_of(*query), 200);
    EXPECT_NE(body_of(*query).find("\"status\":\"admitted\""),
              std::string_view::npos);
}

}
}
