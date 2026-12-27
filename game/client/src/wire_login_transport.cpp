#include "realmmesh/game/client/wire_login_transport.hpp"
#include <array>
#include <deque>
#include "realmmesh/game/client/chat_session.hpp"
#include "realmmesh/game/client/friend_session.hpp"
#include "realmmesh/game/client/party_session.hpp"
#include "realmmesh/game/client/scene_session.hpp"

#include "realmmesh/game/common/edge_protocol.hpp"
#include "realmmesh/game/common/realm_protocol.hpp"
#include "realmmesh/network/client/json_field.hpp"
#include "realmmesh/network/transport/transport_config.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace realm::game::client {
namespace {

namespace common = ::realm::game::common;
namespace edge_v1 = ::realmmesh::protocol::edge::v1;
namespace realm_v1 = ::realmmesh::protocol::realm::v1;
namespace net_client = ::realm::network::client;

inline constexpr std::int64_t queue_http_error_invalid_number = 2001;
inline constexpr std::int64_t queue_http_error_issuance_unavailable = 2002;

[[nodiscard]] std::chrono::seconds queue_retry_after(
    const network::Http1Response& response) {
    if (response.status != 503 ||
        net_client::extract_json_int_field(response.body, "code") !=
            queue_http_error_issuance_unavailable) return {};
    const auto* delay = response.header("Retry-After");
    if (!delay) return {};
    std::uint32_t seconds{};
    const auto* end = delay->data() + delay->size();
    const auto [next, error] = std::from_chars(delay->data(), end, seconds);
    if (error != std::errc{} || next != end) return {};
    return std::chrono::seconds{seconds};
}

[[nodiscard]] TimePoint request_deadline(TimePoint deadline,
                                        std::chrono::milliseconds budget) {
    return std::min(deadline, Clock::now() + budget);
}

[[nodiscard]] std::string connect_failure_detail(
    net_client::ConnectFailure failure) {
    switch (failure) {
        case net_client::ConnectFailure::Unsupported:
            return "候选传输不受支持";
        case net_client::ConnectFailure::NetworkUnreachable:
            return "网络不可达";
        case net_client::ConnectFailure::HandshakeTimeout:
            return "握手超时";
        case net_client::ConnectFailure::CertificateRejected:
            return "证书被拒";
        case net_client::ConnectFailure::AlpnRejected:
            return "ALPN 协商失败";
        case net_client::ConnectFailure::AuthenticationRejected:
            return "认证被拒";
        case net_client::ConnectFailure::ProtocolError:
            return "协议错误";
        case net_client::ConnectFailure::Cancelled:
            return "竞速取消";
        case net_client::ConnectFailure::NoCandidate:
            return "无可用候选端点";
    }
    return "未知连接失败";
}

[[nodiscard]] net_client::EndpointCandidate to_endpoint_candidate(
    const common::ServiceEndpoint& endpoint) {
    net_client::EndpointCandidate candidate;
    candidate.protocol =
        endpoint.protocol() == edge_v1::TRANSPORT_PROTOCOL_QUIC
            ? ::realm::network::TransportProtocol::Quic
            : ::realm::network::TransportProtocol::TlsTcp;
    candidate.host = endpoint.address();
    candidate.port = static_cast<std::uint16_t>(
        std::min<std::uint32_t>(endpoint.port(), 0xFFFFU));
    candidate.priority = endpoint.priority();
    return candidate;
}

[[nodiscard]] std::string edge_error_detail(const common::EdgeError& error) {
    return "edge error " + std::to_string(error.code()) + ": " +
           error.message();
}

struct EdgeErrorRecovery final {
    PortRecovery recovery{PortRecovery::Retry};
    std::chrono::seconds retry_after{0};
};

[[nodiscard]] EdgeErrorRecovery classify_edge_error(
    const common::EdgeError& error) {
    EdgeErrorRecovery result;
    switch (static_cast<int>(error.code())) {
    case common::edge_error_invalid_credentials:
        result.recovery = PortRecovery::Restart;
        break;
    case common::edge_error_not_eligible:
        result.recovery = PortRecovery::Fail;
        break;
    case common::edge_error_player_data_unavailable:
        result.recovery = PortRecovery::Restart;
        result.retry_after = std::chrono::seconds{
            std::min<std::uint32_t>(error.retry_after_seconds(), 5U)};
        break;
    case common::edge_error_admission_in_progress:
    case common::edge_error_admission_unavailable:
    case common::edge_error_attach_out_of_budget:
    case common::edge_error_throttled:
        result.retry_after = std::chrono::seconds{
            std::min<std::uint32_t>(error.retry_after_seconds(), 5U)};
        break;
    default:
        break;
    }
    return result;
}

class WireGatewaySession final : public GatewaySession {
public:
    WireGatewaySession(
        std::shared_ptr<net_client::ISecureConnection> connection,
        std::shared_ptr<net_client::ISecureByteStream> stream)
        : connection_(std::move(connection)), stream_(std::move(stream)),
          edge_(stream_) {}

    ~WireGatewaySession() override {
        if (stream_ != nullptr) {
            stream_->shutdown();
        }
    }

