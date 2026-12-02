#pragma once

#include "realmmesh/concurrency/bounded_work_pool.hpp"
#include "realmmesh/edge/edge_connection_table.hpp"
#include "realmmesh/game/common/player_data_store.hpp"
#include "realmmesh/game/common/realm_protocol.hpp"
#include "realmmesh/game/realm/realm_config.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace realm::edge {
class EdgeRuntime;
}  // namespace realm::edge

namespace realm::observability {
class Logger;
}  // namespace realm::observability

namespace realm::game::realm {

class TrainingRule;
class RealmScenes;
class RealmChat;

/// Realm Session 的出站缝:回包与关闭。生产实现转发到 EdgeRuntime。
class RealmOutbox {
public:
    virtual ~RealmOutbox() = default;
    virtual void send(
        edge::EdgeConnectionId session, std::vector<std::byte> payload) = 0;
    virtual void close(edge::EdgeConnectionId session) = 0;
};

class EdgeRuntimeRealmOutbox final : public RealmOutbox {
public:
    explicit EdgeRuntimeRealmOutbox(edge::EdgeRuntime& runtime)
        : runtime_(runtime) {}

    void send(
        edge::EdgeConnectionId session,
        std::vector<std::byte> payload) override;
    void close(edge::EdgeConnectionId session) override;

private:
    edge::EdgeRuntime& runtime_;
};

enum class RealmSessionPhase : std::uint8_t {
    /// 选角:只受理列表、创建、选择。
    Selecting,
    /// 游戏中:以选中角色执行游戏动作。不可回到选角。
    InGame,
};

/// Realm Session 表与选角、训练处理(#93)。全部方法在帧线程调用;
/// 角色数据访问在有界工作线程上执行(满额回 429,数据源故障回 3010,
/// 会话都保持)。在线表按账号唯一:同账号新会话入场时,旧会话收到
/// RealmSessionDisplaced(1409)后关闭;旧会话在途的写仍会落库,回包丢弃。
/// 同一会话的请求按到达顺序逐个处理。
class RealmSessions final {
public:
    static constexpr std::uint32_t realm_id = 1;
    static constexpr std::size_t max_characters_per_account = 3;

    RealmSessions(
        common::RealmCharacterStore& store,
        TrainingRule& rule,
        RealmOutbox& outbox,
        const RealmConfig& config,
        observability::Logger* logger = nullptr,
        RealmScenes* scenes = nullptr,
        RealmChat* chat = nullptr);
    ~RealmSessions();

    RealmSessions(const RealmSessions&) = delete;
    RealmSessions& operator=(const RealmSessions&) = delete;

    /// EnterRealm 受理后登记会话(选角阶段)。
    void enter(edge::EdgeConnectionId session, std::uint64_t account_id);
    /// 连接关闭:移出在线表,未决请求的回包随之丢弃。
    void closed(edge::EdgeConnectionId session);
    [[nodiscard]] bool contains(edge::EdgeConnectionId session) const;
    [[nodiscard]] std::optional<RealmSessionPhase> phase(
        edge::EdgeConnectionId session) const;

    /// 处理已入场会话的 Realm 业务请求。未识别、解码失败或未入场时返回 false。
    [[nodiscard]] bool handle(
        edge::EdgeConnectionId session, std::span<const std::byte> payload);
    /// 帧尾取回已完成的数据访问并回包。
    void complete(std::size_t max_completions);

    [[nodiscard]] std::size_t online() const noexcept {
        return sessions_.size();
    }

private:
    struct ListRequest {};
    struct CreateRequest {
        std::string name;
    };
    struct SelectRequest {
        std::uint64_t character_id{0};
    };
    struct TrainRequest {
        std::uint64_t seq{0};
    };
    struct LetterRequest {
        bool deliver;
    };
    struct SupplyRequest {
        std::uint64_t target_count;
    };
    enum class Accessory { TrainingToken, StarChartRubbing };
    struct EquipmentRequest {
        Accessory item;
        bool equipped;
    };
    struct PartyRequest {
        common::PartyCommand::Action action;
        std::uint64_t target_character_id;
        std::uint64_t relation_id;
    };
    using RequestBody = std::variant<
        ListRequest, CreateRequest, SelectRequest, TrainRequest, LetterRequest,
        EquipmentRequest, SupplyRequest, PartyRequest>;
    struct Request {
        std::uint64_t request_id{0};
        RequestBody body;
    };

