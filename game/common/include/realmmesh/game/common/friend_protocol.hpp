#pragma once

#include "realmmesh/friends/v1/friends.pb.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace realm::game::common {

namespace friend_wire = ::realmmesh::protocol::friends::v1;
inline constexpr std::uint32_t friend_list_max = 256;
inline constexpr std::size_t friend_frame_max = 32768;

[[nodiscard]] bool friend_mutation_confirmed(friend_wire::Status status) noexcept;
[[nodiscard]] std::vector<std::byte> encode_friend_command(
    const friend_wire::FriendCommand& command, std::uint64_t correlation);
[[nodiscard]] std::optional<std::pair<std::uint64_t, friend_wire::FriendCommand>>
decode_friend_command(std::span<const std::byte> payload);
[[nodiscard]] std::vector<std::byte> encode_friend_command_result(
    const friend_wire::FriendCommandResult& result, std::uint64_t correlation);
[[nodiscard]] std::vector<std::byte> encode_friend_command_result(
    const friend_wire::FriendCommandResult& result, std::uint64_t correlation,
    friend_wire::Operation operation);
[[nodiscard]] std::optional<std::uint64_t> friend_command_result_id(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<friend_wire::FriendCommandResult>
decode_friend_command_result(
    std::span<const std::byte> payload, friend_wire::Operation operation);
[[nodiscard]] std::vector<std::byte> encode_friend_notice(
    const friend_wire::FriendNotice& notice);
[[nodiscard]] std::optional<friend_wire::FriendNotice> decode_friend_notice(
    std::span<const std::byte> payload);

}
