#pragma once

#include "realmmesh/edge/v1/edge.pb.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace realm::game::common {

using ServiceEndpoint = ::realmmesh::protocol::edge::v1::ServiceEndpoint;
using HeartbeatRequest = ::realmmesh::protocol::edge::v1::HeartbeatRequest;
using HeartbeatResponse = ::realmmesh::protocol::edge::v1::HeartbeatResponse;
using EdgeAttach = ::realmmesh::protocol::edge::v1::EdgeAttach;
using EdgeAttachAccepted = ::realmmesh::protocol::edge::v1::EdgeAttachAccepted;
using EnterRealmGranted = ::realmmesh::protocol::edge::v1::EnterRealmGranted;
using EnterRealm = ::realmmesh::protocol::edge::v1::EnterRealm;
using EnterRealmAccepted = ::realmmesh::protocol::edge::v1::EnterRealmAccepted;
using EdgeError = ::realmmesh::protocol::edge::v1::EdgeError;
using EdgeMessageId = ::realmmesh::protocol::edge::v1::MessageId;
using EdgeTransportProtocol =
    ::realmmesh::protocol::edge::v1::TransportProtocol;

inline constexpr std::uint32_t kEdgeProtocolVersion = 1;

inline constexpr int edge_error_invalid_credentials = 1001;
inline constexpr int edge_error_attach_out_of_budget = 1004;
inline constexpr int edge_error_admission_in_progress = 1005;
inline constexpr int edge_error_admission_unavailable = 1006;
inline constexpr int edge_error_not_eligible = 1007;
inline constexpr int edge_error_player_data_unavailable = 1008;
inline constexpr int edge_error_throttled = 429;
inline constexpr int edge_error_not_authenticated = 2002;
inline constexpr int edge_error_invalid_enter_realm_ticket = 3002;
inline constexpr int edge_error_phase_mismatch = 3003;
inline constexpr int edge_error_invalid_character_name = 3004;
inline constexpr int edge_error_character_name_taken = 3005;
inline constexpr int edge_error_character_limit_reached = 3006;
inline constexpr int edge_error_character_not_owned = 3007;
inline constexpr int edge_error_max_level = 3008;
inline constexpr int edge_error_invalid_training_seq = 3009;
inline constexpr int edge_error_realm_data_unavailable = 3010;
/// 远征信件动作、交互位置或当前任务阶段不满足要求。
inline constexpr int edge_error_expedition_letter_unavailable = 3011;
/// 未指定佩戴状态，或角色没有可佩戴的训练徽记。
inline constexpr int edge_error_equipment_unavailable = 3012;
/// 组队指令、对方角色或当前组队关系不满足要求。
inline constexpr int edge_error_party_unavailable = 3013;
/// 兑换位置、徽记余额或营地补给包的目标数量不符合要求。
inline constexpr int edge_error_camp_supply_unavailable = 3014;

[[nodiscard]] inline std::span<const std::byte> protobuf_bytes(
    std::string_view value) noexcept {
    return {
        reinterpret_cast<const std::byte*>(value.data()),
        value.size(),
    };
}

[[nodiscard]] std::optional<EdgeMessageId> edge_message_id(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<std::uint64_t> edge_request_id(
    std::span<const std::byte> payload);

[[nodiscard]] std::vector<std::byte> encode(
    const HeartbeatRequest& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const HeartbeatResponse& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const EdgeAttach& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const EdgeAttachAccepted& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const EnterRealmGranted& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const EnterRealm& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const EnterRealmAccepted& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const EdgeError& message, std::uint64_t request_id = 0);

[[nodiscard]] std::optional<HeartbeatRequest> decode_heartbeat_request(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<HeartbeatResponse> decode_heartbeat_response(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<EdgeAttach> decode_edge_attach(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<EdgeAttachAccepted> decode_edge_attach_accepted(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<EnterRealmGranted> decode_enter_realm_granted(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<EnterRealm> decode_enter_realm(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<EnterRealmAccepted> decode_enter_realm_accepted(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<EdgeError> decode_edge_error(
    std::span<const std::byte> payload);

}
