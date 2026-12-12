#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>
#include "realmmesh/edge/edge_connection_table.hpp"
#include "realmmesh/game/common/scene_store.hpp"

namespace realm::network {
struct TransportEndpoint;
}
namespace realm::observability {
class MetricsRegistry;
}
namespace realm::game::realm {
class RealmOutbox;
struct RealmConfig;

class RealmScenes final {
public:
    RealmScenes(
        common::RealmSceneStore& store,
        RealmOutbox& outbox,
        const RealmConfig& config,
        observability::MetricsRegistry& metrics,
        common::SceneShardStore* shards = nullptr);
    ~RealmScenes();
    RealmScenes(const RealmScenes&) = delete;
    RealmScenes& operator=(const RealmScenes&) = delete;
    void selected(
        edge::EdgeConnectionId id, common::SceneCharacterKey character);
    void closed(edge::EdgeConnectionId id);
    [[nodiscard]] bool handle(
        edge::EdgeConnectionId id, std::span<const std::byte> payload);
    /// 帧尾交付场景回包，并返回可见分片可能变化的会话（每会话最多一次）。
    std::vector<edge::EdgeConnectionId> complete(std::size_t max_completions);
    void endpoint(
        const std::optional<network::TransportEndpoint>& value,
        std::string_view instance_id = {});
    void discovery_ready(bool ready);
    struct ChatBinding {
        std::uint64_t shard_id, binding_epoch;
    };
    /// 仅已确认、已激活且没有待处理转场的归属；无网络/存储等待。
    [[nodiscard]] std::optional<ChatBinding> chat_binding(
        edge::EdgeConnectionId) const;

    /// 当前已激活的分片。转场在途或绑定失效时返回 0，同分片移动保留分片。
    [[nodiscard]] std::uint64_t confirmed_shard(edge::EdgeConnectionId) const;

    /// 帧线程在受理位置相关的玩法前读取。场景指令在途或会话不可用时返回空。
    [[nodiscard]] std::optional<common::SceneLocation> confirmed_location(
        edge::EdgeConnectionId) const;

private:
    class Worker;
    std::unique_ptr<Worker> worker_;
};
}