    net_client::EdgeClientConnection& edge() noexcept { return edge_; }

private:
    std::shared_ptr<net_client::ISecureConnection> connection_;
    std::shared_ptr<net_client::ISecureByteStream> stream_;
    net_client::EdgeClientConnection edge_;
};

[[nodiscard]] bool valid_accessory(const common::CharacterSummary& character) {
    if (character.star_chart_rubbing_equipped())
        return character.expedition_letter_stage() == 2 && !character.training_token_equipped();
    return !character.training_token_equipped() || character.training_tokens() > 0;
}

[[nodiscard]] RealmCharacterView to_character_view(
    const common::CharacterSummary& summary) {
    return RealmCharacterView{
        .character_id = summary.character_id(),
        .name = summary.name(),
        .exp = summary.exp(),
        .level = summary.level(),
        .training_tokens = summary.training_tokens(),
        .expedition_letter_stage = summary.expedition_letter_stage(),
        .training_token_equipped = summary.training_token_equipped(),
        .star_chart_rubbing_equipped = summary.star_chart_rubbing_equipped(),
        .supply_packs = summary.supply_packs(),
    };
}

struct RealmExchange final {
    RealmCallStatus status{RealmCallStatus::Disconnected};
    int error_code{0};
    std::chrono::seconds retry_after{0};
    std::vector<std::byte> payload;
};

template <typename T>
[[nodiscard]] RealmReply<T> reply_from(const RealmExchange& exchange) {
    RealmReply<T> reply;
    reply.status = exchange.status;
    reply.error_code = exchange.error_code;
    reply.retry_after = exchange.retry_after;
    return reply;
}

class WireRealmSession final : public RealmSession,
                               public SceneSession,
                               public ChatSession,
                               public FriendSession,
                               public PartySession {
public:
    WireRealmSession(
        std::shared_ptr<net_client::ISecureConnection> connection,
        std::shared_ptr<net_client::ISecureByteStream> stream)
        : connection_(std::move(connection)), stream_(std::move(stream)) {}

    ~WireRealmSession() override {
        close();
    }

    net_client::ISecureByteStream& stream() noexcept { return *stream_; }

    [[nodiscard]] bool heartbeat(TimePoint deadline) override {
        const auto exchange = call(
            [](std::uint64_t id) {
                return common::encode(common::HeartbeatRequest{}, id);
            },
            static_cast<std::uint32_t>(
                edge_v1::MESSAGE_ID_S2C_HEARTBEAT_RESPONSE),
            deadline);
        return exchange.status == RealmCallStatus::Ok &&
               common::decode_heartbeat_response(exchange.payload).has_value();
    }
    [[nodiscard]] SceneSession* scene() noexcept override { return this; }
    [[nodiscard]] ChatSession* chat() noexcept override { return this; }
    [[nodiscard]] FriendSession* friends() noexcept override { return this; }
    [[nodiscard]] PartySession* party() noexcept override { return this; }
    [[nodiscard]] bool displaced() const noexcept override { return displaced_; }

    RealmReply<common::friend_wire::FriendCommandResult> friend_command(
        const common::friend_wire::FriendCommand& command, TimePoint deadline) override {
        using Result = common::friend_wire::FriendCommandResult;
        const bool may_write = stream_ && !command.mutation_id().empty();
        RealmExchange exchange;
        try {
            exchange = call(
                [&](std::uint64_t id) { return common::encode_friend_command(command, id); },
                common::friend_wire::FRIEND_COMMAND_RESULT, deadline);
        } catch (const std::invalid_argument&) {
            return malformed<Result>();
        }
        auto reply = reply_from<Result>(exchange);
        if (reply.ok()) {
            auto result = common::decode_friend_command_result(exchange.payload, command.operation());
            if (result) {
                reply.value = std::move(*result);
                return reply;
            }
            reply.status = RealmCallStatus::Malformed;
        }
        if (may_write && reply.status != RealmCallStatus::Rejected) {
            reply.value.set_status(common::friend_wire::UNAVAILABLE);
            reply.value.set_outcome_unknown(true);
        }
        return reply;
    }

    std::optional<common::friend_wire::FriendNotice> poll_friend(TimePoint deadline) override {
        while (!friend_notice_ && stream_ && Clock::now() < deadline) {
            if (!receive_notice(deadline)) break;
        }
        return std::exchange(friend_notice_, std::nullopt);
    }

    RealmReply<common::PartyState> party_command(
        const common::PartyCommand& command, TimePoint deadline) override {
        const auto exchange = call(
            [&](std::uint64_t id) { return common::encode(command, id); },
            realm_v1::MESSAGE_ID_S2C_PARTY_STATE, deadline);
        auto reply = reply_from<common::PartyState>(exchange);
        if (!reply.ok()) return reply;
        auto state = common::decode_party_state(exchange.payload);
        if (!state || !valid_party_state(*state)) return malformed<common::PartyState>();
        // 同一有序连接上，至此读到的推送都早于这份完整应答。
        party_change_.reset();
        reply.value = std::move(*state);
        return reply;
    }
    std::optional<common::PartyState> poll_party(TimePoint deadline) override {
        while (!party_change_ && stream_ && Clock::now() < deadline) {
            if (!receive_notice(deadline)) break;
        }
        return std::exchange(party_change_, std::nullopt);
    }
    RealmReply<common::ChatState> get_chat_state(
        ::realmmesh::protocol::chat::v1::ChannelKind kind,
        TimePoint deadline) override {
        const auto exchange = call(
            [kind](std::uint64_t id) {
                common::GetChatState query;
                query.set_kind(kind);
                return common::encode(query, id);
            },
            1702,
            deadline);
        auto reply = reply_from<common::ChatState>(exchange);
        if (!reply.ok()) return reply;
        const auto state = common::decode_chat_state(exchange.payload);
        if (!state || state->kind() != kind)
            return malformed<common::ChatState>();
        reply.value = *state;
        apply_chat_state(*state);
        return reply;
    }
    RealmReply<common::ChatSendResult> send_chat(
        const common::SendChat& send, TimePoint deadline) override {
        using namespace ::realmmesh::protocol::chat::v1;
        // 非法本地输入不应向 transport 写半个请求。
        try {
            static_cast<void>(common::encode(send, 1));
        } catch (...) {
            return malformed<common::ChatSendResult>();
        }
        const auto exchange = call(
            [&send](std::uint64_t id) {
                return common::encode(send, id);
            },
            1704,
            deadline);
        auto reply = reply_from<common::ChatSendResult>(exchange);
        auto& unknown = chat_unknown_[chat_index(send.kind())];
        if (!reply.ok()) {
            if (exchange.status == RealmCallStatus::Disconnected) {
                unknown = send;
                reply.status = RealmCallStatus::Ok;
                reply.value.set_kind(send.kind());
                reply.value.set_membership_generation(
                    send.membership_generation());
                *reply.value.mutable_epoch() = send.expected_epoch();
                reply.value.set_client_send_seq(send.client_send_seq());
                reply.value.set_outcome(OUTCOME_UNKNOWN);
                reply.value.set_reason(REASON_DEADLINE);
            }
            return reply;
        }
        const auto value = common::decode_chat_send_result(exchange.payload);
        if (!value || value->kind() != send.kind() ||
            value->membership_generation() != send.membership_generation() ||
            value->client_send_seq() != send.client_send_seq() ||
            value->epoch().SerializeAsString() !=
                send.expected_epoch().SerializeAsString())
            return malformed<common::ChatSendResult>();
        reply.value = *value;
        if (unknown &&
            unknown->SerializeAsString() == send.SerializeAsString() &&
            value->outcome() == OUTCOME_REJECTED) {
            reply.value.set_outcome(OUTCOME_UNKNOWN);
            reply.value.set_reason(REASON_OUTCOME_LOST);
            reply.value.set_retry_after_ms(0);
        } else if (value->outcome() == OUTCOME_UNKNOWN)
            unknown = send;
        else if (
            value->outcome() == OUTCOME_ACCEPTED && unknown &&
            unknown->SerializeAsString() == send.SerializeAsString())
            unknown.reset();
        return reply;
    }
    std::optional<ChatNotice> poll_chat(TimePoint deadline) override {
        while (chat_notices_.empty() && stream_) {
            if (!receive_notice(deadline)) return {};
        }
        if (chat_notices_.empty()) return {};
        auto value = std::move(chat_notices_.front());
        chat_notices_.pop_front();
        chat_bytes_ -= std::visit(
            [](const auto& m) {
                return common::encode(m).size();
            },
            value);
        return value;
    }

    [[nodiscard]] RealmReply<common::SceneCommandResult> enter_scene(
        std::uint64_t seq, TimePoint deadline) override {
        const auto exchange = call(
            [seq](std::uint64_t id) {
                common::EnterScene request;
                request.set_scene_seq(seq);
                return common::encode(request, id);
            },
            1502,
            deadline);
        return scene_result(exchange);
    }
    [[nodiscard]] RealmReply<common::SceneCommandResult> move_in_scene(
        std::uint64_t seq,
        std::int32_t x,
        std::int32_t y,
        TimePoint deadline) override {
        const auto exchange = call(
            [=](std::uint64_t id) {
                common::MoveInScene request;
                request.set_scene_seq(seq);
                request.set_x(x);
                request.set_y(y);
                return common::encode(request, id);
            },
            1502,
            deadline);
        return scene_result(exchange);
    }
    [[nodiscard]] RealmReply<common::SceneCommandResult> transfer_scene(
        std::uint64_t seq, std::uint64_t shard, TimePoint deadline) override {
        return send_transfer(seq, shard, false, deadline);
    }
    [[nodiscard]] RealmReply<common::SceneState> transfer_scene_with_state(
        std::uint64_t seq, std::uint64_t shard, std::uint64_t character_id,
        TimePoint deadline) override {
        auto reply = send_transfer(seq, shard, true, deadline);
        if (!reply.ok())
            return {.status = reply.status, .error_code = reply.error_code,
                    .retry_after = reply.retry_after};
        auto& result = reply.value;
        if (!common::valid_transfer_snapshot(result, seq, shard, character_id))
            return get_scene_state(deadline);
        discard_superseded_notices(result);

        common::SceneState state;
        state.set_phase(::realmmesh::protocol::scene::v1::PHASE_ACTIVE);
        state.set_last_scene_seq(seq);
        state.set_binding_epoch(result.binding_epoch());
        *state.mutable_confirmed_location() = result.location();
        state.set_allocated_snapshot(result.release_snapshot());
        // GetSceneState 将最近一次持久化回执标为 replayed。
        result.set_replayed(true);
        *state.mutable_last_result() = std::move(result);
        return {.status = RealmCallStatus::Ok, .value = std::move(state)};
    }
    [[nodiscard]] RealmReply<common::SceneState> get_scene_state(
        TimePoint deadline) override {
        const auto exchange = call(
            [](std::uint64_t id) {
                return common::encode(common::GetSceneState{}, id);
            },
            1505,
            deadline);
        auto reply = reply_from<common::SceneState>(exchange);
        if (!reply.ok()) return reply;
        const auto state = common::decode_scene_state(exchange.payload);
        if (!state) return malformed<common::SceneState>();
        reply.value = *state;
        return reply;
    }
    [[nodiscard]] std::optional<SceneNotice> poll_scene(
        TimePoint deadline) override {
        while (notices_.empty() && stream_) {
            if (!receive_notice(deadline)) return std::nullopt;
        }
        if (notices_.empty()) return std::nullopt;
        auto value = std::move(notices_.front());
        notices_.pop_front();
        scene_bytes_ -= scene_notice_bytes(value);
        return value;
    }

    void close() noexcept override {
        friend_notice_.reset();
        party_change_.reset();
        notices_.clear();
        scene_bytes_ = 0;
        chat_notices_.clear();
        chat_buffered_.clear();
        chat_bytes_ = 0;
        chat_states_ = {};
        chat_watermarks_ = {};
        chat_unknown_ = {};
        edge_.reset();
        if (stream_ != nullptr) {
            stream_->shutdown();
            stream_.reset();
        }
        connection_.reset();
    }

    [[nodiscard]] RealmReply<RealmRoster> list_characters(
        TimePoint deadline) override {
        const auto exchange = call(
            [](std::uint64_t id) {
                return common::encode(common::ListCharacters{}, id);
            },
            realm_v1::MESSAGE_ID_S2C_CHARACTER_LIST,
            deadline);
        auto reply = reply_from<RealmRoster>(exchange);
        if (!reply.ok()) return reply;
        const auto list = common::decode_character_list(exchange.payload);
        if (!list.has_value()) return malformed<RealmRoster>();
        for (const auto& summary : list->characters()) {
            if (!valid_accessory(summary)) return malformed<RealmRoster>();
            reply.value.characters.push_back(to_character_view(summary));
        }
        reply.value.last_selected_character_id =
            list->last_selected_character_id();
        return reply;
    }

    [[nodiscard]] RealmReply<RealmCharacterView> create_character(
        std::string_view name, TimePoint deadline) override {
        const auto exchange = call(
            [name](std::uint64_t id) {
                common::CreateCharacter request;
                request.set_name(std::string{name});
                return common::encode(request, id);
            },
            realm_v1::MESSAGE_ID_S2C_CHARACTER_CREATED,
            deadline);
        auto reply = reply_from<RealmCharacterView>(exchange);
        if (!reply.ok()) return reply;
        const auto created =
            common::decode_character_created(exchange.payload);
        if (!created || !valid_accessory(created->character()))
            return malformed<RealmCharacterView>();
        reply.value = to_character_view(created->character());
        return reply;
    }

    [[nodiscard]] RealmReply<RealmSelection> select_character(
        std::uint64_t character_id, TimePoint deadline) override {
        const auto exchange = call(
            [character_id](std::uint64_t id) {
                common::SelectCharacter request;
                request.set_character_id(character_id);
                return common::encode(request, id);
            },
            realm_v1::MESSAGE_ID_S2C_CHARACTER_SELECTED,
            deadline);
        auto reply = reply_from<RealmSelection>(exchange);
        if (!reply.ok()) return reply;
        const auto selected =
            common::decode_character_selected(exchange.payload);
        if (!selected || !valid_accessory(selected->character()))
            return malformed<RealmSelection>();
        reply.value.character = to_character_view(selected->character());
        reply.value.training_seq = selected->training_seq();
        return reply;
    }

    [[nodiscard]] RealmReply<RealmTraining> train(
        std::uint64_t seq, TimePoint deadline) override {
        const auto exchange = call(
            [seq](std::uint64_t id) {
                common::Train request;
                request.set_seq(seq);
                return common::encode(request, id);
            },
            realm_v1::MESSAGE_ID_S2C_TRAIN_RESULT,
            deadline);
        auto reply = reply_from<RealmTraining>(exchange);
        if (!reply.ok()) return reply;
        const auto result = common::decode_train_result(exchange.payload);
        if (!result.has_value()) return malformed<RealmTraining>();
        reply.value = RealmTraining{
            .character_id = result->character_id(),
            .exp = result->exp(),
            .level = result->level(),
            .seq = result->seq(),
            .replayed = result->replayed(),
            .training_tokens = result->training_tokens(),
        };
        return reply;
    }

    [[nodiscard]] RealmReply<RealmCharacterView> expedition_letter(
        bool deliver, TimePoint deadline) override {
        const auto exchange = call(
            [deliver](std::uint64_t id) {
                common::ExpeditionLetterRequest request;
                request.set_action(deliver ? common::ExpeditionLetterRequest::DELIVER
                                           : common::ExpeditionLetterRequest::ACCEPT);
                return common::encode(request, id);
            },
            realm_v1::MESSAGE_ID_S2C_EXPEDITION_LETTER_RESULT,
            deadline);
        auto reply = reply_from<RealmCharacterView>(exchange);
        if (!reply.ok()) return reply;
        const auto result = common::decode_expedition_letter_result(exchange.payload);
        if (!result || !result->has_character() || !result->character().character_id())
            return malformed<RealmCharacterView>();
        const auto stage = result->character().expedition_letter_stage();
        if (!valid_accessory(result->character()) || (stage != 2 && (deliver || stage != 1)))
            return malformed<RealmCharacterView>();
        reply.value = to_character_view(result->character());
        return reply;
    }

    [[nodiscard]] RealmReply<RealmCharacterView> redeem_camp_supply(
        std::uint64_t target_count, TimePoint deadline) override {
        const auto exchange = call(
            [target_count](std::uint64_t id) {
                common::RedeemCampSupply request;
                request.set_target_count(target_count);
                return common::encode(request, id);
            },
            realm_v1::MESSAGE_ID_S2C_CAMP_SUPPLY_REDEEMED,
            deadline);
        auto reply = reply_from<RealmCharacterView>(exchange);
        if (!reply.ok()) return reply;
        const auto result = common::decode_camp_supply_redeemed(exchange.payload);
        if (!result || !result->has_character() || !result->character().character_id() ||
            target_count == 0 || result->character().supply_packs() != target_count ||
            !valid_accessory(result->character()))
            return malformed<RealmCharacterView>();
        reply.value = to_character_view(result->character());
        return reply;
    }

    [[nodiscard]] RealmReply<RealmCharacterView> set_training_token_equipped(
        bool equipped, TimePoint deadline) override {
        common::SetTrainingTokenEquipped request;
        request.set_equipped(equipped);
        return set_equipment(request, realm_v1::MESSAGE_ID_S2C_TRAINING_TOKEN_EQUIPMENT_RESULT,
                             common::decode_training_token_equipment_result,
                             &RealmCharacterView::training_token_equipped, deadline);
    }

    [[nodiscard]] RealmReply<RealmCharacterView> set_star_chart_rubbing_equipped(
        bool equipped, TimePoint deadline) override {
        common::SetStarChartRubbingEquipped request;
        request.set_equipped(equipped);
        return set_equipment(request, realm_v1::MESSAGE_ID_S2C_STAR_CHART_RUBBING_EQUIPMENT_RESULT,
                             common::decode_star_chart_rubbing_equipment_result,
                             &RealmCharacterView::star_chart_rubbing_equipped, deadline);
    }

private:
    template <typename Request, typename Decode>
    RealmReply<RealmCharacterView> set_equipment(
        const Request& request, common::RealmMessageId response_id, Decode decode,
        bool RealmCharacterView::*equipped_flag, TimePoint deadline) {
        const auto exchange = call(
            [&](std::uint64_t id) { return common::encode(request, id); }, response_id, deadline);
        auto reply = reply_from<RealmCharacterView>(exchange);
        if (!reply.ok()) return reply;
        const auto result = decode(exchange.payload);
        if (!result || !result->has_character() || !result->character().character_id() ||
            !valid_accessory(result->character()))
            return malformed<RealmCharacterView>();
        reply.value = to_character_view(result->character());
        if (reply.value.*equipped_flag != request.equipped()) return malformed<RealmCharacterView>();
        return reply;
    }

    RealmReply<common::SceneCommandResult> send_transfer(
        std::uint64_t seq, std::uint64_t shard, bool include_snapshot,
        TimePoint deadline) {
        return scene_result(call(
            [=](std::uint64_t id) {
                common::TransferScene request;
                request.set_scene_seq(seq);
                request.set_target_shard_id(shard);
                request.set_include_snapshot(include_snapshot);
                return common::encode(request, id);
            },
            1502, deadline));
    }
    static std::size_t scene_notice_bytes(const SceneNotice& notice) {
        return std::visit([](const auto& m) { return common::encode(m).size(); }, notice);
    }
    // 此队列只含转场回执到达前的推送。保留目标的新事件、缺口与当前绑定告警。
    void discard_superseded_notices(const common::SceneCommandResult& result) {
        const auto& snapshot = result.snapshot();
        std::erase_if(notices_, [&](const SceneNotice& notice) {
            if (const auto* event = std::get_if<common::SceneEvent>(&notice)) {
                if (event->shard_id() == snapshot.shard_id() &&
                    (event->shard_incarnation() != snapshot.shard_incarnation() ||
                     event->event_seq() > snapshot.event_seq()))
                    return false;
            } else if (std::get<common::SceneUnavailable>(notice).binding_epoch() >=
                       result.binding_epoch()) {
                return false;
            }
            scene_bytes_ -= scene_notice_bytes(notice);
            return true;
        });
    }
    static RealmReply<common::SceneCommandResult> scene_result(
        const RealmExchange& exchange) {
        auto reply = reply_from<common::SceneCommandResult>(exchange);
        if (!reply.ok()) return reply;
        const auto result =
            common::decode_scene_command_result(exchange.payload);
        if (!result) return malformed<common::SceneCommandResult>();
        reply.value = *result;
        return reply;
    }
    static bool valid_party_state(const common::PartyState& state) {
        if (state.status() != common::PartyState::GROUPED &&
            (state.peer_shard_id() != 0 || state.peer_accessory() != common::PartyState::ACCESSORY_UNSPECIFIED)) {
            return false;
        }
        switch (state.status()) {
            case common::PartyState::SOLO:
                return state.relation_id() == 0 && state.peer_character_id() == 0 &&
                       state.peer_name().empty();
            case common::PartyState::INCOMING:
            case common::PartyState::OUTGOING:
            case common::PartyState::GROUPED:
                return state.relation_id() != 0 && state.peer_character_id() != 0 &&
                       !state.peer_name().empty();
            default:
                return false;
        }
    }
    bool accept_displacement(std::span<const std::byte> payload) {
        if (!common::decode_realm_session_displaced(payload) ||
            common::realm_request_id(payload) != 0) {
            return false;
        }
        displaced_ = true;
        close();
        return true;
    }
    bool receive_notice(TimePoint deadline) {
        const auto payload = edge().receive_frame(deadline);
        return payload && !accept_displacement(*payload) && notice(*payload);
    }
    bool notice(std::span<const std::byte> payload) {
        if (auto update = common::decode_friend_notice(payload)) {
            if (friend_notice_) {
                update->set_requests_changed(
                    update->requests_changed() || friend_notice_->requests_changed());
                update->set_friends_changed(
                    update->friends_changed() || friend_notice_->friends_changed());
            }
            friend_notice_ = std::move(*update);
            return true;
        }
        if (const auto m = common::decode_chat_message(payload)) {
            chat_message(*m);
            return true;
        }
        if (const auto m = common::decode_chat_unavailable(payload)) {
            chat_states_[chat_index(m->kind())].reset();
            discard_chat(m->kind());
            queue_chat(*m);
            return true;
        }
        std::optional<SceneNotice> value;
        if (const auto event = common::decode_scene_event(payload))
            value = *event;
        else if (
            const auto unavailable = common::decode_scene_unavailable(payload))
            value = *unavailable;
        if (!value) {
            auto change = common::decode_party_changed(payload);
            if (!change) return false;
            if (common::realm_request_id(payload) != 0 || !valid_party_state(*change)) {
                close();
                return true;
            }
            party_change_ = std::move(*change);
            return true;
        }
        const auto bytes = scene_notice_bytes(*value);
        if (notices_.size() >= 256 || bytes > 256 * 1024 - scene_bytes_) {
            close();
            return true;
        }
        scene_bytes_ += bytes;
        notices_.push_back(std::move(*value));
        return true;
    }
    static std::size_t chat_index(
        ::realmmesh::protocol::chat::v1::ChannelKind k) {
        return k == ::realmmesh::protocol::chat::v1::CHANNEL_KIND_REALM ? 0 : 1;
    }
    void discard_chat(::realmmesh::protocol::chat::v1::ChannelKind kind) {
        std::erase_if(chat_buffered_, [&](const auto& m) {
            if (m.epoch().channel().kind() != kind) return false;
            chat_bytes_ -= common::encode(m).size();
            return true;
        });
        std::erase_if(chat_notices_, [&](const auto& value) {
            return std::visit(
                [&](const auto& m) {
                    using T = std::decay_t<decltype(m)>;
                    const auto k = [&] {
                        if constexpr (std::is_same_v<T, common::ChatMessage>)
                            return m.epoch().channel().kind();
                        else
                            return m.kind();
                    }();
                    if (k != kind) return false;
                    chat_bytes_ -= common::encode(m).size();
                    return true;
                },
                value);
        });
    }
    template <typename M>
    void queue_chat(const M& m) {
        const auto bytes = common::encode(m).size();
        if (!common::chat_budget_allows(
                {chat_notices_.size() + chat_buffered_.size(), chat_bytes_},
                {1, bytes},
                {common::chat_client_notifications_max,
                 common::chat_client_notification_bytes_max})) {
            // 缓存溢出是连续交付终点；关闭会话同时清空所有旧资格。
            close();
            return;
        }
        chat_bytes_ += bytes;
        chat_notices_.push_back(m);
    }
    void chat_message(const common::ChatMessage& message) {
        using namespace ::realmmesh::protocol::chat::v1;
        const auto index = chat_index(message.epoch().channel().kind());
        const auto& state = chat_states_[index];
        if (!state || state->phase() != PHASE_ACTIVE) {
            const auto bytes = common::encode(message).size();
            if (!common::chat_budget_allows(
                    {chat_notices_.size() + chat_buffered_.size(), chat_bytes_},
                    {1, bytes},
                    {common::chat_client_notifications_max,
                     common::chat_client_notification_bytes_max})) {
                close();
                return;
            }
            chat_bytes_ += bytes;
            chat_buffered_.push_back(message);
            return;
        }
        if (state->phase() != PHASE_ACTIVE ||
            state->membership_generation() != message.membership_generation() ||
            state->epoch().SerializeAsString() !=
                message.epoch().SerializeAsString())
            return;
        auto& watermark = chat_watermarks_[index];
        if (message.channel_seq() <= watermark) return;
        if (message.channel_seq() != watermark + 1) {
            const auto k = message.epoch().channel().kind();
            chat_states_[index] = common::ChatState{};
            discard_chat(k);
            common::ChatUnavailable notice;
            notice.set_kind(k);
            notice.set_reason(REASON_GAP);
            notice.set_rejoin_required(true);
            queue_chat(notice);
            return;
        }
        watermark = message.channel_seq();
        queue_chat(message);
    }
    void apply_chat_state(const common::ChatState& state) {
        using namespace ::realmmesh::protocol::chat::v1;
        // 查询暂时 BUSY/UNAVAILABLE 不撤销通知资格；显式 ChatUnavailable
        // 才暂停它。
        if (state.phase() != PHASE_ACTIVE) return;
        const auto index = chat_index(state.kind());
        const auto previous = chat_states_[index];
        const bool changed = !previous ||
                             previous->membership_generation() !=
                                 state.membership_generation() ||
                             previous->epoch().SerializeAsString() !=
                                 state.epoch().SerializeAsString();
        chat_states_[index] = state;
        if (changed) {
            chat_watermarks_[index] = state.join_watermark();
            // 删除上一资格已排入的通知；首次取状态前的推送留到下方过滤。
            std::erase_if(chat_notices_, [&](const auto& value) {
                if (const auto* m = std::get_if<common::ChatMessage>(&value);
                    m && m->epoch().channel().kind() == state.kind() &&
                    (m->membership_generation() !=
                         state.membership_generation() ||
                     m->epoch().SerializeAsString() !=
                         state.epoch().SerializeAsString())) {
                    chat_bytes_ -= common::encode(*m).size();
                    return true;
                }
                return false;
            });
        }
        std::deque<common::ChatMessage> waiting;
        for (auto it = chat_buffered_.begin(); it != chat_buffered_.end();) {
            if (it->epoch().channel().kind() != state.kind()) {
                ++it;
                continue;
            }
            chat_bytes_ -= common::encode(*it).size();
            waiting.push_back(std::move(*it));
            it = chat_buffered_.erase(it);
        }
        for (const auto& m : waiting) {
            if (!stream_) break;
            chat_message(m);
        }
    }
    std::optional<common::friend_wire::FriendNotice> friend_notice_;
    std::optional<common::PartyState> party_change_;
    std::deque<SceneNotice> notices_;
    std::size_t scene_bytes_{0};
    std::deque<ChatNotice> chat_notices_;
    std::deque<common::ChatMessage> chat_buffered_;
    std::size_t chat_bytes_{0};
    std::array<std::optional<common::ChatState>, 2> chat_states_{};
    std::array<std::uint64_t, 2> chat_watermarks_{};
    std::array<std::optional<common::SendChat>, 2> chat_unknown_{};
    net_client::EdgeClientConnection& edge() {
        if (!edge_.has_value()) edge_.emplace(stream_, common::friend_frame_max);
        return *edge_;
    }

    template <typename T>
    [[nodiscard]] static RealmReply<T> malformed() {
        RealmReply<T> reply;
        reply.status = RealmCallStatus::Malformed;
        return reply;
    }

    template <typename Encode>
    [[nodiscard]] RealmExchange call(
        Encode encode, std::uint32_t expected, TimePoint deadline) {
        RealmExchange exchange;
        if (stream_ == nullptr) {
            if (displaced_) exchange.status = RealmCallStatus::Displaced;
            return exchange;
        }
        const auto request_id = next_request_id_++;
        if (!edge().send_frame(encode(request_id), deadline)) {
            return exchange;
        }
        for (;;) {
            auto payload = edge().receive_frame(deadline);
            if (!payload.has_value()) {
                return exchange;
            }
            if (notice(*payload)) {
                if (stream_ == nullptr) return exchange;
                continue;
            }
            if (const auto chat_id = common::chat_message_id(*payload)) {
                if (static_cast<std::uint32_t>(*chat_id) == expected &&
                    common::chat_request_id(*payload) == request_id) {
                    exchange.status = RealmCallStatus::Ok;
                    exchange.payload = std::move(*payload);
                    return exchange;
                }
                continue;
            }
            if (const auto scene_id = common::scene_message_id(*payload)) {
                if (static_cast<std::uint32_t>(*scene_id) == expected &&
                    common::scene_request_id(*payload) == request_id) {
                    exchange.status = RealmCallStatus::Ok;
                    exchange.payload = std::move(*payload);
                    return exchange;
                }
                continue;
            }
            if (const auto message_id = common::realm_message_id(*payload)) {
                if (*message_id ==
                    realm_v1::MESSAGE_ID_S2C_REALM_SESSION_DISPLACED) {
                    exchange.status = accept_displacement(*payload)
                        ? RealmCallStatus::Displaced : RealmCallStatus::Malformed;
                    return exchange;
                }
                if (static_cast<std::uint32_t>(*message_id) == expected &&
                    common::realm_request_id(*payload) == request_id) {
                    exchange.status = RealmCallStatus::Ok;
                    exchange.payload = std::move(*payload);
                    return exchange;
                }
                continue;
            }
            const auto edge_id = common::edge_message_id(*payload);
            if (!edge_id.has_value()) {
                if (const auto id = common::friend_command_result_id(*payload)) {
                    if (expected != common::friend_wire::FRIEND_COMMAND_RESULT || *id != request_id)
                        continue;
                    exchange.status = RealmCallStatus::Ok;
                    exchange.payload = std::move(*payload);
                    return exchange;
                }
                exchange.status = RealmCallStatus::Malformed;
                return exchange;
            }
            if (static_cast<std::uint32_t>(*edge_id) == expected &&
                common::edge_request_id(*payload) == request_id) {
                exchange.status = RealmCallStatus::Ok;
                exchange.payload = std::move(*payload);
                return exchange;
            }
            if (*edge_id != edge_v1::MESSAGE_ID_S2C_ERROR ||
                common::edge_request_id(*payload) != request_id) {
                continue;
            }
            const auto error = common::decode_edge_error(*payload);
            if (!error.has_value()) {
                exchange.status = RealmCallStatus::Malformed;
                return exchange;
            }
            exchange.status = RealmCallStatus::Rejected;
            exchange.error_code = static_cast<int>(error->code());
            exchange.retry_after =
                std::chrono::seconds{error->retry_after_seconds()};
            return exchange;
        }
    }

    std::shared_ptr<net_client::ISecureConnection> connection_;
    std::shared_ptr<net_client::ISecureByteStream> stream_;
    std::optional<net_client::EdgeClientConnection> edge_;
    std::uint64_t next_request_id_{1};
    bool displaced_{false};
};

}

