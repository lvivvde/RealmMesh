#include "realmmesh/game/client/login_chain.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace realm::game::client {
namespace {

using std::chrono::milliseconds;

namespace net_client = ::realm::network::client;

[[nodiscard]] PortStatus failure_of(ChainFailure failure,
                                    std::string detail = {},
                                    bool credential_expired = false,
                                    PortRecovery recovery = PortRecovery::Retry) {
    return PortStatus::error(
        failure, std::move(detail), credential_expired,
        PortFailureCategory::Protocol,
        credential_expired ? PortRecovery::Restart : recovery);
}

template <typename T>
[[nodiscard]] PortValue<T> ok_value(T value) {
    PortValue<T> result;
    result.value = std::move(value);
    result.status = PortStatus::success();
    return result;
}

template <typename T>
[[nodiscard]] PortValue<T> failed_value(ChainFailure failure,
                                       std::string detail = {},
                                       bool credential_expired = false) {
    PortValue<T> result;
    result.status = failure_of(failure, std::move(detail), credential_expired);
    return result;
}

[[nodiscard]] PortValue<VerifyResult> verified(std::string identity_token) {
    VerifyResult value;
    value.identity_token = std::move(identity_token);
    return ok_value(std::move(value));
}

[[nodiscard]] PortValue<TicketResult> ticketed(std::string token,
                                              std::uint64_t number) {
    TicketResult value;
    value.queue_number_token = std::move(token);
    value.number = number;
    return ok_value(std::move(value));
}

[[nodiscard]] PortValue<ProgressResult> progress(std::uint64_t released,
                                                double admit_rate) {
    return ok_value(ProgressResult{released, admit_rate});
}

[[nodiscard]] PortValue<TicketMeResult> queued_at(std::uint64_t position) {
    TicketMeResult value;
    value.position = position;
    return ok_value(std::move(value));
}

[[nodiscard]] PortValue<TicketMeResult> admitted_with(
    std::string grant_token,
    std::chrono::seconds grace = std::chrono::seconds{300}) {
    TicketMeResult value;
    value.admission_grant = std::move(grant_token);
    value.admission_grant_ttl = grace;
    return ok_value(std::move(value));
}

[[nodiscard]] PortValue<HandoffResult> handed_off(std::string ticket,
                                                 std::uint16_t realm_port) {
    HandoffResult value;
    value.enter_realm_ticket = std::move(ticket);
    value.realm_endpoints.push_back(net_client::EndpointCandidate{
        .protocol = network::TransportProtocol::Quic,
        .host = "127.0.0.1",
        .port = 1,
        .priority = 1,
    });
    value.realm_endpoints.push_back(net_client::EndpointCandidate{
        .protocol = network::TransportProtocol::TlsTcp,
        .host = "127.0.0.1",
        .port = realm_port,
        .priority = 2,
    });
    return ok_value(std::move(value));
}

class ScriptedTransport final : public LoginChainTransport {
public:
    class ScriptedGatewaySession final : public GatewaySession {
    public:
        explicit ScriptedGatewaySession(int& closes) : closes_(closes) {}
        ~ScriptedGatewaySession() override { ++closes_; }

    private:
        int& closes_;
    };

    class ScriptedRealmSession final : public RealmSession {
    public:
        explicit ScriptedRealmSession(int& closes) : closes_(closes) {}
        ~ScriptedRealmSession() override { close(); }
        [[nodiscard]] bool heartbeat(TimePoint) override { return !closed_; }
        void close() noexcept override {
            if (!closed_) {
                ++closes_;
                closed_ = true;
            }
        }
        [[nodiscard]] RealmReply<RealmRoster> list_characters(
            TimePoint) override {
            return {};
        }
        [[nodiscard]] RealmReply<RealmCharacterView> create_character(
            std::string_view, TimePoint) override {
            return {};
        }
        [[nodiscard]] RealmReply<RealmSelection> select_character(
            std::uint64_t, TimePoint) override {
            return {};
        }
        [[nodiscard]] RealmReply<RealmTraining> train(
            std::uint64_t, TimePoint) override {
            return {};
        }
        [[nodiscard]] RealmReply<RealmCharacterView> expedition_letter(
            bool, TimePoint) override {
            return {};
        }
        [[nodiscard]] RealmReply<RealmCharacterView> redeem_camp_supply(
            std::uint64_t, TimePoint) override {
            return {};
        }
        [[nodiscard]] RealmReply<RealmCharacterView> set_training_token_equipped(
            bool, TimePoint) override {
            return {};
        }
        [[nodiscard]] RealmReply<RealmCharacterView> set_star_chart_rubbing_equipped(
            bool, TimePoint) override {
            return {};
        }

    private:
        int& closes_;
        bool closed_{false};
    };

    [[nodiscard]] static const auto& pick(const auto& script, int calls) {
        if (script.empty()) {
            static const std::decay_t<decltype(script.front())> fallback{};
            return fallback;
        }
        const auto index = static_cast<std::size_t>(
            std::min<int>(calls, static_cast<int>(script.size()) - 1));
        return script.at(index);
    }

    PortValue<VerifyResult> verify(std::string_view account,
                                   std::string_view credential,
                                   TimePoint deadline) override {
        deadlines.push_back(deadline);
        last_account = std::string{account};
        last_credential = std::string{credential};
        return pick(verify_results, verify_calls++);
    }

    PortValue<TicketResult> take_ticket(std::string_view identity_token,
                                        TimePoint deadline) override {
        deadlines.push_back(deadline);
        last_identity_token = std::string{identity_token};
        return pick(ticket_results, ticket_calls++);
    }

