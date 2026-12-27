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

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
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
        start_service();
    }

    void start_service() {
        service_->start();
        stopping_.store(false);
        driver_ = std::jthread([this] {
            while (!stopping_.load()) {
                service_->tick();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
        port_ = service_->local_endpoints().at(0).port;
    }

    void stop_service() {
        stopping_.store(true);
        if (driver_.joinable()) driver_.join();
        service_->stop();
    }

    void TearDown() override {
        stop_service();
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

    [[nodiscard]] std::optional<std::string> post_response(
        std::string_view identity) const {
        std::string body;
        body += "POST /v1/queue/tickets HTTP/1.1\r\n";
        body += "Host: localhost\r\n";
        body += "Authorization: Bearer " + std::string(identity) + "\r\n";
        body += "Content-Length: 0\r\n";
        body += "Connection: close\r\n";
        body += "\r\n";
        return https_exchange(port_, body);
    }

    [[nodiscard]] std::optional<std::pair<std::string, std::uint64_t>>
    post_number_with_identity(std::string_view identity) const {
        const auto exchanged = post_response(identity);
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

    void wait_for_in_flight(std::size_t count) {
        const auto gauge = "issue_in_flight " + std::to_string(count) + "\n";
        wait_for([&] { return metrics_.render().find(gauge) != std::string::npos; });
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

TEST_F(QueueServiceTest, SlowCommitKeepsProgressLiveAndQueuesOneOrderedBatch) {
    const auto identity = identity_token(jti("01"));
    store_->pause_issuance(true);
    std::optional<std::pair<std::string, std::uint64_t>> first;
    std::jthread writer([&] { first = post_number_with_identity(identity); });
    wait_for([this] { return !store_->batch_sizes().empty(); });

    const auto response = https_exchange(port_, get_request("/v1/queue/progress"));
    ASSERT_TRUE(response);
    ASSERT_EQ(status_of(*response), 200);
    ASSERT_NE(metrics_.render().find("issue_in_flight 1\n"), std::string::npos);
    EXPECT_NE(body_of(*response).find("\"released_number\":0"),
              std::string_view::npos);
    store_->set_budgets(BudgetAggregate{100, 100});
    std::array<decltype(first), 5> replies;
    std::vector<std::jthread> requests;
    for (std::size_t i = 0; i < replies.size(); ++i) {
        requests.emplace_back([&, i] {
            const auto attempt = i == 2 ? identity
                                        : identity_token(jti(std::to_string(i + 2)));
            replies[i] = post_number_with_identity(attempt);
        });
        wait_for_in_flight(i + 2);
        ASSERT_FALSE(HasFailure());
    }
    EXPECT_TRUE(store_->saved().empty());
    EXPECT_EQ(store_->batch_sizes(), (std::vector<std::size_t>{1}));
    store_->pause_issuance(false);
    writer.join();
    requests.clear();
    ASSERT_TRUE(first);
    EXPECT_EQ(first->second, 1U);
    const std::array expected{2U, 3U, 1U, 4U, 5U};
    for (std::size_t i = 0; i < replies.size(); ++i) {
        ASSERT_TRUE(replies[i]);
        EXPECT_EQ(replies[i]->second, expected[i]);
    }
    EXPECT_EQ(replies[2], first);
    EXPECT_EQ(store_->batch_sizes(), (std::vector<std::size_t>{1, 5}));
    wait_for([this] {
        const auto saved = store_->saved();
        return !saved.empty() && saved.back().released_number == 5;
    });
    const auto saved = store_->saved();
    ASSERT_FALSE(saved.empty());
    EXPECT_EQ(saved.back().next_number, 6U);
    const auto metrics = metrics_.render();
    EXPECT_NE(metrics.find("issue_batches_total 2\n"), std::string::npos);
    EXPECT_NE(metrics.find("tickets_issued_total 5\n"), std::string::npos);
}

TEST_F(QueueServiceTest, MixedBatchKeepsOriginalTicketsAndUsesCurrentReleaseRate) {
    using namespace std::chrono_literals;
    stop_service();
    const auto now = std::chrono::floor<std::chrono::seconds>(
        std::chrono::system_clock::now());
    const auto issued_at = now - 90s;
    const auto expiry = issued_at + kIdentityTtl;
    std::vector<QueueIssueIdentity> original;
    for (int i = 1; i <= 30; ++i) {
        original.push_back({jti(std::to_string(i)), expiry});
    }
    auto seeded = store_->issue_batch(original, issued_at, {});
    ASSERT_TRUE(seeded);
    auto& snapshot = seeded->snapshot;
    snapshot.released_number = 30;
    snapshot.release_batches = {{1, 10, now - 30s}, {11, 30, now - 1s}};
    snapshot.admit_rate = 3;
    store_->set_snapshot(snapshot);
    start_service();

    const auto replay = [&](std::size_t number) {
        return identity_codec().issue(IdentityClaims{
            .issuer = "realmmesh/login-verify",
            .account_id = 4242,
            .jti = original.at(number - 1).identity_jti,
            .issued_at = issued_at,
            .expires_at = expiry,
        });
    };
    const std::array tokens{replay(1), identity_token(jti("32")),
                            replay(11), identity_token(jti("33"))};
    store_->pause_issuance(true);
    std::optional<std::string> gate;
    std::jthread writer([&] { gate = post_number("31"); });
    wait_for([this] { return store_->batch_sizes().size() == 2; });
    std::array<std::optional<std::string>, 4> replies;
    std::vector<std::jthread> requests;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        requests.emplace_back([&, i] { replies[i] = post_response(tokens[i]); });
        wait_for_in_flight(i + 2);
        ASSERT_FALSE(HasFailure());
    }
    store_->pause_issuance(false);
    writer.join();
    requests.clear();
    ASSERT_TRUE(gate);
    EXPECT_EQ(store_->batch_sizes(), (std::vector<std::size_t>{30, 1, 4}));
    const std::array numbers{1U, 32U, 11U, 33U};
    const std::array wait_seconds{0U, 1U, 0U, 2U};
    for (std::size_t i = 0; i < replies.size(); ++i) {
        ASSERT_TRUE(replies[i]);
        ASSERT_EQ(status_of(*replies[i]), 202);
        const auto payload = JsonCodec::decode(body_of(*replies[i]));
        ASSERT_TRUE(payload);
        EXPECT_EQ(std::get<std::int64_t>(payload->at("number")), numbers[i]);
        EXPECT_EQ(std::get<std::int64_t>(payload->at("estimated_wait_seconds")),
                  wait_seconds[i]);
        if (numbers[i] <= snapshot.released_number) {
            const auto expected = queue_number_codec().issue({
                original.at(numbers[i] - 1).identity_jti, numbers[i], issued_at, expiry});
            EXPECT_EQ(std::get<std::string>(payload->at("queue_number_token")), expected);
        }
    }
    const auto saved = store_->load_snapshot();
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->release_batches, snapshot.release_batches);
    EXPECT_EQ(saved->next_number, 34U);
}

TEST_F(QueueServiceTest, ExpiresWaitingRequestsBeforeTheyReachStorage) {
    using namespace std::chrono_literals;
    store_->pause_issuance(true);
    std::optional<std::string> first;
    std::jthread writer([&] { first = post_number("01"); });
    wait_for([this] { return !store_->batch_sizes().empty(); });
    const auto identity = identity_token(jti("02"));
    std::optional<std::string> timed_out;
    std::optional<std::string> expired;
    std::jthread valid_request([&] { timed_out = post_response(identity); });
    std::jthread expiring_request([&] {
        const auto expiry = std::chrono::ceil<std::chrono::seconds>(
            std::chrono::system_clock::now()) + 1s;
        expired = post_response(identity_codec().issue(IdentityClaims{
            .issuer = "realmmesh/login-verify",
            .account_id = 4242,
            .jti = jti("03"),
            .issued_at = expiry - kIdentityTtl,
            .expires_at = expiry,
        }));
    });
    wait_for_in_flight(3);
    valid_request.join();
    expiring_request.join();
    store_->pause_issuance(false);
    writer.join();
    ASSERT_TRUE(first);
    ASSERT_TRUE(timed_out);
    EXPECT_EQ(status_of(*timed_out), 503);
    EXPECT_NE(timed_out->find("Retry-After: 1"), std::string::npos);
    ASSERT_TRUE(expired);
    EXPECT_EQ(status_of(*expired), 401);
    EXPECT_EQ(expired->find("Retry-After:"), std::string::npos);
    const auto payload = JsonCodec::decode(body_of(*expired));
    ASSERT_TRUE(payload);
    EXPECT_EQ(std::get<std::int64_t>(payload->at("code")),
              QueueHandler::error_invalid_credentials);
    EXPECT_EQ(store_->batch_sizes(), (std::vector<std::size_t>{1}));
    const auto retry = post_number_with_identity(identity);
    ASSERT_TRUE(retry);
    EXPECT_EQ(retry->second, 2U);
}

TEST_F(QueueServiceTest, UnknownSecondCommitPreservesConfirmedPrefixAndStopsReleases) {
    store_->pause_issuance(true);
    store_->throw_after_commit(3);
    std::jthread first([&] { EXPECT_TRUE(post_number("01")); });
    wait_for([this] { return !store_->batch_sizes().empty(); });

    constexpr std::size_t size = queue_issue_batch_limit + 8;
    std::array<std::optional<std::string>, size> replies;
    std::vector<std::jthread> requests;
    for (std::size_t i = 0; i < size; ++i) {
        requests.emplace_back([&, i] {
            replies[i] = post_response(identity_token(jti(std::to_string(i + 2))));
        });
    }
    wait_for([this] {
        return metrics_.render().find(
                   "issue_in_flight " + std::to_string(size + 1) + "\n") !=
               std::string::npos;
    });
    store_->pause_issuance(false);
    first.join();
    requests.clear();
    std::vector<std::uint64_t> confirmed;
    for (const auto& reply : replies) {
        ASSERT_TRUE(reply);
        const auto payload = JsonCodec::decode(body_of(*reply));
        ASSERT_TRUE(payload);
        if (status_of(*reply) == 202) {
            confirmed.push_back(static_cast<std::uint64_t>(
                std::get<std::int64_t>(payload->at("number"))));
        } else {
            EXPECT_EQ(status_of(*reply), 503);
            EXPECT_NE(reply->find("Retry-After: 1"), std::string::npos);
            EXPECT_EQ(std::get<std::int64_t>(payload->at("code")), 2002);
        }
    }
    std::sort(confirmed.begin(), confirmed.end());
    ASSERT_EQ(confirmed.size(), queue_issue_batch_limit);
    for (std::size_t i = 0; i < confirmed.size(); ++i) {
        EXPECT_EQ(confirmed[i], i + 2U);
    }
    store_->set_budgets(BudgetAggregate{100, 100});
    std::this_thread::sleep_for(std::chrono::milliseconds{60});
    const auto unavailable = post_response(identity_token(jti("fe")));
    ASSERT_TRUE(unavailable);
    EXPECT_EQ(status_of(*unavailable), 503);
    EXPECT_TRUE(store_->saved().empty());
    EXPECT_EQ(store_->batch_sizes(),
              (std::vector<std::size_t>{1, queue_issue_batch_limit, 8}));
    const auto snapshot = store_->load_snapshot();
    ASSERT_TRUE(snapshot);
    EXPECT_EQ(snapshot->next_number, size + 2);
    EXPECT_NE(metrics_.render().find("issue_blocked 1\n"), std::string::npos);
    EXPECT_NE(metrics_.render().find(
                  "tickets_issued_total " +
                  std::to_string(queue_issue_batch_limit + 1) + "\n"),
              std::string::npos);
}

TEST_F(QueueServiceTest, RetriesWhenStorageWasUnavailableBeforeCommit) {
    store_->set_issue_available(false);
    const auto identity = identity_token(jti("01"));
    const auto first = post_response(identity);
    ASSERT_TRUE(first);
    EXPECT_EQ(status_of(*first), 503);
    EXPECT_NE(metrics_.render().find("issue_blocked 0\n"), std::string::npos);
    store_->set_issue_available(true);
    const auto retry = post_response(identity);
    ASSERT_TRUE(retry);
    EXPECT_EQ(status_of(*retry), 202);
    EXPECT_EQ(store_->batch_sizes(), (std::vector<std::size_t>{1, 1}));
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

TEST_F(QueueServiceTest, ConcurrentScrapesKeepIssueAndReleaseMetricsConsistent) {
    constexpr int tickets = 32;
    wait_for([this] {
        return metrics_.render().find("queue_length_est 0\n") != std::string::npos;
    });
    ASSERT_FALSE(HasFailure());

    std::atomic_bool saw_issuance{false};
    std::atomic_bool done{false};
    std::optional<std::string> inconsistent;
    std::jthread reader([&](std::stop_token stop) {
        while (!stop.stop_requested()) {
            auto text = metrics_.render();
            const auto metric = [&](std::string_view prefix, int missing = -1) {
                const auto start = text.find(prefix);
                if (start == std::string::npos) return missing;
                const auto* end = text.data() + text.size();
                int value{};
                const auto [next, error] = std::from_chars(
                    text.data() + start + prefix.size(), end, value);
                return error == std::errc{} && next != end && *next == '\n'
                    ? value : -1;
            };
            const auto issued = metric("\ntickets_issued_total ");
            const auto released = metric("\nreleased_number ");
            const auto queued = metric("\nqueue_length_est ");
            const auto batches = metric("\nadmit_batches_total ", 0);
            if (issued > tickets || released < 0 || issued < released ||
                issued - released != queued || released != batches) {
                inconsistent = std::move(text);
                break;
            }
            if (issued > 0) saw_issuance.store(true);
            if (released == tickets) break;
        }
        done.store(true);
    });

    for (int i = 1; i <= tickets && !done.load(); ++i) {
        const auto identity = identity_token(jti(std::to_string(i)));
        const auto issued = post_number_with_identity(identity);
        ASSERT_TRUE(issued);
        ASSERT_EQ(issued->second, static_cast<std::uint64_t>(i));
        if (i == 1) {
            wait_for([&] { return saw_issuance.load() || done.load(); });
            ASSERT_FALSE(HasFailure());
            store_->set_budgets(BudgetAggregate{1, 1});
        }
    }
    wait_for([&] { return done.load(); });
    reader.request_stop();
    reader.join();
    ASSERT_FALSE(inconsistent) << inconsistent.value_or("");
    EXPECT_EQ(store_->saved().size(), static_cast<std::size_t>(tickets));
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
    stop_service();
    store_->set_snapshot(QueueSnapshot{
        .released_number = 5,
        .next_number = 6,
        .admit_rate = 0,
        .release_batches_pruned_through = 5,
    });
    start_service();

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

    stop_service();
    start_service();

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