PortStatus WireEnterRealmRedeemer::redeem(
    net_client::ISecureByteStream& stream,
    std::string_view enter_realm_ticket,
    TimePoint deadline) {
    net_client::EdgeClientConnection edge(stream);
    common::EnterRealm request;
    request.set_enter_realm_ticket(std::string{enter_realm_ticket});
    if (!edge.send_frame(common::encode(request, 0), deadline)) {
        return PortStatus::error(ChainFailure::EnterRealmRejected,
                                 "EnterRealm 帧发送失败", false,
                                 PortFailureCategory::Transport);
    }
    for (;;) {
        const auto payload = edge.receive_frame(deadline);
        if (!payload.has_value()) {
            return PortStatus::error(ChainFailure::EnterRealmRejected,
                                     "未在窗口内收到入场回执", false,
                                     PortFailureCategory::Timeout);
        }
        const auto message_id = common::edge_message_id(*payload);
        if (!message_id.has_value()) {
            return PortStatus::error(ChainFailure::EnterRealmRejected, "坏帧");
        }
        if (*message_id == edge_v1::MESSAGE_ID_S2C_ENTER_REALM_ACCEPTED) {
            if (!common::decode_enter_realm_accepted(*payload).has_value()) {
                return PortStatus::error(ChainFailure::EnterRealmRejected,
                                         "坏帧");
            }
            return PortStatus::success();
        }
        if (*message_id == edge_v1::MESSAGE_ID_S2C_ERROR) {
            const auto error = common::decode_edge_error(*payload);
            return PortStatus::error(
                ChainFailure::EnterRealmRejected,
                error.has_value() ? edge_error_detail(*error) : "入场被拒");
        }
    }
}

