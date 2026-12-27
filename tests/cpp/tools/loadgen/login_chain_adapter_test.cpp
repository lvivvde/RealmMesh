#include "realmmesh/loadgen/detail/realm_session_hold.hpp"
#include "realmmesh/loadgen/login_chain_adapter.hpp"
#include "realmmesh/loadgen/login_chain_metrics.hpp"
#include "realmmesh/loadgen/loadgen.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace realm::loadgen {
namespace {

using std::chrono::milliseconds;
using namespace std::chrono_literals;

class TestGatewaySession final : public client::GatewaySession {};
class TestRealmSession final : public client::RealmSession {
public:
    std::function<bool(client::TimePoint)> on_heartbeat;
    unsigned* closes{};
    [[nodiscard]] bool heartbeat(client::TimePoint deadline) override {
        return !closed_ && (!on_heartbeat || on_heartbeat(deadline));
    }
    void close() noexcept override {
        closed_ = true;
        if (closes) ++*closes;
    }
    [[nodiscard]] client::RealmReply<client::RealmRoster> list_characters(
        client::TimePoint) override {
        return {};
    }
    [[nodiscard]] client::RealmReply<client::RealmCharacterView>
    create_character(std::string_view, client::TimePoint) override {
        return {};
    }
    [[nodiscard]] client::RealmReply<client::RealmSelection> select_character(
        std::uint64_t, client::TimePoint) override {
        return {};
    }
    [[nodiscard]] client::RealmReply<client::RealmTraining> train(
        std::uint64_t, client::TimePoint) override {
        return {};
    }
    [[nodiscard]] client::RealmReply<client::RealmCharacterView> expedition_letter(
        bool, client::TimePoint) override {
        return {};
    }
    [[nodiscard]] client::RealmReply<client::RealmCharacterView> redeem_camp_supply(
        std::uint64_t, client::TimePoint) override {
        return {};
    }
    [[nodiscard]] client::RealmReply<client::RealmCharacterView> set_training_token_equipped(
        bool, client::TimePoint) override {
        return {};
    }
    [[nodiscard]] client::RealmReply<client::RealmCharacterView> set_star_chart_rubbing_equipped(
        bool, client::TimePoint) override {
        return {};
    }

private:
    bool closed_{false};
};

void check_blocked_heartbeat(bool regular_in_flight) {
    LoadgenConfig config;
    config.target = LoadgenLoginTarget::Full;
    config.realm_hold = 10ms;
    config.heartbeat_interval = regular_in_flight ? 1ms : 10s;
    LoadgenReport report;
    const auto started = client::Clock::now();
    const auto login_deadline = started + 10s;
    detail::RealmSessionHold hold(config, report, started, 2);
    std::promise<void> finish_logins;
    const auto may_finish = finish_logins.get_future().share();
    if (!regular_in_flight) finish_logins.set_value();
    std::promise<void> peer_probed;
    auto peer_result = peer_probed.get_future();
    bool peer_reached_before_deadline = false;
    std::vector<client::TimePoint> slow_checks, peer_checks;
    unsigned slow_closes{}, peer_closes{};

    auto slow = std::make_unique<TestRealmSession>();
    slow->closes = &slow_closes;
    slow->on_heartbeat = [&](client::TimePoint deadline) {
        slow_checks.push_back(deadline);
        if (slow_checks.size() != 2) return true;
        if (regular_in_flight) finish_logins.set_value();
        peer_reached_before_deadline = peer_result.wait_until(deadline) == std::future_status::ready;
        return regular_in_flight && peer_reached_before_deadline;
    };
    hold.enter(std::move(slow), login_deadline);
    auto peer = std::make_unique<TestRealmSession>();
    peer->closes = &peer_closes;
    peer->on_heartbeat = [&](client::TimePoint deadline) {
        peer_checks.push_back(deadline);
        if (peer_checks.size() == 2) peer_probed.set_value();
        return true;
    };
    hold.enter(std::move(peer), login_deadline);

    const auto finish = [&, may_finish] {
        const auto state = may_finish.wait_until(login_deadline);
        hold.worker_finished();
        return state;
    };
    auto first = std::async(std::launch::async, finish);
    auto second = std::async(std::launch::async, finish);
    hold.maintain();
    EXPECT_EQ(first.get(), std::future_status::ready);
    EXPECT_EQ(second.get(), std::future_status::ready);

    EXPECT_TRUE(peer_reached_before_deadline);
    EXPECT_EQ(slow_closes, 1U);
    EXPECT_EQ(peer_closes, 1U);
    EXPECT_EQ(report.realm_entered, 2U);
    EXPECT_EQ(report.peak_realm_sessions, 2U);
    EXPECT_EQ(report.heartbeat.attempts, regular_in_flight ? 5U : 4U);
    EXPECT_EQ(report.heartbeat.failures, regular_in_flight ? 0U : 1U);
    EXPECT_EQ(report.unexpected_disconnects, report.heartbeat.failures);
    ASSERT_EQ(peer_checks.size(), 2U);
    ASSERT_EQ(slow_checks.size(), regular_in_flight ? 3U : 2U);
    EXPECT_EQ(slow_checks.back(), peer_checks.back());
    EXPECT_GE(peer_checks.back(), started + config.realm_hold + 3s);
    EXPECT_LE(peer_checks.back(), client::Clock::now() + 3s);
    if (regular_in_flight) {
        EXPECT_LT(slow_checks[1], slow_checks[2]);
    } else {
        EXPECT_EQ(report.heartbeat.by_kind.at(FailureKind::ConnectionError), 1U);
    }
}

TEST(RealmSessionHoldTest, SlowFinalProbeCannotConsumeTheHealthyPeersDeadline) {
    check_blocked_heartbeat(false);
}

TEST(RealmSessionHoldTest, RegularProbeCrossingTheWindowStillGetsOneFinalProbe) {
    check_blocked_heartbeat(true);
}

TEST(RealmSessionHoldTest, ZeroHoldUsesOnlyTheLoginDeadline) {
    LoadgenConfig config;
    config.target = LoadgenLoginTarget::Full;
    LoadgenReport report;
    const auto started = client::Clock::now();
    const auto deadline = started + 10s;
    detail::RealmSessionHold hold(config, report, started, 1);
    auto session = std::make_unique<TestRealmSession>();
    unsigned closes{};
    session->closes = &closes;
    session->on_heartbeat = [&](client::TimePoint received) { return received == deadline; };
    hold.enter(std::move(session), deadline);
    hold.worker_finished();
    hold.maintain();
    EXPECT_EQ(report.heartbeat.attempts, 1U);
    EXPECT_EQ(report.heartbeat.failures, 0U);
    EXPECT_EQ(closes, 1U);
}

TEST(RealmSessionHoldTest, LateSuccessCountsAsTimeoutAndClosesWithoutAnotherProbe) {
    LoadgenConfig config;
    config.target = LoadgenLoginTarget::Full;
    config.realm_hold = 1ms;
    LoadgenReport report;
    detail::RealmSessionHold hold(config, report, client::Clock::now(), 1);
    auto session = std::make_unique<TestRealmSession>();
    unsigned calls{}, closes{};
    session->closes = &closes;
    session->on_heartbeat = [&](client::TimePoint deadline) {
        if (++calls == 1) std::this_thread::sleep_until(deadline + 1ms);
        return true;
    };
    hold.enter(std::move(session), client::Clock::now() + 50ms);
    hold.worker_finished();
    hold.maintain();
    EXPECT_EQ(calls, 1U);
    EXPECT_EQ(closes, 1U);
    EXPECT_EQ(report.realm_entered, 1U);
    EXPECT_EQ(report.unexpected_disconnects, 1U);
    EXPECT_EQ(report.heartbeat.attempts, 1U);
    ASSERT_EQ(report.heartbeat.failures, 1U);
    EXPECT_EQ(report.heartbeat.by_kind.at(FailureKind::RealmTimeout), 1U);
}

TEST(RealmSessionHoldTest, FailedInitialProbeLeavesNoSessionForFinalChecks) {
    LoadgenConfig config;
    config.target = LoadgenLoginTarget::Full;
    config.realm_hold = 1s;
    LoadgenReport report;
    const auto started = client::Clock::now();
    detail::RealmSessionHold hold(config, report, started, 2);
    auto session = std::make_unique<TestRealmSession>();
    unsigned closes{};
    session->closes = &closes;
    session->on_heartbeat = [](client::TimePoint) { return false; };
    hold.enter(std::move(session), started + 10s);
    auto first = std::async(std::launch::async, [&] { hold.worker_finished(); });
    hold.worker_finished();
    hold.maintain();
    first.get();
    EXPECT_EQ(report.heartbeat.attempts, 1U);
    EXPECT_EQ(report.unexpected_disconnects, 1U);
    EXPECT_EQ(closes, 1U);
}

TEST(RealmSessionHoldTest, FailedWorkerLaunchReleasesWaitingWorkersAndClosesSessions) {
    LoadgenConfig config;
    config.target = LoadgenLoginTarget::Full;
    config.realm_hold = 10s;
    LoadgenReport report;
    const auto started = client::Clock::now();
    detail::RealmSessionHold hold(config, report, started, 3);
    auto session = std::make_unique<TestRealmSession>();
    unsigned closes{};
    session->closes = &closes;
    hold.enter(std::move(session), started + 10s);
    auto finished = std::async(std::launch::async, [&] { hold.worker_finished(); });
    auto ramping = std::async(std::launch::async, [&] { return hold.wait_for_start(started + 10s); });
    hold.cancel(std::make_exception_ptr(std::runtime_error("worker launch failed")));
    hold.cancel(std::make_exception_ptr(std::logic_error("later error")));
    hold.maintain();
    finished.get();
    EXPECT_FALSE(ramping.get());
    EXPECT_THROW(hold.rethrow_if_failed(), std::runtime_error);
    EXPECT_EQ(closes, 1U);
    EXPECT_EQ(report.heartbeat.attempts, 1U);
}

TEST(RealmSessionHoldTest, FinalProbeExceptionClosesItsOwnSession) {
    LoadgenConfig config;
    config.target = LoadgenLoginTarget::Full;
    config.realm_hold = 1ms;
    LoadgenReport report;
    const auto started = client::Clock::now();
    detail::RealmSessionHold hold(config, report, started, 1);
    auto session = std::make_unique<TestRealmSession>();
    unsigned calls{}, closes{};
    session->closes = &closes;
    session->on_heartbeat = [&](client::TimePoint) {
        if (++calls == 2) throw std::runtime_error("probe failed");
        return true;
    };
    hold.enter(std::move(session), started + 10s);
    hold.worker_finished();
    EXPECT_THROW(hold.maintain(), std::runtime_error);
    EXPECT_EQ(calls, 2U);
    EXPECT_EQ(closes, 1U);
}

TEST(RealmSessionHoldTest, FinalWorkerFailureCancelsPendingProbesAndClosesBothSessions) {
    LoadgenConfig config;
    config.target = LoadgenLoginTarget::Full;
    config.realm_hold = 1ms;
    config.heartbeat_interval = 10s;
    LoadgenReport report;
    const auto started = client::Clock::now();
    detail::RealmSessionHold hold(config, report, started, 2);
    unsigned calls{}, closes{}, pending_calls{}, pending_closes{};
    auto failing = std::make_unique<TestRealmSession>();
    failing->closes = &closes;
    failing->on_heartbeat = [&](client::TimePoint) {
        if (++calls == 2) throw std::runtime_error("worker probe failed");
        return true;
    };
    hold.enter(std::move(failing), started + 10s);
    auto pending = std::make_unique<TestRealmSession>();
    pending->closes = &pending_closes;
    pending->on_heartbeat = [&](client::TimePoint) {
        ++pending_calls;
        return true;
    };
    hold.enter(std::move(pending), started + 10s);

    const auto finish = [&] {
        try {
            hold.worker_finished();
        } catch (...) {
            hold.cancel(std::current_exception());
        }
    };
    auto first = std::async(std::launch::async, finish);
    auto second = std::async(std::launch::async, finish);
    first.get();
    second.get();
    hold.maintain();
    hold.cancel(std::make_exception_ptr(std::logic_error("later error")));
    EXPECT_THROW(hold.rethrow_if_failed(), std::runtime_error);
    EXPECT_EQ(calls, 2U);
    EXPECT_EQ(closes, 1U);
    EXPECT_EQ(pending_calls, 1U);
    EXPECT_EQ(pending_closes, 1U);
    EXPECT_EQ(report.heartbeat.attempts, 2U);
}

template <typename T>
[[nodiscard]] client::PortValue<T> value_with(client::PortStatus status,
                                              T value = {}) {
    return {.status = std::move(status), .value = std::move(value)};
}

class ScriptedLoginTransport final : public client::LoginChainTransport {
public:
    client::PortValue<client::VerifyResult> verify(
        std::string_view,
        std::string_view,
        client::TimePoint) override {
        return value_with(verify_status, client::VerifyResult{"identity"});
    }

