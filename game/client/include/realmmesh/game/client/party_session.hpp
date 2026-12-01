#pragma once

#include "realmmesh/game/client/login_chain.hpp"
#include "realmmesh/game/common/realm_protocol.hpp"

namespace realm::game::client {

/// 与选角、Scene 和 Chat 共用 Realm Session。选角后 GET 订阅队伍变化。
class PartySession {
public:
    virtual ~PartySession() = default;
    [[nodiscard]] virtual RealmReply<common::PartyState> party_command(
        const common::PartyCommand& command, TimePoint deadline) = 0;
    /// 推送是完整状态，只保留最新一份。过期的 deadline 只取已缓存推送。
    [[nodiscard]] virtual std::optional<common::PartyState> poll_party(TimePoint deadline) = 0;
};

}  // namespace realm::game::client