WireLoginTransport::WireLoginTransport(WireEndpoints endpoints,
                                       EnterRealmRedeemer& redeemer,
                                       WireTransportOptions options)
    : endpoints_(std::move(endpoints)), redeemer_(redeemer),
      options_(std::move(options)),
      tls_options_{.verify_peer = endpoints_.verify_peer,
                   .reset_close_on_release =
                       options_.reset_close_on_release},
      gateway_dialer_(std::string{::realm::network::kEdgeAlpn},
                      endpoints_.verify_peer,
                      options_.reset_close_on_release,
                      options_.tls_dial_failure_observer),
      realm_dialer_(std::string{::realm::network::kEdgeAlpn},
                    endpoints_.verify_peer,
                    options_.reset_close_on_release,
                    options_.tls_dial_failure_observer),
      gateway_connector_(gateway_dialer_, options_.connector),
      realm_connector_(realm_dialer_, options_.connector) {}

WireLoginTransport::~WireLoginTransport() = default;

std::optional<network::Http1Response> WireLoginTransport::call(
    HttpSegment segment,
    std::string_view method,
    std::string_view target,
    const std::optional<std::string>& bearer,
    std::string_view body,
    TimePoint deadline) {
    const bool queue = segment == HttpSegment::Queue;
    auto& connection = queue ? queue_connection_ : login_connection_;
    const std::string& host =
        queue ? endpoints_.queue_host : endpoints_.login_verify_host;
    const std::uint16_t port =
        queue ? endpoints_.queue_port : endpoints_.login_verify_port;

    for (int attempt = 0; attempt < 2; ++attempt) {
        if (connection == nullptr) {
            auto dial = net_client::Http1ClientConnection::dial(
                host, port, tls_options_,
                request_deadline(deadline, options_.request_timeout));
            if (!dial.ok()) {
                if (options_.tls_dial_failure_observer) {
                    options_.tls_dial_failure_observer(
                        dial.failure, dial.last_errno);
                }
                return std::nullopt;
            }
            connection = std::make_unique<net_client::Http1ClientConnection>(
                std::move(dial.stream));
        }
        auto response = connection->request(
            method, target, host, bearer, body,
            request_deadline(deadline, options_.request_timeout));
        if (response) return response;
        connection.reset();
    }
    return std::nullopt;
}

