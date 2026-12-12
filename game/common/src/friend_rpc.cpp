#include "realmmesh/game/common/friend_rpc.hpp"
#include "envelope_codec.hpp"
#include "realmmesh/cluster/service_resolver.hpp"
#include "realmmesh/game/common/friend_client.hpp"
#include "realmmesh/network/client/edge_client_connection.hpp"

#include <arpa/inet.h>
#include <algorithm>
#include <stdexcept>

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
    auto bytes = detail::encode_message(
        reply, friend_wire::FRIEND_REPLY, correlation);
    if (bytes.size() > friend_frame_max)
        return detail::encode_message(
            friend_result(friend_wire::UNAVAILABLE),
            friend_wire::FRIEND_REPLY, correlation);
    return bytes;
}

friend_wire::FriendReply friend_result(friend_wire::Status status) {
    friend_wire::FriendReply reply;
    reply.set_status(status);
    return reply;
}

namespace {
struct Exchange {
    friend_wire::FriendReply reply;
    FriendCallState state{FriendCallState::Replied};
    bool dispatched{false};
};

using Clock = std::chrono::steady_clock;

bool expired(Clock::time_point deadline) {
    return deadline < Clock::now() + std::chrono::milliseconds(1);
}

Exchange unavailable(Clock::time_point deadline, bool dispatched = false) {
    return {
        friend_result(friend_wire::UNAVAILABLE),
        expired(deadline) ? FriendCallState::TimedOut
                          : FriendCallState::Unavailable,
        dispatched};
}

bool usable(const network::TransportEndpoint& endpoint) {
    in_addr address{};
    return endpoint.name == "friend_internal" && endpoint.port != 0 &&
           endpoint.address.find('\0') == std::string::npos &&
           ::inet_pton(AF_INET, endpoint.address.c_str(), &address) == 1;
}

bool resolves_mutation(friend_wire::Status status) {
    switch (status) {
    case friend_wire::OK:
    case friend_wire::REQUEST_PENDING:
    case friend_wire::FRIEND_ADDED:
    case friend_wire::ALREADY_FRIENDS:
    case friend_wire::CHARACTER_NOT_FOUND:
    case friend_wire::REQUEST_NOT_FOUND:
    case friend_wire::LIST_FULL:
    case friend_wire::BLOCKED:
        return true;
    default:
        return false;
    }
}

bool has_service_identity(const network::client::TlsClientOptions& tls) {
    const auto& name = tls.server_identity;
    return tls.verify_peer && !name.empty() && !name.starts_with('.') &&
           name.find('*') == std::string::npos &&
           name.find('\0') == std::string::npos && !tls.ca_file.empty() &&
           !tls.certificate_chain_file.empty() && !tls.private_key_file.empty();
}

Exchange rejected(friend_wire::Status status = friend_wire::UNAVAILABLE) {
    return {friend_result(status), FriendCallState::IdentityRejected};
}

Exchange decode_reply(
    std::span<const std::byte> bytes, Clock::time_point deadline) {
    auto result =
        decode<friend_wire::FriendReply>(bytes, friend_wire::FRIEND_REPLY);
    if (Clock::now() >= deadline || !result || result->first != 1 ||
        result->second.status() == friend_wire::STATUS_UNSPECIFIED ||
        !friend_wire::Status_IsValid(result->second.status()))
        return unavailable(deadline, true);
    auto state = FriendCallState::Replied;
    if (result->second.status() == friend_wire::UNAVAILABLE)
        state = FriendCallState::Unavailable;
    if (result->second.status() == friend_wire::BUSY)
        state = FriendCallState::Busy;
    return {std::move(result->second), state, true};
}

Exchange exchange(
    std::string_view host,
    std::uint16_t port,
    const network::client::TlsClientOptions& tls,
    friend_wire::FriendRequest request,
    std::chrono::steady_clock::time_point deadline,
    std::stop_token stop = {}) {
    using namespace std::chrono;
    const auto now = steady_clock::now();
    deadline = std::min(deadline, now + friend_call_timeout);
    if (expired(deadline)) return unavailable(deadline);
    if (!has_service_identity(tls)) return rejected(friend_wire::INVALID);
    request.set_deadline_ms(
        duration_cast<milliseconds>(
            system_clock::now().time_since_epoch() + (deadline - now))
            .count());
    auto options = tls;
    options.alpn = friend_alpn;
    if (stop.stop_possible()) options.io_stop = stop;
    const auto payload =
        detail::encode_message(request, friend_wire::FRIEND_REQUEST, 1);
    if (payload.size() > friend_frame_max)
        return {friend_result(friend_wire::INVALID)};
    auto dial = network::client::TlsClientStream::dial(
        host, port, options, deadline, stop);
    if (!dial.ok()) {
        if (dial.verify_result != 0 || dial.peer_rejected ||
            dial.failure == network::client::TlsDialFailure::SslSetup)
            return rejected();
        return unavailable(deadline);
    }
    if (dial.stream->negotiated_alpn() != friend_alpn) return rejected();
    if (stop.stop_requested() || expired(deadline))
        return unavailable(deadline);
    network::client::EdgeClientConnection connection(
        dial.stream, friend_frame_max);
    if (connection.send_frame(payload, deadline)) {
        if (const auto bytes = connection.receive_frame(deadline))
            return decode_reply(*bytes, deadline);
    }
    if (dial.stream->peer_rejected()) return rejected();
    return unavailable(deadline, true);
}

void record_attempt(FriendCallResult& result, Exchange attempt, bool mutation) {
    ++result.attempts;
    result.reply = std::move(attempt.reply);
    result.state = attempt.state;
    if (!mutation || !attempt.dispatched) return;
    if (result.reply.status() == friend_wire::UNAVAILABLE)
        result.outcome_unknown = true;
    else if (resolves_mutation(result.reply.status()))
        result.outcome_unknown = false;
}

bool retryable(FriendCallState state) {
    return state == FriendCallState::Busy ||
           state == FriendCallState::Unavailable ||
           state == FriendCallState::TimedOut;
}
}