    client::PortValue<client::TicketResult> take_ticket(
        std::string_view,
        client::TimePoint) override {
        return value_with(ticket_status,
                          client::TicketResult{"number-token", 7});
    }

    client::PortValue<client::ProgressResult> poll_progress(
        client::TimePoint) override {
        return value_with(progress_status, client::ProgressResult{7, 1.0});
    }

    client::PortValue<client::TicketMeResult> ticket_me(
        std::string_view,
        client::TimePoint) override {
        client::TicketMeResult result;
        result.admission_grant = "grant";
        result.admission_grant_ttl = std::chrono::seconds{300};
        return value_with(ticket_me_status, std::move(result));
    }

    client::PortValue<std::unique_ptr<client::GatewaySession>>
    connect_gateway(
        std::span<const network::client::EndpointCandidate>,
        client::TimePoint) override {
        return value_with(
            gateway_status,
            gateway_status.ok
                ? std::unique_ptr<client::GatewaySession>{
                      std::make_unique<TestGatewaySession>()}
                : nullptr);
    }

    client::PortStatus attach(client::GatewaySession&,
                              std::string_view,
                              std::string_view,
                              client::TimePoint) override {
        return attach_status;
    }

    client::PortValue<client::HandoffResult> await_handoff(
        client::GatewaySession&,
        client::TimePoint) override {
        return value_with(handoff_status, client::HandoffResult{});
    }