PortValue<VerifyResult> WireLoginTransport::verify(
    std::string_view account,
    std::string_view credential,
    TimePoint deadline) {
    PortValue<VerifyResult> result;
    const std::string body = "{\"account\":\"" + std::string{account} +
                             "\",\"credential\":\"" +
                             std::string{credential} + "\"}";
    const auto response = call(HttpSegment::LoginVerify, "POST",
                               "/v1/login/verify", std::nullopt, body, deadline);
    if (!response.has_value()) {
        result.status = PortStatus::error(
            ChainFailure::VerifyRejected, "健全服请求失败", false,
            PortFailureCategory::Transport);
        return result;
    }
    const auto token =
        net_client::extract_json_string_field(response->body, "identity_token");
    if (response->status == 503) {
        const auto retry_after = net_client::extract_json_int_field(
            response->body, "retry_after_seconds");
        result.status = PortStatus::error(
            ChainFailure::VerifyRejected, "健全服繁忙: http_status=503", false,
            PortFailureCategory::Protocol, PortRecovery::Retry,
            std::chrono::seconds{std::clamp<std::int64_t>(
                retry_after.value_or(1), 1, 5)});
        return result;
    }
    if (response->status != 200 || !token.has_value()) {
        result.status = PortStatus::error(
            ChainFailure::VerifyRejected,
            "健全服拒绝: http_status=" + std::to_string(response->status));
        return result;
    }
    result.value.identity_token = *token;
    result.status = PortStatus::success();
    return result;
}

