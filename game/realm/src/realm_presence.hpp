#pragma once

#include "realmmesh/concurrency/bounded_work_pool.hpp"
#include "realmmesh/edge/edge_connection_table.hpp"
#include "realmmesh/game/common/friend_rpc.hpp"

#include <deque>
#include <map>
#include <unordered_map>

namespace realm::observability {
class MetricsRegistry;
}

namespace realm::game::common {
class FriendClient;
}

namespace realm::game::realm {
class RealmOutbox;

class RealmPresence final {
public:
    RealmPresence(
        RealmOutbox& outbox, common::FriendClient& client,
        observability::MetricsRegistry& metrics);

    void selected(edge::EdgeConnectionId id, std::uint64_t account, std::uint64_t character);
    bool watch(edge::EdgeConnectionId id);
    void closed(edge::EdgeConnectionId id);
    void complete(std::size_t limit);

private:
    using Clock = std::chrono::steady_clock;
    using Schedule = std::multimap<Clock::time_point, edge::EdgeConnectionId>;
    struct Member {
        common::friend_wire::PresenceUpdate update;
        std::optional<Schedule::iterator> scheduled;
        std::optional<common::friend_wire::PresenceState> previous;
        bool dispatched{};
        bool isolated{};
    };
    struct Batch {
        common::friend_wire::FriendRequest request;
        std::vector<edge::EdgeConnectionId> connections;
        common::friend_wire::FriendReply reply;
    };

    Batch collect(Clock::time_point now);
    void received(const Batch& batch, Clock::time_point now);
    void notify(edge::EdgeConnectionId id, Member& member,
                const common::friend_wire::PresenceState& state);

    RealmOutbox& outbox_;
    common::FriendClient& client_;
    observability::MetricsRegistry& metrics_;
    std::unordered_map<edge::EdgeConnectionId, Member> members_;
    Schedule renewals_;
    std::deque<common::friend_wire::PresenceUpdate> leaving_;
    std::uint64_t next_id_{1};
    concurrency::BoundedWorkPool<Batch> pool_{2, 2};
};

}
