#pragma once

#include "realmmesh/concurrency/bounded_work_pool.hpp"
#include "realmmesh/edge/edge_connection_table.hpp"
#include "realmmesh/game/common/player_data_store.hpp"
#include "realmmesh/game/common/realm_protocol.hpp"
#include "realmmesh/game/realm/realm_config.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace realm::edge {
class EdgeRuntime;
}

namespace realm::observability {
class Logger;
}

namespace realmmesh::protocol::friends::v1 {
class FriendRequest;
}

namespace realm::game::common {
class FriendClient;
struct FriendCallResult;
}

namespace realm::game::realm {

class TrainingRule;
class RealmScenes;
class RealmChat;
class RealmFriends;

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
    Selecting,
    /// 游戏中:以选中角色执行游戏动作。不可回到选角。
    InGame,
};

class RealmSessions final {
public:
    static constexpr std::uint32_t realm_id = 1;
    static constexpr std::size_t max_characters_per_account = 3;

    RealmSessions(
        TrainingRule& rule,
        RealmOutbox& outbox,
        const RealmConfig& config,
        observability::Logger* logger = nullptr,
        RealmScenes* scenes = nullptr,
        RealmChat* chat = nullptr,
        RealmFriends* friends = nullptr);
    RealmSessions(
        common::RealmCharacterStore& store,
        TrainingRule& rule,
        RealmOutbox& outbox,
        const RealmConfig& config);
    ~RealmSessions();

    RealmSessions(const RealmSessions&) = delete;
    RealmSessions& operator=(const RealmSessions&) = delete;

    void enter(edge::EdgeConnectionId session, std::uint64_t account_id);
    void closed(edge::EdgeConnectionId session);
    [[nodiscard]] bool contains(edge::EdgeConnectionId session) const;
    [[nodiscard]] std::optional<RealmSessionPhase> phase(
        edge::EdgeConnectionId session) const;

    using FriendCall = std::function<common::FriendCallResult(common::FriendClient&)>;
    [[nodiscard]] FriendCall prepare_friend_call(
        edge::EdgeConnectionId session,
        ::realmmesh::protocol::friends::v1::FriendRequest request,
        std::chrono::steady_clock::time_point deadline);

    /// 处理已入场会话的 Realm 业务请求。未识别、解码失败或未入场时返回 false。
    [[nodiscard]] bool handle(
        edge::EdgeConnectionId session, std::span<const std::byte> payload);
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
        std::chrono::steady_clock::time_point accepted_at{};
        std::chrono::steady_clock::time_point work_deadline{
            std::chrono::steady_clock::time_point::max()};
    };

    struct FriendAuthorization {};
    struct Session {
        std::uint64_t account_id{0};
        RealmSessionPhase phase{RealmSessionPhase::Selecting};
        std::optional<common::RealmCharacter> character{};
        std::shared_ptr<FriendAuthorization> friend_authorization{};
        common::PartyState party{};
        std::optional<std::uint64_t> pending_data{};
        std::deque<Request> waiting{};
    };

    using DataValue = std::variant<
        common::CharacterRoster,
        common::CreateCharacterResult,
        std::optional<common::RealmCharacter>,
        std::optional<common::TrainingWriteResult>>;
    struct DataResult {
        bool ok{false};
        std::string error{};
        DataValue value{};
        std::chrono::steady_clock::time_point released_at{};
    };
    struct PendingData {
        edge::EdgeConnectionId session;
        std::uint64_t account_id{0};
        std::uint64_t selected_character_id{0};
        Request request;
    };

    [[nodiscard]] std::optional<edge::EdgeConnectionId> replacement_session(
        const PendingData& data) const;
    void expire_data_requests();
    void process_next(edge::EdgeConnectionId id, Session& session);
    void process_party(edge::EdgeConnectionId id, Session& session,
                       const PartyRequest& command, std::uint64_t request_id);
    void disconnect_party(const Session& session);
    bool refresh_party_peer(common::PartyState& view, edge::EdgeConnectionId peer_id) const;
    void publish_party_member(edge::EdgeConnectionId member_id);
    [[nodiscard]] bool process(
        edge::EdgeConnectionId id, Session& session, const Request& request);
    template <typename Step>
    [[nodiscard]] bool guarded(
        edge::EdgeConnectionId id, const Request& request, Step&& step);
    [[nodiscard]] bool submit(
        edge::EdgeConnectionId id,
        Session& session,
        const Request& request,
        std::function<DataResult(common::RealmCharacterStore&)> job);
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
    RealmFriends* friends_{nullptr};
    common::RealmCharacterStore* local_store_{nullptr};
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
    std::chrono::steady_clock::time_point next_data_deadline_{
        std::chrono::steady_clock::time_point::max()};
    std::uint64_t next_data_id_{1};
    concurrency::BoundedWorkPool<DataResult> pool_;
};

}