PortValue<TicketResult> WireLoginTransport::take_ticket(
    std::string_view identity_token,
    TimePoint deadline) {
    PortValue<TicketResult> result;
    const auto response = call(HttpSegment::Queue, "POST", "/v1/queue/tickets",
                               std::string{identity_token}, "", deadline);
    if (!response.has_value()) {
        result.status = PortStatus::error(
            ChainFailure::TicketRejected, "排队服请求失败", false,
            PortFailureCategory::Transport);
        return result;
    }
    const auto token = net_client::extract_json_string_field(
        response->body, "queue_number_token");
    const auto number =
        net_client::extract_json_int_field(response->body, "number");
    if (response->status != 202 || !token.has_value() || !number.has_value() ||
        *number < 0) {
        result.status = PortStatus::error(
            ChainFailure::TicketRejected,
            "取号被拒: http_status=" + std::to_string(response->status),
            false, PortFailureCategory::Protocol, PortRecovery::Retry,
            queue_retry_after(*response));
        return result;
    }
    result.value.queue_number_token = *token;
    result.value.number = static_cast<std::uint64_t>(*number);
    result.status = PortStatus::success();
    return result;
}

PortValue<ProgressResult> WireLoginTransport::poll_progress(
    TimePoint deadline) {
    PortValue<ProgressResult> result;
    const auto response = call(HttpSegment::Queue, "GET", "/v1/queue/progress",
                               std::nullopt, "", deadline);
    if (!response.has_value()) {
        result.status = PortStatus::error(
            ChainFailure::ProgressFailed, "进度请求失败", false,
            PortFailureCategory::Transport);
        return result;
    }
    const auto released =
        net_client::extract_json_int_field(response->body, "released_number");
    if (response->status != 200 || !released.has_value() || *released < 0) {
        result.status = PortStatus::error(
            ChainFailure::ProgressFailed,
            "进度响应畸形: http_status=" + std::to_string(response->status));
        return result;
    }
    result.value.released_number = static_cast<std::uint64_t>(*released);
    if (const auto rate =
            net_client::extract_json_int_field(response->body, "admit_rate");
        rate.has_value() && *rate > 0) {
        result.value.admit_rate = static_cast<double>(*rate);
    }
    result.status = PortStatus::success();
    return result;
}

