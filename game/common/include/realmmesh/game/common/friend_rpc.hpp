#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>
#include "realmmesh/friends/v1/friends.pb.h"

namespace realm::network::client {
struct TlsClientOptions;
}

namespace realm::game::common {
namespace friend_wire = ::realmmesh::protocol::friends::v1;
inline constexpr auto friend_alpn = "realmmesh-friend/1";
inline constexpr std::uint32_t friend_list_max = 256;
inline constexpr std::size_t friend_frame_max = 32768;
inline constexpr auto friend_call_timeout = std::chrono::seconds{5};

[[nodiscard]] std::optional<
    std::pair<std::uint64_t, friend_wire::FriendRequest>>
decode_friend_request(std::span<const std::byte> payload);
[[nodiscard]] std::vector<std::byte> encode_friend_reply(
    const friend_wire::FriendReply& reply, std::uint64_t correlation);
[[nodiscard]] friend_wire::FriendReply friend_result(
    friend_wire::Status status);
[[nodiscard]] friend_wire::FriendReply call_friend(
    std::string_view host,
    std::uint16_t port,
    const network::client::TlsClientOptions& tls,
    friend_wire::FriendRequest request,
    std::chrono::steady_clock::time_point deadline);
}
