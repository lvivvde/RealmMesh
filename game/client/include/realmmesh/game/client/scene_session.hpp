#pragma once
#include <optional>
#include <variant>
#include "realmmesh/game/client/login_chain.hpp"
#include "realmmesh/game/common/scene_protocol.hpp"

namespace realm::game::client {
using SceneNotice = std::variant<common::SceneEvent, common::SceneUnavailable>;
/// 复用 Login Chain 已建立的 Realm Session,一次只执行一个调用。
/// Enter/Transfer 后可用 GetSceneState 取得快照，再从 poll_scene 消费事件。
/// Unavailable 后再取状态恢复快照。请求等待期间的推送有界缓存。
class SceneSession {
public:
    virtual ~SceneSession() = default;
    [[nodiscard]] virtual RealmReply<common::SceneCommandResult> enter_scene(
        std::uint64_t scene_seq, TimePoint deadline) = 0;
    [[nodiscard]] virtual RealmReply<common::SceneCommandResult> move_in_scene(
        std::uint64_t scene_seq,
        std::int32_t x,
        std::int32_t y,
        TimePoint deadline) = 0;
    [[nodiscard]] virtual RealmReply<common::SceneState> get_scene_state(
        TimePoint deadline) = 0;
    [[nodiscard]] virtual RealmReply<common::SceneCommandResult> transfer_scene(
        std::uint64_t scene_seq,
        std::uint64_t target_shard_id,
        TimePoint deadline) = 0;
    [[nodiscard]] virtual std::optional<SceneNotice> poll_scene(
        TimePoint deadline) = 0;
    /// 请求目标激活快照。旧实现或缺少可信快照时查询已确认的场景状态。
    [[nodiscard]] virtual RealmReply<common::SceneState> transfer_scene_with_state(
        std::uint64_t scene_seq,
        std::uint64_t target_shard_id,
        std::uint64_t /*character_id*/,
        TimePoint deadline) {
        const auto reply = transfer_scene(scene_seq, target_shard_id, deadline);
        if (!reply.ok())
            return {.status = reply.status, .error_code = reply.error_code,
                    .retry_after = reply.retry_after};
        return get_scene_state(deadline);
    }
};
}  // namespace realm::game::client
