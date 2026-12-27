#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>
#include "realmmesh/game/common/friend_protocol.hpp"

namespace realm::network::client {
struct TlsClientOptions;
}

namespace realm::game::common {
inline constexpr auto friend_alpn = "realmmesh-friend/1";
inline constexpr auto friend_call_timeout = std::chrono::seconds{5};
inline constexpr int friend_presence_batch = 32;
inline constexpr std::size_t friend_presence_id_size = 16;
inline constexpr std::size_t friend_stamp_size = 16;
inline constexpr auto friend_presence_lease = std::chrono::seconds{10};
inline constexpr auto friend_presence_refresh = std::chrono::seconds{2};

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