    client::PortValue<std::unique_ptr<client::RealmSession>> connect_realm(
        std::span<const network::client::EndpointCandidate>,
        client::TimePoint) override {
        return value_with(
            realm_status,
            realm_status.ok
                ? std::unique_ptr<client::RealmSession>{
                      std::make_unique<TestRealmSession>()}
                : nullptr);
    }

    client::PortStatus enter_realm(client::RealmSession&,
                                   std::string_view,
                                   client::TimePoint) override {
        return enter_realm_status;
    }

    client::PortStatus verify_status{client::PortStatus::success()};
    client::PortStatus ticket_status{client::PortStatus::success()};
    client::PortStatus progress_status{client::PortStatus::success()};
    client::PortStatus ticket_me_status{client::PortStatus::success()};
    client::PortStatus gateway_status{client::PortStatus::success()};
    client::PortStatus attach_status{client::PortStatus::success()};
    client::PortStatus handoff_status{client::PortStatus::success()};
    client::PortStatus realm_status{client::PortStatus::success()};
    client::PortStatus enter_realm_status{client::PortStatus::success()};
};

[[nodiscard]] LoginChainCounters counters_for(LoadgenReport& report) {
    return {report.verify, report.tickets, report.poll, report.attach,
            report.handoff, report.realm};
}

[[nodiscard]] LoadgenLoginOptions valid_options(LoadgenLoginTarget target) {
    LoadgenLoginOptions options;
    options.target = target;
    options.account = "alice";
    options.credential = "secret";
    options.poll_interval = milliseconds{25};
    options.deadline = client::Clock::now() + std::chrono::seconds{5};
    options.endpoints.login_verify = {"verify.example", 7001};
    options.endpoints.queue = {"queue.example", 7002};
    options.endpoints.gateway = {"gateway.example", 7003};
    if (target == LoadgenLoginTarget::GatewaySoak) {
        options.hold_until = client::Clock::now() + std::chrono::seconds{2};
    }
    return options;
}

TEST(LoginChainAdapterTest, MapsEveryTargetToValidatedLoginRun) {
    const auto expect_target = [](LoadgenLoginTarget loadgen_target,
                                  client::LoginTarget client_target,
                                  client::PollingProfile polling) {
        auto adaptation = adapt_login_run(valid_options(loadgen_target));
        auto* adapted = std::get_if<AdaptedLoginRun>(&adaptation);
        ASSERT_NE(adapted, nullptr);
        EXPECT_EQ(adapted->run.target(), client_target);
        EXPECT_EQ(adapted->run.polling_profile(), polling);
        EXPECT_EQ(adapted->chain.pressure_poll_interval, milliseconds{25});
        EXPECT_FALSE(adapted->wire.verify_peer);
        EXPECT_TRUE(adapted->transport.reset_close_on_release);
    };

    expect_target(LoadgenLoginTarget::Verify, client::LoginTarget::Verify,
                  client::PollingProfile::ClientRealistic);
    expect_target(LoadgenLoginTarget::Tickets, client::LoginTarget::Tickets,
                  client::PollingProfile::ClientRealistic);
    expect_target(LoadgenLoginTarget::Poll, client::LoginTarget::Poll,
                  client::PollingProfile::Pressure);
    expect_target(LoadgenLoginTarget::Gateway, client::LoginTarget::Gateway,
                  client::PollingProfile::Pressure);
    expect_target(LoadgenLoginTarget::GatewaySoak,
                  client::LoginTarget::GatewaySoak,
                  client::PollingProfile::Pressure);
    expect_target(LoadgenLoginTarget::Full, client::LoginTarget::Full,
                  client::PollingProfile::Pressure);
}

TEST(LoginChainAdapterTest, RejectsInvalidTargetSpecificConfiguration) {
    auto missing_hold = valid_options(LoadgenLoginTarget::GatewaySoak);
    missing_hold.hold_until.reset();
    EXPECT_EQ(std::get<LoginRunConfigError>(adapt_login_run(missing_hold)),
              LoginRunConfigError::MissingSoakHorizon);

    auto unexpected_hold = valid_options(LoadgenLoginTarget::Poll);
    unexpected_hold.hold_until = client::Clock::now() +
        std::chrono::seconds{1};
    EXPECT_EQ(std::get<LoginRunConfigError>(adapt_login_run(unexpected_hold)),
              LoginRunConfigError::UnexpectedSoakHorizon);

    auto past_hold = valid_options(LoadgenLoginTarget::GatewaySoak);
    past_hold.hold_until = client::Clock::now() - milliseconds{1};
    EXPECT_EQ(std::get<LoginRunConfigError>(adapt_login_run(past_hold)),
              LoginRunConfigError::SoakHorizonInPast);

    auto bad_interval = valid_options(LoadgenLoginTarget::Poll);
    bad_interval.poll_interval = milliseconds{0};
    EXPECT_EQ(std::get<LoginRunConfigError>(adapt_login_run(bad_interval)),
              LoginRunConfigError::NonPositivePollInterval);

    auto missing_gateway = valid_options(LoadgenLoginTarget::Gateway);
    missing_gateway.endpoints.gateway.port = 0;
    EXPECT_EQ(std::get<LoginRunConfigError>(adapt_login_run(missing_gateway)),
              LoginRunConfigError::MissingGatewayEndpoint);
}

TEST(LoginChainAdapterTest, PollingProfileChangesPacingOnly) {
    auto realistic_options = valid_options(LoadgenLoginTarget::Gateway);
    realistic_options.polling = LoadgenPollingProfile::ClientRealistic;
    auto pressure_options = realistic_options;
    pressure_options.polling = LoadgenPollingProfile::Pressure;

    auto realistic_adaptation = adapt_login_run(realistic_options);
    auto pressure_adaptation = adapt_login_run(pressure_options);
    const auto* realistic =
        std::get_if<AdaptedLoginRun>(&realistic_adaptation);
    const auto* pressure = std::get_if<AdaptedLoginRun>(&pressure_adaptation);
    ASSERT_NE(realistic, nullptr);
    ASSERT_NE(pressure, nullptr);
    EXPECT_EQ(realistic->run.target(), pressure->run.target());
    EXPECT_EQ(realistic->run.account(), pressure->run.account());
    EXPECT_EQ(realistic->run.credential(), pressure->run.credential());
    EXPECT_EQ(realistic->run.deadline(), pressure->run.deadline());
    EXPECT_EQ(realistic->run.polling_profile(),
              client::PollingProfile::ClientRealistic);
    EXPECT_EQ(pressure->run.polling_profile(),
              client::PollingProfile::Pressure);
}

TEST(LoginChainMetricsTest, MapsOperationsToExistingPhaseCounters) {
    ScriptedLoginTransport inner;
    inner.ticket_status = client::PortStatus::error(
        client::ChainFailure::TicketRejected, "network", false,
        client::PortFailureCategory::Transport);
    inner.progress_status = client::PortStatus::error(
        client::ChainFailure::ProgressFailed, "bad progress");
    inner.ticket_me_status = client::PortStatus::error(
        client::ChainFailure::ProgressFailed, "network", false,
        client::PortFailureCategory::Transport);
    inner.attach_status = client::PortStatus::error(
        client::ChainFailure::AttachRejected, "late", false,
        client::PortFailureCategory::Timeout);
    inner.handoff_status = client::PortStatus::error(
        client::ChainFailure::HandoffRejected, "bad frame");

    LoadgenReport report;
    MetricsLoginChainTransport measured(inner, counters_for(report));
    const auto deadline = client::Clock::now() + std::chrono::seconds{1};

    EXPECT_TRUE(measured.verify("alice", "secret", deadline).status.ok);
    EXPECT_FALSE(measured.take_ticket("identity", deadline).status.ok);
    EXPECT_FALSE(measured.poll_progress(deadline).status.ok);
    EXPECT_FALSE(measured.ticket_me("number", deadline).status.ok);
    auto gateway = measured.connect_gateway({}, deadline);
    ASSERT_TRUE(gateway.status.ok);
    ASSERT_NE(gateway.value, nullptr);
    EXPECT_FALSE(
        measured.attach(*gateway.value, "identity", "grant", deadline).ok);
    EXPECT_FALSE(measured.await_handoff(*gateway.value, deadline).status.ok);
    auto realm = measured.connect_realm({}, deadline);
    ASSERT_TRUE(realm.status.ok);
    ASSERT_NE(realm.value, nullptr);
    EXPECT_TRUE(measured.enter_realm(*realm.value, "ticket", deadline).ok);

    EXPECT_EQ(report.verify.attempts, 1U);
    EXPECT_EQ(report.verify.failures, 0U);
    EXPECT_EQ(report.tickets.by_kind.at(FailureKind::ConnectionError), 1U);
    EXPECT_EQ(report.poll.by_kind.at(FailureKind::PollFailed), 1U);
    EXPECT_EQ(report.poll.by_kind.at(FailureKind::ConnectionError), 1U);
    EXPECT_EQ(report.attach.by_kind.at(FailureKind::AttachTimeout), 1U);
    EXPECT_EQ(report.handoff.by_kind.at(FailureKind::HandoffRejected), 1U);
    EXPECT_EQ(report.realm.attempts, 1U);
    EXPECT_EQ(report.realm.failures, 0U);
}

TEST(LoginChainMetricsTest, RecordsRealmEntryFailuresAndLatency) {
    const auto deadline = client::Clock::now() + std::chrono::seconds{1};
    {
        ScriptedLoginTransport inner;
        inner.realm_status = client::PortStatus::error(
            client::ChainFailure::RealmConnectFailed, "dial failed", false,
            client::PortFailureCategory::Transport);
        LoadgenReport report;
        MetricsLoginChainTransport measured(inner, counters_for(report));

        const auto realm = measured.connect_realm({}, deadline);

        EXPECT_FALSE(realm.status.ok);
        EXPECT_EQ(report.realm.attempts, 1U);
        EXPECT_EQ(report.realm.failures, 1U);
        EXPECT_EQ(report.realm.by_kind.at(FailureKind::ConnectionError), 1U);
    }
    {
        ScriptedLoginTransport inner;
        inner.enter_realm_status = client::PortStatus::error(
            client::ChainFailure::EnterRealmRejected, "expired", false,
            client::PortFailureCategory::Protocol);
        LoadgenReport report;
        MetricsLoginChainTransport measured(inner, counters_for(report));
        auto realm = measured.connect_realm({}, deadline);
        ASSERT_TRUE(realm.status.ok);
        ASSERT_NE(realm.value, nullptr);

        EXPECT_FALSE(
            measured.enter_realm(*realm.value, "ticket", deadline).ok);

        EXPECT_EQ(report.realm.attempts, 1U);
        EXPECT_EQ(report.realm.failures, 1U);
        EXPECT_EQ(report.realm.by_kind.at(FailureKind::RealmRejected), 1U);
        EXPECT_EQ(report.realm.latency.samples(), 1U);
    }
    {
        ScriptedLoginTransport inner;
        inner.realm_status = client::PortStatus::error(
            client::ChainFailure::RealmConnectFailed, "deadline", true,
            client::PortFailureCategory::Timeout);
        LoadgenReport report;
        MetricsLoginChainTransport measured(inner, counters_for(report));

        EXPECT_FALSE(measured.connect_realm({}, deadline).status.ok);
        EXPECT_EQ(report.realm.by_kind.at(FailureKind::RealmTimeout), 1U);
    }
}

TEST(LoginChainMetricsTest, PreservesGatewayDialAttachBucketing) {
    const auto deadline = client::Clock::now() + std::chrono::seconds{1};
    {
        ScriptedLoginTransport inner;
        LoadgenReport report;
        MetricsLoginChainTransport measured(inner, counters_for(report));
        auto gateway = measured.connect_gateway({}, deadline);
        ASSERT_TRUE(gateway.status.ok);
        EXPECT_EQ(report.attach.attempts, 0U);
        ASSERT_NE(gateway.value, nullptr);
        EXPECT_TRUE(
            measured.attach(*gateway.value, "identity", "grant", deadline).ok);
        EXPECT_EQ(report.attach.attempts, 1U);
        EXPECT_EQ(report.attach.failures, 0U);
    }
    {
        ScriptedLoginTransport inner;
        inner.gateway_status = client::PortStatus::error(
            client::ChainFailure::GatewayConnectFailed, "dial failed", false,
            client::PortFailureCategory::Transport);
        LoadgenReport report;
        MetricsLoginChainTransport measured(inner, counters_for(report));
        const auto gateway = measured.connect_gateway({}, deadline);
        EXPECT_FALSE(gateway.status.ok);
        EXPECT_EQ(report.attach.attempts, 1U);
        EXPECT_EQ(report.attach.failures, 1U);
        EXPECT_EQ(
            report.attach.by_kind.at(FailureKind::ConnectionError), 1U);
        EXPECT_EQ(report.attach.latency.max(), 0.0);
        EXPECT_EQ(report.handoff.attempts, 0U);
    }
}

}
}