friend_wire::FriendReply call_friend(
    std::string_view host,
    std::uint16_t port,
    const network::client::TlsClientOptions& tls,
    friend_wire::FriendRequest request,
    std::chrono::steady_clock::time_point deadline) {
    return exchange(host, port, tls, std::move(request), deadline).reply;
}

FriendClient::FriendClient(
    cluster::IServiceRegistry& registry, FriendClientOptions options)
    : options_(std::move(options)) {
    if (options_.max_in_flight == 0 || options_.max_in_flight > 64)
        throw std::invalid_argument("invalid friend client capacity");
    resolver_ = std::make_unique<cluster::ServiceResolver>(
        registry, "friend", network::TransportProtocol::TlsTcp);
}

FriendClient::~FriendClient() { stop(); }

void FriendClient::stop() {
    stopping_.request_stop();
    std::unique_lock lock(mutex_);
    drained_.wait(lock, [this] {
        return active_ == 0;
    });
    resolver_.reset();
}

FriendCallResult FriendClient::call(
    const friend_wire::FriendRequest& request,
    std::chrono::steady_clock::time_point deadline) {
    deadline = std::min(deadline, Clock::now() + friend_call_timeout);
    FriendCallResult result{friend_result(friend_wire::UNAVAILABLE), {}, 0};
    if (expired(deadline)) {
        result.state = FriendCallState::TimedOut;
        return result;
    }
    std::size_t sequence;
    {
        const std::scoped_lock lock(mutex_);
        if (stopping_.stop_requested()) {
            result.state = FriendCallState::Stopped;
            return result;
        }
        if (active_ >= options_.max_in_flight)
            return {
                friend_result(friend_wire::BUSY), {}, 0, FriendCallState::Busy};
        ++active_;
        sequence = next_++;
    }
    struct Slot {
        FriendClient& client;
        ~Slot() {
            const std::scoped_lock lock(client.mutex_);
            if (--client.active_ == 0) client.drained_.notify_all();
        }
    } slot{*this};
    return try_instances(request, deadline, sequence);
}

FriendCallResult FriendClient::try_instances(
    const friend_wire::FriendRequest& request,
    std::chrono::steady_clock::time_point deadline,
    std::size_t sequence) {
    FriendCallResult result{friend_result(friend_wire::UNAVAILABLE), {}, 0};
    const auto snapshot = resolver_->endpoints();
    if (!snapshot) {
        result.state = FriendCallState::Unavailable;
        return result;
    }
    struct Candidate {
        const std::string& id;
        const network::TransportEndpoint& endpoint;
    };
    std::vector<Candidate> candidates;
    for (const auto& [id, endpoint] : *snapshot)
        if (options_.server_identities.contains(id) && usable(endpoint))
            candidates.push_back({id, endpoint});
    if (candidates.empty()) return result;
    const auto start = sequence % candidates.size();
    const auto limit = std::min<std::size_t>(3, candidates.size());
    network::client::TlsClientOptions tls;
    tls.ca_file = options_.ca_file;
    tls.certificate_chain_file = options_.certificate_chain_file;
    tls.private_key_file = options_.private_key_file;
    for (std::size_t i = 0; i < limit; ++i) {
        if (stopping_.stop_requested()) {
            result.state = FriendCallState::Stopped;
            break;
        }
        const auto now = Clock::now();
        if (expired(deadline)) {
            result.state = FriendCallState::TimedOut;
            break;
        }
        const auto remaining = static_cast<Clock::rep>(limit - i);
        const auto attempt_deadline = now + (deadline - now) / remaining;
        const auto& [id, endpoint] =
            candidates[(start + i) % candidates.size()];
        tls.server_identity = options_.server_identities.at(id);
        result.instance_id = id;
        auto attempt = exchange(
            endpoint.address,
            endpoint.port,
            tls,
            request,
            attempt_deadline,
            stopping_.get_token());
        record_attempt(
            result, std::move(attempt), !request.mutation_id().empty());
        if (!retryable(result.state)) break;
        if (stopping_.stop_requested()) {
            result.state = FriendCallState::Stopped;
            break;
        }
    }
    return result;
}
}
