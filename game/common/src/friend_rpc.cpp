#include "realmmesh/game/common/friend_rpc.hpp"
#include "envelope_codec.hpp"
#include "realmmesh/network/client/edge_client_connection.hpp"

#include <algorithm>

namespace realm::game::common {
namespace {
template <class Message>
std::optional<std::pair<std::uint64_t, Message>> decode(
    std::span<const std::byte> bytes, friend_wire::MessageId expected) {
    if (bytes.size() > friend_frame_max) return std::nullopt;
    const auto envelope = detail::parse_envelope(bytes);
    if (!envelope || !envelope->request_id() ||
        envelope->message_id() != static_cast<std::uint32_t>(expected))
        return std::nullopt;
    Message message;
    if (!message.ParseFromString(envelope->payload())) return std::nullopt;
    return std::pair{envelope->request_id(), std::move(message)};
}
}

std::optional<std::pair<std::uint64_t, friend_wire::FriendRequest>>
decode_friend_request(std::span<const std::byte> payload) {
    return decode<friend_wire::FriendRequest>(
        payload, friend_wire::FRIEND_REQUEST);
}

std::vector<std::byte> encode_friend_reply(
    const friend_wire::FriendReply& reply, std::uint64_t correlation) {
    return detail::encode_message(
        reply, friend_wire::FRIEND_REPLY, correlation);
}

friend_wire::FriendReply friend_result(friend_wire::Status status) {
    friend_wire::FriendReply reply;
    reply.set_status(status);
    return reply;
}

friend_wire::FriendReply call_friend(
    std::string_view host,
    std::uint16_t port,
    const network::client::TlsClientOptions& tls,
    friend_wire::FriendRequest request,
    std::chrono::steady_clock::time_point deadline) {
    using namespace std::chrono;
    const auto now = steady_clock::now();
    deadline = std::min(deadline, now + friend_call_timeout);
    if (deadline <= now) return friend_result(friend_wire::UNAVAILABLE);
    if (!tls.verify_peer || tls.server_identity.empty() ||
        tls.ca_file.empty() || tls.certificate_chain_file.empty() ||
        tls.private_key_file.empty())
        return friend_result(friend_wire::INVALID);
    request.set_deadline_ms(
        duration_cast<milliseconds>(
            system_clock::now().time_since_epoch() + (deadline - now))
            .count());
    auto options = tls;
    options.alpn = friend_alpn;
    const auto payload =
        detail::encode_message(request, friend_wire::FRIEND_REQUEST, 1);
    if (payload.size() > friend_frame_max)
        return friend_result(friend_wire::INVALID);
    auto dial = network::client::EdgeClientConnection::dial(
        host, port, options, deadline);
    if (!dial.ok()) return friend_result(friend_wire::UNAVAILABLE);
    network::client::EdgeClientConnection connection(
        std::move(dial.stream), friend_frame_max);
    if (connection.send_frame(payload, deadline)) {
        if (const auto bytes = connection.receive_frame(deadline)) {
            auto result = decode<friend_wire::FriendReply>(
                *bytes, friend_wire::FRIEND_REPLY);
            if (result && result->first == 1 &&
                result->second.status() != friend_wire::STATUS_UNSPECIFIED &&
                friend_wire::Status_IsValid(result->second.status()))
                return std::move(result->second);
        }
    }
    return friend_result(friend_wire::UNAVAILABLE);
}
}