PortValue<TicketMeResult> WireLoginTransport::ticket_me(
    std::string_view queue_number_token,
    TimePoint deadline) {
    PortValue<TicketMeResult> result;
    const auto response = call(HttpSegment::Queue, "GET",
                               "/v1/queue/tickets/me",
                               std::string{queue_number_token}, "", deadline);
    if (!response.has_value()) {
        result.status = PortStatus::error(
            ChainFailure::ProgressFailed, "查号请求失败", false,
            PortFailureCategory::Transport);
        return result;
    }
    const auto status =
        net_client::extract_json_string_field(response->body, "status");
    if (response->status == 401) {
        const auto code =
            net_client::extract_json_int_field(response->body, "code");
        if (code.has_value() && *code == queue_http_error_invalid_number) {
            result.status = PortStatus::error(
                ChainFailure::TicketRejected, "号牌无效或已过期",
                /*credential_expired=*/true,
                PortFailureCategory::Protocol,
                PortRecovery::Restart);
            return result;
        }
        result.status = PortStatus::error(
            ChainFailure::ProgressFailed,
            "查号被拒: http_status=401 code=" +
                (code.has_value() ? std::to_string(*code) : std::string{"?"}));
        return result;
    }
    if (response->status != 200 || !status.has_value()) {
        result.status = PortStatus::error(
            ChainFailure::ProgressFailed,
            "查号响应畸形: http_status=" + std::to_string(response->status));
        return result;
    }
    if (*status == "admitted") {
        const auto grant = net_client::extract_json_string_field(
            response->body, "admission_grant");
        if (!grant.has_value() || grant->empty()) {
            result.status = PortStatus::error(ChainFailure::ProgressFailed,
                                              "放行响应缺 Admission Grant",
                                              false,
                                              PortFailureCategory::Protocol,
                                              PortRecovery::Restart);
            return result;
        }
        result.value.admission_grant = *grant;
        const auto grace =
            net_client::extract_json_int_field(response->body, "expires_in");
        if (!grace.has_value() || *grace <= 0) {
            result.status = PortStatus::error(ChainFailure::ProgressFailed,
                                              "放行响应缺有效 expires_in",
                                              false,
                                              PortFailureCategory::Protocol,
                                              PortRecovery::Restart);
            return result;
        }
        result.value.admission_grant_ttl = std::chrono::seconds{*grace};
        result.status = PortStatus::success();
        return result;
    }
    if (const auto position =
            net_client::extract_json_int_field(response->body, "position");
        position.has_value() && *position >= 0) {
        result.value.position = static_cast<std::uint64_t>(*position);
    }
    result.status = PortStatus::success();
    return result;
}

PortStatus WireLoginTransport::connect_racing(
    Segment segment,
    std::span<const net_client::EndpointCandidate> candidates,
    std::shared_ptr<net_client::ISecureConnection>& connection_out,
    std::shared_ptr<net_client::ISecureByteStream>& stream_out,
    TimePoint deadline) {
    const bool gateway = segment == Segment::Gateway;
    const auto failure = gateway ? ChainFailure::GatewayConnectFailed
                                 : ChainFailure::RealmConnectFailed;
    if (Clock::now() >= deadline) {
        return PortStatus::error(ChainFailure::DeadlineExceeded,
                                 "窗口内无建连预算", false,
                                 PortFailureCategory::Timeout);
    }
    auto& connector = gateway ? gateway_connector_ : realm_connector_;
    auto attempt = connector.connect(candidates, options_.network_id);
    if (const auto* cause = std::get_if<net_client::ConnectFailure>(&attempt);
        cause != nullptr) {
        return PortStatus::error(failure, connect_failure_detail(*cause),
                                 false, PortFailureCategory::Transport);
    }
    auto connection =
        std::get<std::shared_ptr<net_client::ISecureConnection>>(attempt);
    auto* stream = connection->stream();
    if (stream == nullptr) {
        return PortStatus::error(failure, "候选传输不提供字节流面", false,
                                 PortFailureCategory::Transport);
    }
    stream_out =
        std::shared_ptr<net_client::ISecureByteStream>(connection, stream);
    connection_out = std::move(connection);
    return PortStatus::success();
}

