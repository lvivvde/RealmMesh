#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>

namespace realm::game::common {

inline constexpr std::int32_t scene_coordinate_max = 10'000;
inline constexpr std::uint64_t scene_counter_max = 0x7FFF'FFFF'FFFF'FFFFULL;

struct SceneCharacterKey {
    std::uint64_t account_id{0};
    std::uint32_t realm_id{0};
    std::uint64_t character_id{0};
    bool operator==(const SceneCharacterKey&) const = default;
};

struct SceneLocation {
    std::uint64_t shard_id{0};
    std::int32_t x{0};
    std::int32_t y{0};
    bool operator==(const SceneLocation&) const = default;
};

struct SceneOwner {
    std::string realm_incarnation;
    std::uint64_t session_binding{0};
    std::string scene_instance_id;
    std::string scene_incarnation;
    /// 0 仅供静态分片；动态分片写入必须匹配当前分片承载版本。
    std::uint64_t shard_version{0};
    bool operator==(const SceneOwner&) const = default;
};

enum class SceneCommandType : std::uint8_t {
    Enter = 1,
    Move = 2,
    Transfer = 3
};

struct SceneCommand {
    SceneCommandType type{SceneCommandType::Enter};
    std::uint64_t seq{0};
    std::int32_t x{0};
    std::int32_t y{0};
    std::uint64_t target_shard_id{0};
    bool operator==(const SceneCommand&) const = default;
};

struct SceneStoredResult {
    SceneCommand command;
    SceneLocation location;
    std::uint64_t binding_epoch{0};
    SceneOwner owner;
    bool operator==(const SceneStoredResult&) const = default;
};

struct SceneStateRecord {
    SceneCharacterKey character;
    std::uint64_t binding_epoch{0};
    std::optional<SceneOwner> owner;
    std::optional<SceneLocation> confirmed_location;
    std::optional<SceneStoredResult> last_result;
    bool operator==(const SceneStateRecord&) const = default;
};

struct SceneWrite {
    SceneCharacterKey character;
    std::uint64_t expected_epoch{0};
    std::optional<SceneOwner> expected_owner;
    SceneOwner owner;
    SceneCommand command;
    SceneLocation location;
};

enum class SceneWriteOutcome {
    Committed,
    Replayed,
    NotOwned,
    StaleBinding,
    InvalidSequence,
    InvalidCommand,
};
struct SceneWriteResult {
    SceneWriteOutcome outcome{SceneWriteOutcome::NotOwned};
    std::optional<SceneStateRecord> state;
};

class SceneWriteUncertain final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct SceneShardOwner {
    std::string instance_id;
    std::string incarnation;
    bool operator==(const SceneShardOwner&) const = default;
};
struct SceneInstanceState {
    std::string instance_id;
    std::string incarnation;
    bool draining{false};
    bool operator==(const SceneInstanceState&) const = default;
};
struct SceneShardRecord {
    std::uint32_t realm_id{0};
    std::uint64_t shard_id{0};
    std::uint64_t version{0};
    std::optional<SceneShardOwner> owner;
    bool draining{false};
    bool operator==(const SceneShardRecord&) const = default;
};

/// 分片承载的窄边界。同步调用只在工作线程执行；记录不删除，防止版本复用。
class SceneShardStore {
public:
    virtual ~SceneShardStore() = default;
    [[nodiscard]] virtual std::optional<SceneInstanceState>
    scene_instance_state(const std::string& instance_id) const = 0;
    /// 宿主注册成功后发布新 incarnation；同 incarnation 不恢复接纳。
    /// 标记排空与其全部已承载分片的排空标记在同一事务提交；与分配相互栅栏。
    [[nodiscard]] virtual bool compare_exchange_scene_instance(
        const std::optional<SceneInstanceState>& expected,
        const SceneInstanceState& desired) = 0;
    [[nodiscard]] virtual std::optional<SceneShardRecord> shard_state(
        std::uint32_t realm_id, std::uint64_t shard_id) const = 0;
    /// CAS 匹配完整预期记录。承载变化版本 +1；标记排空不换承载版本。
    /// 不支持同承载者恢复接纳；释放前由编排者确认无成员/准备/在途写。
    /// 发出写后的故障抛 SceneWriteUncertain，不能据此宣称 CAS 未生效。
    [[nodiscard]] virtual bool compare_exchange_shard(
        const std::optional<SceneShardRecord>& expected,
        const SceneShardRecord& desired) = 0;
};

enum class SceneWriteResolution { Committed, Unknown };
[[nodiscard]] SceneWriteResolution resolve_scene_write(
    const SceneWrite& write, const std::optional<SceneStateRecord>& observed);

[[nodiscard]] std::string scene_command_digest(const SceneCommand& command);

class RealmSceneStore {
public:
    virtual ~RealmSceneStore() = default;
    [[nodiscard]] virtual std::optional<SceneStateRecord> initialize_scene(
        const SceneCharacterKey& character) = 0;
    [[nodiscard]] virtual std::optional<SceneStateRecord> scene_state(
        const SceneCharacterKey& character) const = 0;
    [[nodiscard]] virtual SceneWriteResult commit_scene(
        const SceneWrite& write) = 0;
    [[nodiscard]] virtual bool revoke_scene(
        const SceneCharacterKey& character,
        std::uint64_t expected_epoch,
        const SceneOwner& expected_owner) = 0;
};

}
