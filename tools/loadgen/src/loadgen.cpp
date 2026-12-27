#include "realmmesh/loadgen/loadgen.hpp"

#include "realmmesh/loadgen/detail/realm_session_hold.hpp"
#include "realmmesh/loadgen/login_chain_metrics.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace realm::loadgen {

std::string LoadgenReport::render() const {
    std::string text;
    text.reserve(512);
    text += "loadgen report\n";
    text += "robots: " + std::to_string(robots) +
            "  completed: " + std::to_string(completed) + "\n";
    if (skipped > 0) {
        text += "skipped: " + std::to_string(skipped) +
                "  (窗口关闭时未起跑)\n";
    }

    auto render_phase = [&text](std::string_view name,
                                const PhaseCounters& counters) {
        if (counters.attempts == 0) {
            return;
        }
        const auto summary = counters.latency.summary();
        text += std::string{name};
        text += ": attempts=" + std::to_string(counters.attempts) +
                " failures=" + std::to_string(counters.failures) +
                " p50_ms=" + std::to_string(summary.p50_ms) +
                " p99_ms=" + std::to_string(summary.p99_ms) +
                " max_ms=" + std::to_string(summary.max_ms) + "\n";
        for (const auto& [kind, count] : counters.by_kind) {
            text += "  " + std::string{failure_kind_name(kind)} +
                    ": " + std::to_string(count) + "\n";
        }
    };
    render_phase("verify", verify);
    render_phase("tickets", tickets);
    render_phase("poll", poll);
    render_phase("attach", attach);
    render_phase("handoff", handoff);
    render_phase("realm", realm);
    render_phase("heartbeat", heartbeat);
    if (realm_entered != 0) {
        text += "realm_sessions: entered=" + std::to_string(realm_entered) +
                " peak=" + std::to_string(peak_realm_sessions) +
                " unexpected_disconnects=" + std::to_string(unexpected_disconnects) +
                " last_entry_ms=" + std::to_string(last_realm_entry_ms) + "\n";
    }

    const auto& dial = dial_diagnostics;
    const auto dial_total = dial.resolve.load() + dial.socket.load() +
        dial.configure.load() + dial.connect.load() +
        dial.connect_timeout.load() + dial.ssl_setup.load() +
        dial.handshake.load() + dial.cancelled.load();
    if (dial_total > 0) {
        text += "dial_failures:";
        auto append = [&text](std::string_view name, std::uint64_t count) {
            if (count > 0) {
                text += "  " + std::string{name} + "=" +
                        std::to_string(count);
            }
        };
        append("getaddrinfo", dial.resolve.load());
        append("socket", dial.socket.load());
        append("fcntl", dial.configure.load());
        append("connect", dial.connect.load());
        append("connect_poll_timeout", dial.connect_timeout.load());
        append("ssl_setup", dial.ssl_setup.load());
        append("ssl_connect", dial.handshake.load());
        append("cancelled", dial.cancelled.load());
        text += "  last_errno=" + std::to_string(dial.last_errno.load()) +
                "\n";
    }

    if (service_metrics.has_value()) {
        text += "service metrics:\n";
        auto metric = [&text](const MetricsSnapshot& snapshot,
                              std::string_view name) {
            if (snapshot.has(name)) {
                text += "  " + std::string{name} + ": " +
                        std::to_string(snapshot.total(name)) + "\n";
            }
        };
        metric(*service_metrics, "verify_requests_total");
        metric(*service_metrics, "verify_reject_total");
        metric(*service_metrics, "tickets_issued_total");
        metric(*service_metrics, "progress_requests_total");
        metric(*service_metrics, "edge_sessions");
        metric(*service_metrics, "edge_fetch_retry_total");
        metric(*service_metrics, "edge_fetch_duration_seconds_count");
        metric(*service_metrics, "edge_jti_replay_rejected_total");
        const auto fetch_retry =
            service_metrics->total("edge_fetch_retry_total");
        const auto fetch_done =
            service_metrics->total("edge_fetch_duration_seconds_count");
        if (fetch_retry + fetch_done > 0) {
            text += "  fetch_failure_rate: " +
                    std::to_string(fetch_retry / (fetch_retry + fetch_done)) +
                    "\n";
        }
    }
    return text;
}

