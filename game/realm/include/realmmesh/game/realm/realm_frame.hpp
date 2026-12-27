#pragma once

#include "realmmesh/edge/edge_connection_table.hpp"
#include "realmmesh/game/common/edge_protocol.hpp"
#include "realmmesh/game/common/session_ticket.hpp"

#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace realm::cluster {
class InstanceBudgetReporter;
}

namespace realm::edge {
class EdgeRuntime;
struct EdgeEvent;
}

namespace realm::observability {
class Logger;
class MetricsRegistry;
}

namespace realm::game::realm {

class RealmSessions;

class RealmFrame final {
public:
    RealmFrame(
        std::size_t max_events_per_frame,
        std::uint64_t conn_capacity,
        RealmSessions& sessions,
        observability::MetricsRegistry* metrics = nullptr);
    ~RealmFrame();

    void started(
        observability::Logger& logger,
        const edge::EdgeRuntime& runtime) const;
    void tick(
        observability::Logger& logger,
        edge::EdgeRuntime& runtime,
        cluster::InstanceBudgetReporter* budget_reporter = nullptr);
    void stopped(observability::Logger& logger) const;

private:
    void handle_enter_realm(
        observability::Logger& logger,
        edge::EdgeRuntime& runtime,
        const edge::EdgeEvent& event,
        const common::EnterRealm& request);
    [[nodiscard]] bool absorb_lifecycle(const edge::EdgeEvent& event);

    std::size_t max_events_per_frame_{0};
    common::SessionTickets tickets_;
    std::unordered_map<edge::EdgeConnectionId, common::SessionTicketClaims>
        authenticated_;
    RealmSessions* sessions_;
    observability::MetricsRegistry* metrics_;
    std::uint64_t entries_{0};
    std::uint64_t heartbeats_{0};

    std::uint64_t conn_capacity_{0};
    std::uint64_t conn_active_{0};
};

}