    struct Session {
        std::uint64_t account_id{0};
        RealmSessionPhase phase{RealmSessionPhase::Selecting};
        std::optional<common::RealmCharacter> character;
        common::PartyState party;
        bool busy{false};
        std::deque<Request> waiting;
    };

    using DataValue = std::variant<
        common::CharacterRoster,
        common::CreateCharacterResult,
        std::optional<common::RealmCharacter>,
        std::optional<common::TrainingWriteResult>>;
    struct DataResult {
        bool ok{false};
        std::string error;
        DataValue value;
    };
    struct PendingData {
        edge::EdgeConnectionId session;
        std::uint64_t account_id{0};
        std::uint64_t selected_character_id{0};
        Request request;
    };

    void process_next(edge::EdgeConnectionId id, Session& session);
    void process_party(edge::EdgeConnectionId id, Session& session,
                       const PartyRequest& command, std::uint64_t request_id);
    void disconnect_party(const Session& session);
    bool refresh_party_peer(common::PartyState& view, edge::EdgeConnectionId peer_id) const;
    void publish_party_member(edge::EdgeConnectionId member_id);
    /// 返回 true 表示已提交数据访问(会话进入忙碌,等待完成)。
    [[nodiscard]] bool process(
        edge::EdgeConnectionId id, Session& session, const Request& request);
    /// 执行一步处理;抛异常时回 3010 并返回 false(不占用会话)。
    template <typename Step>
    [[nodiscard]] bool guarded(
        edge::EdgeConnectionId id, const Request& request, Step&& step);
    [[nodiscard]] bool submit(
        edge::EdgeConnectionId id,
        const Session& session,
        const Request& request,
        concurrency::BoundedWorkPool<DataResult>::Job job);
    void finish(
        edge::EdgeConnectionId id,
        Session& session,
        const Request& request,
        const DataResult& result);
    void finish_train(
        edge::EdgeConnectionId id,
        Session& session,
        const Request& request,
        std::uint64_t seq,
        const std::optional<common::TrainingWriteResult>& write);
    void send_error(
        edge::EdgeConnectionId id,
        std::uint64_t request_id,
        int code,
        std::string_view message,
        std::uint32_t retry_after_seconds = 0);
    void send_train_result(
        edge::EdgeConnectionId id,
        std::uint64_t request_id,
        const common::RealmCharacter& character,
        bool replayed);
    [[nodiscard]] common::CharacterSummary summary(
        const common::RealmCharacter& character);

    RealmScenes* scenes_{nullptr};
    RealmChat* chat_{nullptr};
    common::RealmCharacterStore& store_;
    TrainingRule& rule_;
    RealmOutbox& outbox_;
    RealmConfig config_;
    observability::Logger* logger_{nullptr};
    std::unordered_map<edge::EdgeConnectionId, Session> sessions_;
    std::unordered_map<std::uint64_t, edge::EdgeConnectionId> online_;
    // 仅登记已选角且主动查询过队伍的会话。旧客户端不会收到队伍推送。
    std::unordered_map<std::uint64_t, edge::EdgeConnectionId> party_sessions_;
    std::uint64_t next_party_relation_id_{1};
    std::unordered_map<std::uint64_t, PendingData> pending_;
    std::uint64_t next_data_id_{1};
    /// 最后声明、最先析构:先回收工作线程,再释放 store 之外的簿记。
    /// 关闭会话不取消在途访问,写照常落库,只丢回包。
    concurrency::BoundedWorkPool<DataResult> pool_;
};

}  // namespace realm::game::realm