namespace detail {

RealmSessionHold::RealmSessionHold(
    const LoadgenConfig& config, LoadgenReport& report,
    client::TimePoint started, std::uint64_t workers)
    : config_(config), report_(report), started_(started), workers_(workers) {}

bool RealmSessionHold::wait_for_start(client::TimePoint scheduled) {
    std::unique_lock lock{mutex_};
    return !workers_ready_.wait_until(lock, scheduled, [&] { return failure_ != nullptr; });
}

void RealmSessionHold::enter(
    std::unique_ptr<client::RealmSession> session, client::TimePoint login_deadline) {
    const auto now = client::Clock::now();
    {
        std::scoped_lock lock{mutex_};
        ++report_.realm_entered;
        report_.peak_realm_sessions =
            std::max(report_.peak_realm_sessions, ++active_);
        report_.last_realm_entry_ms = std::max(
            report_.last_realm_entry_ms,
            std::chrono::duration<double, std::milli>(now - started_).count());
    }
    const bool once = config_.realm_hold.count() == 0;
    probe(std::move(session),
          once ? login_deadline : std::min(login_deadline, now + probe_timeout),
          once);
}

void RealmSessionHold::worker_finished() {
    if (config_.realm_hold.count() == 0) return;
    std::unique_lock lock{mutex_};
    if (--workers_ == 0) {
        until_ = client::Clock::now() + config_.realm_hold;
        ready_.notify_one();
        workers_ready_.notify_all();
        return;
    }
    workers_ready_.wait(lock, [&] { return failure_ || workers_ == 0; });
    workers_ready_.wait_until(lock, until_, [&] { return failure_ || active_ == 0; });
    while (!failure_ && !sessions_.empty()) {
        probe_front(lock, until_);
    }
}

void RealmSessionHold::maintain() {
    if (config_.realm_hold.count() == 0) return;
    std::unique_lock lock{mutex_};
    while (!failure_ && (workers_ != 0 || !sessions_.empty())) {
        if (sessions_.empty()) {
            ready_.wait(lock);
            continue;
        }
        const auto next = std::min(until_, sessions_.front().due);
        const auto now = client::Clock::now();
        if (now < next) {
            ready_.wait_until(lock, next);
            continue;
        }
        probe_front(lock, now);
    }
}

void RealmSessionHold::cancel(std::exception_ptr failure) {
    std::scoped_lock lock{mutex_};
    if (!failure_) failure_ = std::move(failure);
    ready_.notify_one();
    workers_ready_.notify_all();
}

void RealmSessionHold::rethrow_if_failed() {
    if (!failure_) return;
    for (auto& pending : sessions_) pending.session->close();
    std::rethrow_exception(failure_);
}

void RealmSessionHold::probe_front(
    std::unique_lock<std::mutex>& lock, client::TimePoint now) {
    auto session = std::move(sessions_.front().session);
    sessions_.pop_front();
    const bool final = now >= until_;
    const auto deadline = std::min(now, until_) + probe_timeout;
    lock.unlock();
    probe(std::move(session), deadline, final);
    lock.lock();
}

void RealmSessionHold::probe(
    std::unique_ptr<client::RealmSession> session, client::TimePoint deadline, bool final) {
    const auto started = client::Clock::now();
    bool ok;
    try {
        ok = started < deadline && session->heartbeat(deadline);
    } catch (...) {
        session->close();
        throw;
    }
    const auto ended = client::Clock::now();
    ok = ok && ended < deadline;
    const auto elapsed =
        std::chrono::duration<double, std::milli>(ended - started).count();
    if (final || !ok) session->close();

    std::scoped_lock lock{mutex_};
    if (ok) {
        report_.heartbeat.record_success(elapsed);
    } else {
        report_.heartbeat.record_failure(
            ended >= deadline ? FailureKind::RealmTimeout : FailureKind::ConnectionError,
            elapsed);
        ++report_.unexpected_disconnects;
    }
    if (final || !ok) {
        if (--active_ == 0 && workers_ == 0) workers_ready_.notify_all();
        return;
    }
    sessions_.push_back({client::Clock::now() + config_.heartbeat_interval,
                         std::move(session)});
    ready_.notify_one();
}

}

struct ThreadJoiner final {
    std::vector<std::thread>& threads;

    void join() {
        for (auto& worker : threads) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }

    ~ThreadJoiner() { join(); }
};

[[nodiscard]] LoadgenLoginOptions login_options_for(
    const LoadgenConfig& config,
    std::string account,
    client::TimePoint deadline) {
    LoadgenLoginOptions options;
    options.target = config.target;
    options.polling = config.polling;
    options.endpoints = config.endpoints;
    options.account = std::move(account);
    options.credential = config.credential;
    options.poll_interval = config.poll_interval;
    options.deadline = deadline;
    if (config.target == LoadgenLoginTarget::GatewaySoak) {
        options.hold_until = deadline;
    }
    return options;
}

void validate_login_config(const LoadgenConfig& config) {
    using namespace std::chrono_literals;
    if (config.realm_hold < 0ms || config.realm_hold > 24h ||
        (config.realm_hold > 0ms && config.target != LoadgenLoginTarget::Full) ||
        config.heartbeat_interval <= 0ms || config.heartbeat_interval > 10s) {
        throw std::invalid_argument("invalid loadgen Realm Session timing");
    }
    if (config.account_start || config.realm_hold > 0ms) {
        if (config.accounts != 0 || config.robots == 0 ||
            config.robots > 100000 || config.concurrency == 0 ||
            config.concurrency > 256 ||
            config.robots - 1 > std::numeric_limits<std::uint64_t>::max() -
                                    config.account_start.value_or(0)) {
            throw std::invalid_argument("invalid loadgen shard size or account range");
        }
        if (!(config.duration_seconds >= 0 && config.duration_seconds <= 86400 &&
              config.ramp_seconds >= 0 && config.ramp_seconds <= 86400)) {
            throw std::invalid_argument("invalid loadgen shard duration or ramp");
        }
    }
    const auto horizon = client::TimePoint::max();
    auto validation = adapt_login_run(
        login_options_for(config, config.account_prefix + "-0", horizon));
    if (std::holds_alternative<LoginRunConfigError>(validation)) {
        throw std::invalid_argument("invalid loadgen Login Chain configuration");
    }
}