    PortValue<ProgressResult> poll_progress(TimePoint deadline) override {
        deadlines.push_back(deadline);
        return pick(progress_results, progress_calls++);
    }

    PortValue<TicketMeResult> ticket_me(std::string_view queue_number_token,
                                        TimePoint deadline) override {
        deadlines.push_back(deadline);
        last_number_token = std::string{queue_number_token};
        return pick(me_results, me_calls++);
    }

    PortValue<std::unique_ptr<GatewaySession>> connect_gateway(
        std::span<const net_client::EndpointCandidate> candidates,
        TimePoint deadline) override {
        deadlines.push_back(deadline);
        gateway_candidates.assign(candidates.begin(), candidates.end());
        PortValue<std::unique_ptr<GatewaySession>> result;
        result.status = pick(gateway_results, gateway_calls++);
        if (gateway_calls == 1 && first_gateway_delay > milliseconds::zero()) {
            std::this_thread::sleep_until(
                std::min(deadline, Clock::now() + first_gateway_delay));
        }
        if (result.status.ok) {
            result.value =
                std::make_unique<ScriptedGatewaySession>(gateway_closes);
        }
        return result;
    }

    PortStatus attach(GatewaySession&,
                      std::string_view identity_token,
                      std::string_view admission_grant,
                      TimePoint deadline) override {
        attach_times.push_back(Clock::now());
        deadlines.push_back(deadline);
        last_identity_token = std::string{identity_token};
        last_admission_grant = std::string{admission_grant};
        return pick(attach_results, attach_calls++);
    }

    PortValue<HandoffResult> await_handoff(GatewaySession&,
                                           TimePoint deadline) override {
        deadlines.push_back(deadline);
        return pick(handoff_results, handoff_calls++);
    }

    PortValue<std::unique_ptr<RealmSession>> connect_realm(
        std::span<const net_client::EndpointCandidate> candidates,
        TimePoint deadline) override {
        deadlines.push_back(deadline);
        realm_candidates.assign(candidates.begin(), candidates.end());
        PortValue<std::unique_ptr<RealmSession>> result;
        result.status = pick(realm_connect_results, realm_connect_calls++);
        if (result.status.ok) {
            result.value = std::make_unique<ScriptedRealmSession>(realm_closes);
        }
        return result;
    }

    PortStatus enter_realm(RealmSession&,
                           std::string_view enter_realm_ticket,
                           TimePoint deadline) override {
        deadlines.push_back(deadline);
        last_enter_realm_ticket = std::string{enter_realm_ticket};
        return pick(realm_redeem_results, realm_redeem_calls++);
    }

    std::vector<PortValue<VerifyResult>> verify_results{verified("identity-1")};
    std::vector<PortValue<TicketResult>> ticket_results{
        ticketed("number-token-1", 100)};
    std::vector<PortValue<ProgressResult>> progress_results{progress(0, 10.0)};
    std::vector<PortValue<TicketMeResult>> me_results{queued_at(100)};
    std::vector<PortStatus> gateway_results{PortStatus::success()};
    std::vector<PortStatus> attach_results{PortStatus::success()};
    std::vector<PortValue<HandoffResult>> handoff_results{
        handed_off("enter-realm-ticket-1", 9000)};
    std::vector<PortStatus> realm_connect_results{PortStatus::success()};
    std::vector<PortStatus> realm_redeem_results{PortStatus::success()};

    int verify_calls{0};
    int ticket_calls{0};
    int progress_calls{0};
    int me_calls{0};
    int gateway_calls{0};
    int attach_calls{0};
    int handoff_calls{0};
    int realm_connect_calls{0};
    int realm_redeem_calls{0};
    int gateway_closes{0};
    int realm_closes{0};
    milliseconds first_gateway_delay{0};

