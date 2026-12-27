#pragma once

#include "realmmesh/game/client/login_chain.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <exception>
#include <memory>
#include <mutex>

namespace realm::loadgen {

struct LoadgenConfig;
struct LoadgenReport;

namespace detail {

namespace client = ::realm::game::client;

class RealmSessionHold final {
public:
    RealmSessionHold(const LoadgenConfig& config, LoadgenReport& report,
                     client::TimePoint started, std::uint64_t workers);
    [[nodiscard]] bool wait_for_start(client::TimePoint scheduled);
    void enter(std::unique_ptr<client::RealmSession> session, client::TimePoint login_deadline);
    void worker_finished();
    void maintain();
    void cancel(std::exception_ptr failure);
    void rethrow_if_failed();

private:
    void probe_front(std::unique_lock<std::mutex>& lock, client::TimePoint now);
    void probe(std::unique_ptr<client::RealmSession> session, client::TimePoint deadline, bool final);

    struct Pending final {
        client::TimePoint due;
        std::unique_ptr<client::RealmSession> session;
    };

    static constexpr auto probe_timeout = std::chrono::seconds{3};
    const LoadgenConfig& config_;
    LoadgenReport& report_;
    const client::TimePoint started_;
    std::uint64_t workers_;
    std::uint64_t active_{0};
    std::mutex mutex_;
    std::condition_variable ready_;
    std::condition_variable workers_ready_;
    std::exception_ptr failure_;
    std::deque<Pending> sessions_;
    client::TimePoint until_{client::TimePoint::max()};
};

}

}
