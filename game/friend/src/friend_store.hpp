#pragma once

#include <mongocxx/pool.hpp>
#include "realmmesh/game/common/friend_rpc.hpp"

namespace realm::game::common {
struct PlayerDataConfig;
}

namespace realm::game::friends {
struct FriendConfig;
class FriendStore {
public:
    explicit FriendStore(const common::PlayerDataConfig& config);
    common::friend_wire::FriendReply handle(
        const common::friend_wire::FriendRequest& request,
        const FriendConfig& settings);

private:
    mongocxx::pool pool_;
    std::string database_;
    std::chrono::milliseconds write_timeout_;
};
}
