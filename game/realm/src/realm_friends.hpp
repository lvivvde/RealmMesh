#pragma once

#include "realmmesh/cluster/service_bootstrap.hpp"
#include "realmmesh/game/common/friend_client.hpp"
#include "realmmesh/game/realm/realm_sessions.hpp"
#include "realm_presence.hpp"

namespace realm::game::realm {

class RealmFriends final {
public:
    RealmFriends(
        RealmOutbox& outbox,
        const cluster::ServiceDiscoveryConfig& discovery,
        const RealmConfig::Friends& config,
        observability::MetricsRegistry& metrics);
    ~RealmFriends();

    void selected(edge::EdgeConnectionId id, std::uint64_t account, std::uint64_t character);
    void submit(
        RealmSessions& sessions, edge::EdgeConnectionId id, std::uint64_t request_id,
        common::friend_wire::FriendCommand command);
    void complete(std::size_t limit);
    void closed(edge::EdgeConnectionId id);

private:
    struct Response {
        edge::EdgeConnectionId connection;
        std::vector<std::byte> payload;
    };

    RealmOutbox& outbox_;
    cluster::EtcdServiceRegistry registry_;
    common::FriendClient client_;
    RealmPresence presence_;
    std::unordered_map<edge::EdgeConnectionId, std::uint64_t> pending_;
    std::uint64_t next_id_{1};
    concurrency::BoundedWorkPool<Response> pool_{4, 64};
};

}