PortValue<std::unique_ptr<GatewaySession>> WireLoginTransport::connect_gateway(
    std::span<const net_client::EndpointCandidate> candidates,
    TimePoint deadline) {
    PortValue<std::unique_ptr<GatewaySession>> result;
    std::shared_ptr<net_client::ISecureConnection> connection;
    std::shared_ptr<net_client::ISecureByteStream> stream;
    result.status = connect_racing(Segment::Gateway, candidates, connection,
                                   stream, deadline);
    if (!result.status.ok) {
        return result;
    }
    result.value = std::make_unique<WireGatewaySession>(
        std::move(connection), std::move(stream));
    return result;
}

PortStatus WireLoginTransport::attach(GatewaySession& session,
                                      std::string_view identity_token,
                                      std::string_view admission_grant,
                                      TimePoint deadline) {
    auto* wire_session = dynamic_cast<WireGatewaySession*>(&session);
    if (wire_session == nullptr) {
        return PortStatus::error(ChainFailure::GatewayConnectFailed,
                                 "attach 收到不匹配的 Gateway Session");
    }
    auto& edge = wire_session->edge();
    common::EdgeAttach message;
    message.set_identity_token(std::string{identity_token});
    message.set_admission_grant(std::string{admission_grant});
    if (!edge.send_frame(common::encode(message, 0), deadline)) {
        return PortStatus::error(ChainFailure::AttachRejected,
                                 "attach 帧发送失败", false,
                                 PortFailureCategory::Transport);
    }
    for (;;) {
        const auto payload = edge.receive_frame(deadline);
        if (!payload.has_value()) {
            return PortStatus::error(ChainFailure::AttachRejected,
                                     "未在窗口内收到受理", false,
                                     PortFailureCategory::Timeout);
        }
        const auto message_id = common::edge_message_id(*payload);
        if (!message_id.has_value()) {
            return PortStatus::error(ChainFailure::AttachRejected, "坏帧");
        }
        if (*message_id == edge_v1::MESSAGE_ID_S2C_EDGE_ATTACH_ACCEPTED) {
            return PortStatus::success();
        }
        if (*message_id == edge_v1::MESSAGE_ID_S2C_ERROR) {
            const auto error = common::decode_edge_error(*payload);
            auto recovery = PortRecovery::Retry;
            std::chrono::seconds retry_after{0};
            if (error.has_value()) {
                const auto classified = classify_edge_error(*error);
                recovery = classified.recovery;
                retry_after = classified.retry_after;
            }
            return PortStatus::error(
                ChainFailure::AttachRejected,
                error.has_value() ? edge_error_detail(*error) : "attach 被拒",
                /*credential_expired=*/false,
                PortFailureCategory::Protocol,
                recovery,
                retry_after);
        }
    }
}

PortValue<HandoffResult> WireLoginTransport::await_handoff(
    GatewaySession& session,
    TimePoint deadline) {
    PortValue<HandoffResult> result;
    auto* wire_session = dynamic_cast<WireGatewaySession*>(&session);
    if (wire_session == nullptr) {
        result.status = PortStatus::error(ChainFailure::GatewayConnectFailed,
                                          "handoff 收到不匹配的 Gateway Session");
        return result;
    }
    auto& edge = wire_session->edge();
    for (;;) {
        const auto payload = edge.receive_frame(deadline);
        if (!payload.has_value()) {
            result.status = PortStatus::error(ChainFailure::HandoffTimeout,
                                              "未在窗口内收到交付", false,
                                              PortFailureCategory::Timeout);
            return result;
        }
        const auto message_id = common::edge_message_id(*payload);
        if (!message_id.has_value()) {
            result.status =
                PortStatus::error(ChainFailure::HandoffRejected, "坏帧");
            return result;
        }
        if (*message_id == edge_v1::MESSAGE_ID_S2C_ENTER_REALM_GRANTED) {
            const auto granted = common::decode_enter_realm_granted(*payload);
            if (!granted.has_value() || granted->enter_realm_ticket().empty()) {
                result.status =
                    PortStatus::error(ChainFailure::HandoffRejected,
                                      "交付缺票据");
                return result;
            }
            result.value.enter_realm_ticket = granted->enter_realm_ticket();
            result.value.realm_endpoints.reserve(
                static_cast<std::size_t>(granted->realm_endpoints_size()));
            for (const auto& endpoint : granted->realm_endpoints()) {
                result.value.realm_endpoints.push_back(
                    to_endpoint_candidate(endpoint));
            }
            result.status = PortStatus::success();
            return result;
        }
        if (*message_id == edge_v1::MESSAGE_ID_S2C_ERROR) {
            const auto error = common::decode_edge_error(*payload);
            auto recovery = PortRecovery::Retry;
            std::chrono::seconds retry_after{0};
            if (error.has_value()) {
                const auto classified = classify_edge_error(*error);
                recovery = classified.recovery;
                retry_after = classified.retry_after;
            }
            result.status = PortStatus::error(
                ChainFailure::HandoffRejected,
                error.has_value() ? edge_error_detail(*error) : "交付被拒",
                false,
                PortFailureCategory::Protocol,
                recovery,
                retry_after);
            return result;
        }
    }
}

PortValue<std::unique_ptr<RealmSession>> WireLoginTransport::connect_realm(
    std::span<const net_client::EndpointCandidate> candidates,
    TimePoint deadline) {
    PortValue<std::unique_ptr<RealmSession>> result;
    std::shared_ptr<net_client::ISecureConnection> connection;
    std::shared_ptr<net_client::ISecureByteStream> stream;
    result.status = connect_racing(Segment::Realm, candidates, connection,
                                   stream, deadline);
    if (!result.status.ok) {
        return result;
    }
    result.value = std::make_unique<WireRealmSession>(
        std::move(connection), std::move(stream));
    return result;
}

PortStatus WireLoginTransport::enter_realm(RealmSession& session,
                                           std::string_view enter_realm_ticket,
                                           TimePoint deadline) {
    auto* wire_session = dynamic_cast<WireRealmSession*>(&session);
    if (wire_session == nullptr) {
        return PortStatus::error(ChainFailure::RealmConnectFailed,
                                 "兑换收到不匹配的 Realm Session");
    }
    return redeemer_.redeem(wire_session->stream(), enter_realm_ticket,
                            deadline);
}

}