    std::string last_account;
    std::string last_credential;
    std::string last_identity_token;
    std::string last_number_token;
    std::string last_admission_grant;
    std::string last_enter_realm_ticket;
    std::vector<net_client::EndpointCandidate> gateway_candidates;
    std::vector<net_client::EndpointCandidate> realm_candidates;
    std::vector<TimePoint> attach_times;
    std::vector<TimePoint> deadlines;
};

[[nodiscard]] LoginChainConfig fast_config() {
    LoginChainConfig config;
    config.poll.initial_interval = milliseconds{20};
    config.poll.far_interval = milliseconds{20};
    config.poll.near_interval = milliseconds{1};
    config.poll.min_interval = milliseconds{0};
    config.poll.backoff_cap = milliseconds{40};
    config.poll.jitter_ratio = 0.0;
    config.gateway_retry_delay = milliseconds{1};
    config.realm_retry_delay = milliseconds{1};
    config.gateway_endpoints.push_back(net_client::EndpointCandidate{
        .protocol = network::TransportProtocol::TlsTcp,
        .host = "127.0.0.1",
        .port = 8000,
        .priority = 1,
    });
    return config;
}

[[nodiscard]] TimePoint few_seconds_from_now() {
    return Clock::now() + std::chrono::seconds{5};
}

[[nodiscard]] LoginResult run_full(LoginChain& chain,
                                   std::string account,
                                   std::string credential,
                                   TimePoint deadline) {
    return chain.run(LoginRun::full(std::move(account), std::move(credential),
                                    deadline));
}

[[nodiscard]] const LoginFailure& failure_of(const LoginResult& result) {
    EXPECT_FALSE(result.succeeded());
    EXPECT_NE(result.failure(), nullptr);
    return *result.failure();
}

[[nodiscard]] const FullSuccess& full_success_of(const LoginResult& result) {
    EXPECT_TRUE(result.succeeded());
    EXPECT_NE(result.success(), nullptr);
    const auto* success = std::get_if<FullSuccess>(result.success());
    EXPECT_NE(success, nullptr);
    return *success;
}

TEST(LoginChainTest, HappyPathWalksSevenStatesAndFillsCredentials) {
    ScriptedTransport transport;
    transport.progress_results = {progress(0, 10.0), progress(100, 10.0)};
    transport.me_results = {queued_at(100), admitted_with("grant-1")};

    LoginChain chain(transport, fast_config());
    const auto result =
        run_full(chain, "alice", "secret", few_seconds_from_now());

    EXPECT_TRUE(result.succeeded());
    const auto& success = full_success_of(result);
    EXPECT_NE(success.session, nullptr);
    EXPECT_EQ(success.number, 100U);

    EXPECT_EQ(transport.last_account, "alice");
    EXPECT_EQ(transport.last_credential, "secret");
    EXPECT_EQ(transport.last_admission_grant, "grant-1");
    EXPECT_EQ(transport.last_enter_realm_ticket, "enter-realm-ticket-1");

    EXPECT_EQ(transport.verify_calls, 1);
    EXPECT_EQ(transport.ticket_calls, 1);
    EXPECT_EQ(transport.progress_calls, 2);
    EXPECT_EQ(transport.me_calls, 2);
    EXPECT_EQ(transport.gateway_calls, 1);
    EXPECT_EQ(transport.attach_calls, 1);
    EXPECT_EQ(transport.handoff_calls, 1);
    EXPECT_EQ(transport.realm_connect_calls, 1);
    EXPECT_EQ(transport.realm_redeem_calls, 1);
    EXPECT_EQ(transport.gateway_closes, 1);
    EXPECT_EQ(transport.realm_closes, 0);

    ASSERT_EQ(transport.realm_candidates.size(), 2U);
    EXPECT_EQ(transport.realm_candidates.at(0).priority, 1U);
    EXPECT_EQ(transport.realm_candidates.at(1).port, 9000);
}

TEST(LoginChainTest, VerifyRejectionReturnsToIdle) {
    ScriptedTransport transport;
    transport.verify_results = {
        failed_value<VerifyResult>(ChainFailure::VerifyRejected, "凭据不符")};

    LoginChain chain(transport, fast_config());
    const auto result =
        run_full(chain, "alice", "wrong", few_seconds_from_now());

    EXPECT_FALSE(result.succeeded());
    const auto& failure = failure_of(result);
    EXPECT_EQ(failure.stage, LoginStage::Idle);
    EXPECT_EQ(failure.reason, ChainFailure::VerifyRejected);
    EXPECT_EQ(failure.detail, "凭据不符");
    EXPECT_EQ(transport.ticket_calls, 0);
}

TEST(LoginChainTest, BusyVerifierIsRetriedAfterSuggestedDelay) {
    ScriptedTransport transport;
    PortValue<VerifyResult> busy;
    busy.status = PortStatus::error(
        ChainFailure::VerifyRejected, "健全服繁忙", false,
        PortFailureCategory::Protocol, PortRecovery::Retry,
        std::chrono::seconds{1});
    transport.verify_results = {busy, verified("identity-1")};
    transport.progress_results = {progress(0, 10.0), progress(100, 10.0)};
    transport.me_results = {queued_at(100), admitted_with("grant-1")};

    LoginChain chain(transport, fast_config());
    const auto started = Clock::now();
    const auto result =
        run_full(chain, "alice", "secret", few_seconds_from_now());

    EXPECT_TRUE(result.succeeded());
    EXPECT_EQ(transport.verify_calls, 2);
    EXPECT_GE(Clock::now() - started, std::chrono::seconds{1});
}

TEST(LoginChainTest, TicketRejectionReturnsToIdleBeforePolling) {
    ScriptedTransport transport;
    transport.ticket_results = {
        failed_value<TicketResult>(ChainFailure::TicketRejected, "取号被拒")};

    LoginChain chain(transport, fast_config());
    const auto result =
        run_full(chain, "alice", "secret", few_seconds_from_now());

    EXPECT_FALSE(result.succeeded());
    const auto& failure = failure_of(result);
    EXPECT_EQ(failure.stage, LoginStage::Idle);
    EXPECT_EQ(failure.reason, ChainFailure::TicketRejected);
    EXPECT_EQ(failure.detail, "取号被拒");
    EXPECT_EQ(transport.verify_calls, 1);
    EXPECT_EQ(transport.ticket_calls, 1);
    EXPECT_EQ(transport.progress_calls, 0);
    EXPECT_EQ(transport.me_calls, 0);
    EXPECT_EQ(transport.gateway_calls, 0);
}

TEST(LoginChainTest, ExpiredNumberTokenRestartsLoginAutomatically) {
    ScriptedTransport transport;
    transport.ticket_results = {ticketed("number-token-1", 100),
                               ticketed("number-token-2", 200)};
    transport.progress_results = {progress(100, 10.0), progress(200, 10.0)};
    transport.me_results = {
        failed_value<TicketMeResult>(ChainFailure::TicketRejected,
                                     "号牌已过期",
                                     /*credential_expired=*/true),
        admitted_with("grant-2"),
    };

    LoginChain chain(transport, fast_config());
    const auto result =
        run_full(chain, "alice", "secret", few_seconds_from_now());

    EXPECT_TRUE(result.succeeded());
    EXPECT_EQ(transport.verify_calls, 2);
    EXPECT_EQ(transport.ticket_calls, 2);
    EXPECT_EQ(full_success_of(result).number, 200U);
}

TEST(LoginChainTest, ExpiredAdmissionGrantRestartsLogin) {
    ScriptedTransport transport;
    transport.ticket_results = {ticketed("number-token-1", 100),
                               ticketed("number-token-2", 200)};
    transport.progress_results = {progress(100, 10.0), progress(200, 10.0)};
    transport.me_results = {admitted_with("grant-1"),
                            admitted_with("grant-2")};
    transport.attach_results = {
        failure_of(ChainFailure::AttachRejected, "号牌过期",
                   /*credential_expired=*/true),
        PortStatus::success(),
    };

    LoginChain chain(transport, fast_config());
    const auto result =
        run_full(chain, "alice", "secret", few_seconds_from_now());

    EXPECT_TRUE(result.succeeded());
    EXPECT_EQ(transport.verify_calls, 2);
    EXPECT_EQ(transport.ticket_calls, 2);
    EXPECT_EQ(transport.attach_calls, 2);
}

TEST(LoginChainTest, HandoffRejectionRetriesGatewayWithinGrace) {
    ScriptedTransport transport;
    transport.progress_results = {progress(100, 10.0)};
    transport.me_results = {admitted_with("grant-1")};
    transport.handoff_results = {
        failed_value<HandoffResult>(ChainFailure::HandoffRejected, "坏帧"),
        handed_off("enter-realm-ticket-2", 9000),
    };

    LoginChain chain(transport, fast_config());
    const auto result =
        run_full(chain, "alice", "secret", few_seconds_from_now());

    EXPECT_TRUE(result.succeeded());
    EXPECT_EQ(transport.gateway_calls, 2);
    EXPECT_EQ(transport.handoff_calls, 2);
    EXPECT_EQ(transport.ticket_calls, 1);
}

TEST(LoginChainTest, TerminalHandoffRejectionFailsChainWithoutRetry) {
    ScriptedTransport transport;
    transport.progress_results = {progress(100, 10.0)};
    transport.me_results = {admitted_with("grant-1")};
    PortValue<HandoffResult> declined;
    declined.status = failure_of(ChainFailure::HandoffRejected, "无准入资格",
                                 false, PortRecovery::Fail);
    transport.handoff_results = {
        declined,
        handed_off("enter-realm-ticket-2", 9000),
    };

    LoginChain chain(transport, fast_config());
    const auto result =
        run_full(chain, "alice", "secret", few_seconds_from_now());

    EXPECT_FALSE(result.succeeded());
    const auto& failure = failure_of(result);
    EXPECT_EQ(failure.stage, LoginStage::Idle);
    EXPECT_EQ(failure.reason, ChainFailure::HandoffRejected);
    EXPECT_EQ(transport.gateway_calls, 1);
    EXPECT_EQ(transport.verify_calls, 1);
}

TEST(LoginChainTest, TerminalAttachRejectionFailsChainWithoutRetry) {
    ScriptedTransport transport;
    transport.progress_results = {progress(100, 10.0)};
    transport.me_results = {admitted_with("grant-1")};
    transport.attach_results = {
        failure_of(ChainFailure::AttachRejected, "无准入资格", false,
                   PortRecovery::Fail),
        PortStatus::success(),
    };

    LoginChain chain(transport, fast_config());
    const auto result =
        run_full(chain, "alice", "secret", few_seconds_from_now());

    EXPECT_FALSE(result.succeeded());
    EXPECT_EQ(failure_of(result).reason, ChainFailure::AttachRejected);
    EXPECT_EQ(transport.attach_calls, 1);
    EXPECT_EQ(transport.verify_calls, 1);
}

TEST(LoginChainTest, GatewayFailureRetriesWithinGraceThenSucceeds) {
    ScriptedTransport transport;
    transport.progress_results = {progress(100, 10.0)};
    transport.me_results = {admitted_with("grant-1")};
    transport.gateway_results = {
        failure_of(ChainFailure::GatewayConnectFailed, "网络不可达"),
        failure_of(ChainFailure::GatewayConnectFailed, "网络不可达"),
        PortStatus::success(),
    };

    LoginChain chain(transport, fast_config());
    const auto result =
        run_full(chain, "alice", "secret", few_seconds_from_now());

    EXPECT_TRUE(result.succeeded());
    EXPECT_EQ(transport.gateway_calls, 3);
    EXPECT_EQ(transport.handoff_calls, 1);
    EXPECT_EQ(transport.ticket_calls, 1);
}

TEST(LoginChainTest, AttachRejectionRetriesGatewayWithinGrace) {
    ScriptedTransport transport;
    transport.progress_results = {progress(100, 10.0)};
    transport.me_results = {admitted_with("grant-1")};
    transport.attach_results = {
        failure_of(ChainFailure::AttachRejected, "临时拒绝"),
        PortStatus::success(),
    };

    LoginChain chain(transport, fast_config());
    const auto result =
        run_full(chain, "alice", "secret", few_seconds_from_now());

    EXPECT_TRUE(result.succeeded());
    EXPECT_EQ(transport.ticket_calls, 1);
    EXPECT_EQ(transport.gateway_calls, 2);
    EXPECT_EQ(transport.attach_calls, 2);
    EXPECT_EQ(transport.handoff_calls, 1);
    EXPECT_EQ(transport.gateway_closes, 2);
}

TEST(LoginChainTest, GrantExpiryDuringBackoffRestartsAfterTheSuggestedDelay) {
    using namespace std::chrono_literals;
    ScriptedTransport transport;
    transport.verify_results = {verified("identity-1"), verified("identity-2")};
    transport.me_results = {admitted_with("grant-1", 1s), admitted_with("grant-2")};
    transport.attach_results = {
        PortStatus::error(ChainFailure::AttachRejected, "网关限流", false,
                          PortFailureCategory::Protocol, PortRecovery::Retry, 2s),
        PortStatus::success()};

    LoginChain chain(transport, fast_config());
    const auto started = Clock::now();
    const auto result = run_full(chain, "alice", "secret", few_seconds_from_now());

    ASSERT_TRUE(result.succeeded());
    EXPECT_GE(Clock::now() - started, 2s);
    EXPECT_EQ(transport.verify_calls, 2);
    EXPECT_EQ(transport.ticket_calls, 2);
    EXPECT_EQ(transport.gateway_calls, 2);
    EXPECT_EQ(transport.attach_calls, 2);
    EXPECT_EQ(transport.last_identity_token, "identity-2");
    EXPECT_EQ(transport.last_admission_grant, "grant-2");
}

TEST(LoginChainTest, GrantExpiryCutsShortLocalAttachBackoff) {
    using namespace std::chrono_literals;
    ScriptedTransport transport;
    transport.verify_results = {verified("identity-1"), verified("identity-2")};
    transport.me_results = {admitted_with("grant-1", 1s), admitted_with("grant-2")};
    transport.attach_results = {
        failure_of(ChainFailure::AttachRejected, "临时拒绝"),
        PortStatus::success()};
    auto config = fast_config();
    config.gateway_retry_delay = 10s;

    LoginChain chain(transport, config);
    const auto started = Clock::now();
    const auto result = run_full(chain, "alice", "secret", few_seconds_from_now());

    ASSERT_TRUE(result.succeeded());
    EXPECT_GE(Clock::now() - started, 1s);
    EXPECT_EQ(transport.verify_calls, 2);
    EXPECT_EQ(transport.ticket_calls, 2);
    EXPECT_EQ(transport.gateway_calls, 2);
    EXPECT_EQ(transport.attach_calls, 2);
    EXPECT_EQ(transport.last_identity_token, "identity-2");
    EXPECT_EQ(transport.last_admission_grant, "grant-2");
}

TEST(LoginChainTest, GrantExpiryDuringDialClosesTheSessionWithoutAttaching) {
    using namespace std::chrono_literals;
    ScriptedTransport transport;
    transport.me_results = {admitted_with("grant-1", 1s), admitted_with("grant-2")};
    transport.first_gateway_delay = 1s;

    LoginChain chain(transport, fast_config());
    const auto result = run_full(chain, "alice", "secret", few_seconds_from_now());

    ASSERT_TRUE(result.succeeded());
    EXPECT_EQ(transport.verify_calls, 2);
    EXPECT_EQ(transport.gateway_calls, 2);
    EXPECT_EQ(transport.gateway_closes, 2);
    EXPECT_EQ(transport.attach_calls, 1);
    EXPECT_EQ(transport.last_admission_grant, "grant-2");
}

TEST(LoginChainTest, ExpiredGrantDoesNotWaitForAnUnnecessaryDialRetry) {
    using namespace std::chrono_literals;
    ScriptedTransport transport;
    transport.me_results = {admitted_with("grant-1", 1s), admitted_with("grant-2")};
    transport.first_gateway_delay = 1s;
    transport.gateway_results = {
        failure_of(ChainFailure::GatewayConnectFailed), PortStatus::success()};
    auto config = fast_config();
    config.gateway_retry_delay = 10s;

    LoginChain chain(transport, config);
    const auto result = run_full(chain, "alice", "secret", few_seconds_from_now());

    ASSERT_TRUE(result.succeeded());
    EXPECT_EQ(transport.verify_calls, 2);
    EXPECT_EQ(transport.gateway_calls, 2);
    EXPECT_EQ(transport.attach_calls, 1);
    EXPECT_EQ(transport.last_admission_grant, "grant-2");
}

TEST(LoginChainTest, LoginDeadlineDuringDialPreventsAttachAndRestart) {
    using namespace std::chrono_literals;
    ScriptedTransport transport;
    transport.me_results = {admitted_with("grant")};
    transport.first_gateway_delay = 1s;

    LoginChain chain(transport, fast_config());
    const auto result = run_full(chain, "alice", "secret", Clock::now() + 50ms);

    ASSERT_FALSE(result.succeeded());
    EXPECT_EQ(failure_of(result).stage, LoginStage::Idle);
    EXPECT_EQ(transport.verify_calls, 1);
    EXPECT_EQ(transport.gateway_calls, 1);
    EXPECT_EQ(transport.gateway_closes, 1);
    EXPECT_EQ(transport.attach_calls, 0);
    EXPECT_EQ(transport.handoff_calls, 0);
}

TEST(LoginChainTest, LoginDeadlineDuringGatewayBackoffPreventsRetryAndRestart) {
    using namespace std::chrono_literals;
    for (const auto recovery : {PortRecovery::Retry, PortRecovery::Restart}) {
        SCOPED_TRACE(static_cast<int>(recovery));
        ScriptedTransport transport;
        transport.me_results = {admitted_with("grant")};
        transport.attach_results = {
            PortStatus::error(ChainFailure::AttachRejected, "稍后重试", false,
                              PortFailureCategory::Protocol, recovery, 1s),
            PortStatus::success()};

        LoginChain chain(transport, fast_config());
        const auto deadline = Clock::now() + 50ms;
        const auto result = run_full(chain, "alice", "secret", deadline);

        ASSERT_FALSE(result.succeeded());
        EXPECT_EQ(failure_of(result).stage, LoginStage::Idle);
        EXPECT_GE(Clock::now(), deadline);
        EXPECT_EQ(transport.verify_calls, 1);
        EXPECT_EQ(transport.gateway_calls, 1);
        EXPECT_EQ(transport.attach_calls, 1);
        EXPECT_EQ(transport.handoff_calls, 0);
    }
}

TEST(LoginChainTest, ConsecutiveAttachFailuresBackOffAndRespectServerDelay) {
    ScriptedTransport transport;
    transport.progress_results = {progress(100, 10.0)};
    transport.me_results = {admitted_with("grant-1")};
    const auto closed = PortStatus::error(
        ChainFailure::AttachRejected, "未收到受理", false, PortFailureCategory::Timeout);
    auto throttled = failure_of(ChainFailure::AttachRejected, "限流");
    throttled.retry_after = std::chrono::seconds{1};
    transport.attach_results = {closed, closed, throttled, closed, PortStatus::success()};

    auto config = fast_config();
    config.gateway_retry_delay = milliseconds{5};
    LoginChain chain(transport, config);
    const auto result =
        run_full(chain, "alice", "secret", few_seconds_from_now());

    ASSERT_TRUE(result.succeeded());
    EXPECT_EQ(transport.verify_calls, 1);
    EXPECT_EQ(transport.ticket_calls, 1);
    EXPECT_EQ(transport.handoff_calls, 1);
    EXPECT_EQ(transport.gateway_closes, 5);
    const auto& starts = transport.attach_times;
    ASSERT_EQ(starts.size(), 5U);
    EXPECT_GE(starts[1] - starts[0], milliseconds{5});
    EXPECT_GE(starts[2] - starts[1], milliseconds{10});
    EXPECT_GE(starts[3] - starts[2], std::chrono::seconds{1});
    EXPECT_GE(starts[4] - starts[3], milliseconds{40});
}

TEST(LoginChainTest, ExhaustedAdmitGraceRetakesTicket) {
    ScriptedTransport transport;
    auto config = fast_config();
    transport.ticket_results = {ticketed("number-token-1", 100),
                               ticketed("number-token-2", 200)};
    transport.progress_results = {progress(100, 10.0), progress(200, 10.0)};
    transport.me_results = {admitted_with("grant-1", std::chrono::seconds{0}),
                            admitted_with("grant-2")};
    transport.gateway_results = {
        failure_of(ChainFailure::GatewayConnectFailed, "网络不可达"),
        PortStatus::success(),
    };

    LoginChain chain(transport, config);
    const auto result =
        run_full(chain, "alice", "secret", few_seconds_from_now());

    EXPECT_TRUE(result.succeeded());
    EXPECT_EQ(transport.ticket_calls, 2);
    EXPECT_EQ(full_success_of(result).number, 200U);
}

TEST(LoginChainTest, RealmTicketWindowExhaustionReturnsToGateway) {
    ScriptedTransport transport;
    auto config = fast_config();
    config.enter_realm_ttl = std::chrono::seconds{0};
    transport.progress_results = {progress(100, 10.0)};
    transport.me_results = {admitted_with("grant-1")};
    transport.realm_redeem_results = {
        failure_of(ChainFailure::EnterRealmRejected, "兑换被拒"),
        PortStatus::success(),
    };

    LoginChain chain(transport, config);
    const auto result =
        run_full(chain, "alice", "secret", few_seconds_from_now());

    EXPECT_TRUE(result.succeeded());
    EXPECT_EQ(transport.ticket_calls, 1);
    EXPECT_EQ(transport.gateway_calls, 2);
    EXPECT_EQ(transport.handoff_calls, 2);
    EXPECT_EQ(transport.realm_redeem_calls, 2);
    EXPECT_EQ(transport.realm_closes, 1);
}

TEST(LoginChainTest, ChainUsesPollerIntervalForWaiting) {
    ScriptedTransport transport;
    auto config = fast_config();
    config.poll.near_interval = milliseconds{3};
    config.poll.initial_interval = milliseconds{50};
    transport.progress_results = {progress(100, 10.0), progress(100, 10.0)};
    transport.me_results = {queued_at(0), admitted_with("grant-1")};

    LoginChain chain(transport, config);
    const auto result =
        run_full(chain, "alice", "secret", few_seconds_from_now());

    EXPECT_TRUE(result.succeeded());
    EXPECT_EQ(chain.last_poll_interval(), milliseconds{3});
}

TEST(LoginChainTest, EtaComesFromLatestProgress) {
    ScriptedTransport transport;
    transport.ticket_results = {ticketed("number-token-1", 500)};
    transport.progress_results = {
        progress(0, 25.0),
        failed_value<ProgressResult>(ChainFailure::ProgressFailed, "瞬时失败"),
    };
    transport.me_results = {queued_at(500), admitted_with("grant-1")};

    LoginChain chain(transport, fast_config());
    const auto result =
        run_full(chain, "alice", "secret", few_seconds_from_now());

    EXPECT_TRUE(result.succeeded());
    ASSERT_TRUE(full_success_of(result).eta.has_value());
    EXPECT_EQ(*full_success_of(result).eta, std::chrono::seconds{20});
}

TEST(LoginChainTest, FirstQueryAdmitsWithoutWaitingForProgress) {
    ScriptedTransport transport;
    transport.progress_results = {};
    transport.me_results = {admitted_with("grant-1")};

    LoginChain chain(transport, fast_config());
    const auto result =
        run_full(chain, "alice", "secret", few_seconds_from_now());

    EXPECT_TRUE(result.succeeded());
    EXPECT_EQ(transport.progress_calls, 0);
    EXPECT_EQ(transport.me_calls, 1);
    EXPECT_EQ(transport.last_admission_grant, "grant-1");
}

TEST(LoginChainTest, EveryTransportOperationReceivesOneAbsoluteDeadline) {
    ScriptedTransport transport;
    transport.progress_results = {progress(100, 10.0)};
    transport.me_results = {queued_at(100), admitted_with("grant-1")};
    const auto deadline = few_seconds_from_now();

    LoginChain chain(transport, fast_config());
    const auto result = run_full(chain, "alice", "secret", deadline);

    ASSERT_TRUE(result.succeeded());
    ASSERT_EQ(transport.deadlines.size(), 10U);
    EXPECT_TRUE(std::all_of(
        transport.deadlines.begin(), transport.deadlines.end(),
        [deadline](TimePoint observed) { return observed == deadline; }));
}

TEST(LoginChainTest, CredentialExpiryOnAttachReleasesGatewaySession) {
    ScriptedTransport transport;
    transport.ticket_results = {ticketed("number-token-1", 100),
                               ticketed("number-token-2", 200)};
    transport.progress_results = {progress(100, 10.0), progress(200, 10.0)};
    transport.me_results = {admitted_with("grant-1"),
                            admitted_with("grant-2")};
    transport.attach_results = {
        failure_of(ChainFailure::AttachRejected, "号牌过期",
                   /*credential_expired=*/true),
        PortStatus::success(),
    };

    LoginChain chain(transport, fast_config());
    const auto result =
        run_full(chain, "alice", "secret", few_seconds_from_now());

    EXPECT_TRUE(result.succeeded());
    EXPECT_EQ(transport.ticket_calls, 2);
    EXPECT_EQ(transport.gateway_closes, 2);
}

TEST(LoginChainTest, AdmitTimeoutReturnsToIdle) {
    ScriptedTransport transport;
    transport.ticket_results = {ticketed("number-token-1", 1000)};
    transport.progress_results = {progress(0, 1.0)};
    transport.me_results = {queued_at(1000)};

    auto config = fast_config();
    config.poll.initial_interval = milliseconds{1};
    config.poll.far_interval = milliseconds{1};

    LoginChain chain(transport, config);
    const auto result = run_full(chain, "alice", "secret",
                                 Clock::now() + milliseconds{250});

    EXPECT_FALSE(result.succeeded());
    const auto& failure = failure_of(result);
    EXPECT_EQ(failure.stage, LoginStage::Idle);
    EXPECT_EQ(failure.reason, ChainFailure::AdmitTimeout);
    EXPECT_GT(transport.progress_calls, 1);
    EXPECT_EQ(transport.me_calls, 1);
    EXPECT_EQ(transport.gateway_calls, 0);
}

static_assert(!std::is_copy_constructible_v<LoginRun>);
static_assert(!std::is_copy_constructible_v<LoginResult>);
static_assert(!std::is_copy_constructible_v<GatewaySession>);
static_assert(!std::is_copy_constructible_v<RealmSession>);

TEST(LoginChainTest, EveryTargetStopsAtItsExactCheckpoint) {
    {
        ScriptedTransport transport;
        LoginChain chain(transport, fast_config());
        const auto result = chain.run(LoginRun::verify(
            "alice", "secret", few_seconds_from_now()));
        ASSERT_TRUE(result.succeeded());
        ASSERT_NE(std::get_if<VerifySuccess>(result.success()), nullptr);
        EXPECT_EQ(transport.verify_calls, 1);
        EXPECT_EQ(transport.ticket_calls, 0);
    }
    {
        ScriptedTransport transport;
        LoginChain chain(transport, fast_config());
        const auto result = chain.run(LoginRun::tickets(
            "alice", "secret", few_seconds_from_now()));
        ASSERT_TRUE(result.succeeded());
        const auto* success = std::get_if<TicketsSuccess>(result.success());
        ASSERT_NE(success, nullptr);
        EXPECT_EQ(success->number, 100U);
        EXPECT_EQ(transport.me_calls, 0);
    }
    {
        ScriptedTransport transport;
        transport.me_results = {admitted_with("grant-1")};
        LoginChain chain(transport, fast_config());
        const auto result = chain.run(LoginRun::poll(
            "alice", "secret", few_seconds_from_now(),
            PollingProfile::ClientRealistic));
        ASSERT_TRUE(result.succeeded());
        ASSERT_NE(std::get_if<PollSuccess>(result.success()), nullptr);
        EXPECT_EQ(transport.gateway_calls, 0);
    }
    {
        ScriptedTransport transport;
        transport.me_results = {admitted_with("grant-1")};
        LoginChain chain(transport, fast_config());
        const auto result = chain.run(LoginRun::gateway(
            "alice", "secret", few_seconds_from_now(),
            PollingProfile::Pressure));
        ASSERT_TRUE(result.succeeded());
        ASSERT_NE(std::get_if<GatewaySuccess>(result.success()), nullptr);
        EXPECT_EQ(transport.gateway_closes, 1);
        EXPECT_EQ(transport.realm_connect_calls, 0);
    }
}

TEST(LoginChainTest, GatewaySoakRejectsPastHorizonAndClosesBeforeSuccess) {
    EXPECT_FALSE(LoginRun::gateway_soak(
                     "alice", "secret", few_seconds_from_now(),
                     PollingProfile::Pressure,
                     Clock::now() - milliseconds{1})
                     .has_value());

    ScriptedTransport transport;
    transport.me_results = {admitted_with("grant-1")};
    LoginChain chain(transport, fast_config());
    auto request = LoginRun::gateway_soak(
        "alice", "secret", few_seconds_from_now(), PollingProfile::Pressure,
        Clock::now() + milliseconds{5});
    ASSERT_TRUE(request.has_value());
    const auto result = chain.run(std::move(*request));

    ASSERT_TRUE(result.succeeded());
    ASSERT_NE(std::get_if<GatewaySoakSuccess>(result.success()), nullptr);
    EXPECT_EQ(transport.gateway_closes, 1);
    EXPECT_EQ(transport.realm_connect_calls, 0);
}

TEST(LoginChainTest, GatewaySoakTreatsAbsoluteDeadlineAsSuccessfulHorizon) {
    ScriptedTransport transport;
    transport.me_results = {admitted_with("grant-1")};
    auto config = fast_config();
    config.pressure_poll_interval = milliseconds{1};
    LoginChain chain(transport, config);
    const auto deadline = Clock::now() + milliseconds{30};
    auto request = LoginRun::gateway_soak(
        "alice", "secret", deadline, PollingProfile::Pressure,
        Clock::now() + std::chrono::seconds{1});
    ASSERT_TRUE(request.has_value());
    const auto result = chain.run(std::move(*request));

    ASSERT_TRUE(result.succeeded());
    const auto* success =
        std::get_if<GatewaySoakSuccess>(result.success());
    ASSERT_NE(success, nullptr);
    EXPECT_EQ(success->held_until, deadline);
    EXPECT_EQ(transport.gateway_closes, 1);
}

TEST(LoginChainTest, ExpiredAbsoluteDeadlineFailsBeforeAnyIo) {
    ScriptedTransport transport;
    LoginChain chain(transport, fast_config());
    const auto result = chain.run(LoginRun::full(
        "alice", "secret", Clock::now() - milliseconds{1}));

    const auto& failure = failure_of(result);
    EXPECT_EQ(failure.reason, ChainFailure::DeadlineExceeded);
    EXPECT_EQ(failure.stage, LoginStage::Idle);
    EXPECT_EQ(transport.verify_calls, 0);
}

TEST(LoginChainTest, PollingProfilesShareStateAndFallbackSemantics) {
    struct Counts final {
        int tickets;
        int progress;
        int me;
        int gateway;
        int realm;
    };
    const auto run = [](PollingProfile profile) {
        ScriptedTransport transport;
        transport.progress_results = {
            failed_value<ProgressResult>(ChainFailure::ProgressFailed,
                                         "瞬时失败")};
        transport.me_results = {queued_at(100), admitted_with("grant-1")};
        auto config = fast_config();
        config.pressure_poll_interval = milliseconds{1};
        LoginChain chain(transport, config);
        const auto result = chain.run(LoginRun::full_for_loadgen(
            "alice", "secret", few_seconds_from_now(), profile));
        EXPECT_TRUE(result.succeeded());
        return Counts{transport.ticket_calls, transport.progress_calls,
                      transport.me_calls, transport.gateway_calls,
                      transport.realm_connect_calls};
    };

    const auto realistic = run(PollingProfile::ClientRealistic);
    const auto pressure = run(PollingProfile::Pressure);
    EXPECT_EQ(realistic.tickets, pressure.tickets);
    EXPECT_EQ(realistic.progress, pressure.progress);
    EXPECT_EQ(realistic.me, pressure.me);
    EXPECT_EQ(realistic.gateway, pressure.gateway);
    EXPECT_EQ(realistic.realm, pressure.realm);
}

TEST(LoginChainTest, FullTransfersRealmSessionUntilResultDestruction) {
    ScriptedTransport transport;
    transport.me_results = {admitted_with("grant-1")};
    LoginChain chain(transport, fast_config());
    {
        const auto result =
            run_full(chain, "alice", "secret", few_seconds_from_now());
        ASSERT_TRUE(result.succeeded());
        ASSERT_NE(full_success_of(result).session, nullptr);
        EXPECT_EQ(transport.realm_closes, 0);
    }
    EXPECT_EQ(transport.realm_closes, 1);
}

TEST(LoginChainTest, StageNamesMatchSpecVocabulary) {
    EXPECT_EQ(login_stage_name(LoginStage::Idle), "idle");
    EXPECT_EQ(login_stage_name(LoginStage::Verifying), "verifying");
    EXPECT_EQ(login_stage_name(LoginStage::Queued), "queued");
    EXPECT_EQ(login_stage_name(LoginStage::Admitted), "admitted");
    EXPECT_EQ(login_stage_name(LoginStage::GatewayConnecting),
              "gateway_connecting");
    EXPECT_EQ(login_stage_name(LoginStage::HandoffReceived),
              "handoff_received");
    EXPECT_EQ(login_stage_name(LoginStage::RealmConnecting),
              "realm_connecting");
    EXPECT_EQ(login_stage_name(LoginStage::InGame), "in_game");
    EXPECT_EQ(chain_failure_name(ChainFailure::HandoffRejected),
              "handoff_rejected");
    EXPECT_EQ(chain_failure_name(ChainFailure::EnterRealmRejected),
              "enter_realm_rejected");
}

}
}