LoadgenReport run_loadgen(const LoadgenConfig& config) {
    validate_login_config(config);
    LoadgenReport report;
    report.robots = config.robots;

    const auto started = std::chrono::steady_clock::now();
    const auto deadline = started +
        std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>(config.duration_seconds));

    std::mutex report_mutex;
    const auto slot_count = static_cast<std::uint64_t>(
        config.concurrency == 0 ? 1 : config.concurrency);
    const auto worker_count = std::min(slot_count, config.robots);
    detail::RealmSessionHold sessions(config, report, started, worker_count);
    std::atomic<std::uint64_t> next_robot{0};
    std::vector<std::thread> workers;
    workers.reserve(static_cast<std::size_t>(worker_count));
    ThreadJoiner joiner{workers};

    const auto cancel = [&] {
        next_robot.store(config.robots, std::memory_order_relaxed);
        sessions.cancel(std::current_exception());
    };
    const auto run_worker = [&] {
        try {
            for (;;) {
                const std::uint64_t index =
                    next_robot.fetch_add(1, std::memory_order_relaxed);
                if (index >= config.robots) {
                    sessions.worker_finished();
                    return;
                }
                if (config.ramp_seconds > 0 && config.robots > 1) {
                    const auto delay = std::chrono::duration_cast<
                        std::chrono::steady_clock::duration>(
                        std::chrono::duration<double>(
                            config.ramp_seconds *
                            static_cast<double>(index) /
                            static_cast<double>(config.robots - 1)));
                    if (started + delay >= deadline) {
                        std::scoped_lock lock{report_mutex};
                        ++report.skipped;
                        continue;
                    }
                    if (!sessions.wait_for_start(started + delay)) return;
                }
                if (std::chrono::steady_clock::now() >= deadline) {
                    std::scoped_lock lock{report_mutex};
                    ++report.skipped;
                    continue;
                }

                PhaseCounters verify;
                PhaseCounters tickets;
                PhaseCounters poll;
                PhaseCounters attach;
                PhaseCounters handoff;
                PhaseCounters realm;

                const auto suffix = config.accounts == 0
                    ? config.account_start.value_or(0) + index
                    : index % config.accounts;
                auto options = login_options_for(
                    config, config.account_prefix + "-" + std::to_string(suffix),
                    deadline);
                auto adaptation = adapt_login_run(options);
                auto* adapted = std::get_if<AdaptedLoginRun>(&adaptation);
                if (adapted == nullptr) {
                    std::scoped_lock lock{report_mutex};
                    ++report.skipped;
                    continue;
                }

                client::WireEnterRealmRedeemer redeemer;
                client::WireLoginTransport wire(
                    adapted->wire, redeemer, adapted->transport);
                MetricsLoginChainTransport measured(
                    wire, {verify, tickets, poll, attach, handoff, realm});
                client::LoginChain chain(measured, std::move(adapted->chain));
                auto result = chain.run(std::move(adapted->run));
                if (result.succeeded() && config.target == LoadgenLoginTarget::Full) {
                    auto* success = std::get_if<client::FullSuccess>(
                        result.success());
                    if (success != nullptr && success->session != nullptr) {
                        sessions.enter(std::move(success->session), deadline);
                    }
                }

                if (const auto* failure = result.failure();
                    failure != nullptr &&
                    failure->reason == client::ChainFailure::AdmitTimeout) {
                    poll.record_failure(FailureKind::AdmitTimeout, 0.0);
                }
                std::string number_token;
                if (config.collect_number_tokens) {
                    number_token = measured.last_number_token();
                }

                std::scoped_lock lock{report_mutex};
                report.verify.merge(verify);
                report.tickets.merge(tickets);
                report.poll.merge(poll);
                report.attach.merge(attach);
                report.handoff.merge(handoff);
                report.realm.merge(realm);
                if (result.succeeded() && config.target != LoadgenLoginTarget::Full) {
                    ++report.completed;
                }
                if (config.collect_number_tokens &&
                    !number_token.empty()) {
                    report.number_tokens.push_back(std::move(number_token));
                }
            }
        } catch (...) {
            cancel();
        }
    };
    try {
        for (std::uint64_t slot = 0; slot < worker_count; ++slot) {
            workers.emplace_back(run_worker);
        }
        sessions.maintain();
    } catch (...) {
        cancel();
    }
    joiner.join();
    sessions.rethrow_if_failed();
    if (config.target == LoadgenLoginTarget::Full) {
        report.completed = report.realm_entered - report.unexpected_disconnects;
    }

    if (config.metrics_endpoint.has_value()) {
        report.service_metrics = scrape_metrics(
            *config.metrics_endpoint,
            std::chrono::steady_clock::now() + std::chrono::seconds{5});
    }
    return report;
}

}
