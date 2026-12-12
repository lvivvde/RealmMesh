#pragma once

#include <mongocxx/pool.hpp>
#include "realmmesh/game/common/friend_rpc.hpp"

namespace realm::game::common {
struct PlayerDataConfig;
}

namespace realm::game::friends {
class FriendStore {
public:
    FriendStore(
        const common::PlayerDataConfig& config,
        std::size_t max_friends,
        std::size_t max_requests);
    common::friend_wire::FriendReply handle(
        const common::friend_wire::FriendRequest& request);

private:
    mongocxx::pool pool_;
    std::string database_;
    std::size_t max_friends_;
    std::size_t max_requests_;
    std::chrono::milliseconds write_timeout_;
};
}
