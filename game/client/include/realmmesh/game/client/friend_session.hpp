#pragma once

#include "realmmesh/game/client/login_chain.hpp"
#include "realmmesh/game/common/friend_protocol.hpp"

#include <optional>

namespace realm::game::client {

class FriendSession {
public:
    virtual ~FriendSession() = default;
    [[nodiscard]] virtual RealmReply<common::friend_wire::FriendCommandResult>
    friend_command(const common::friend_wire::FriendCommand& command, TimePoint deadline) = 0;
    [[nodiscard]] virtual std::optional<common::friend_wire::FriendNotice>
    poll_friend(TimePoint deadline) = 0;
    [[nodiscard]] virtual bool displaced() const noexcept { return false; }
};

}
