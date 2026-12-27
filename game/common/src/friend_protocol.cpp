#include "realmmesh/game/common/friend_protocol.hpp"

#include "envelope_codec.hpp"
#include "realmmesh/game/common/character_name_limits.hpp"

#include <set>
#include <stdexcept>

namespace realm::game::common {
namespace {

using namespace friend_wire;
using CharacterKey = std::pair<std::uint32_t, std::uint64_t>;

bool listing(Operation operation) {
    return operation == LIST_REQUESTS || operation == LIST_FRIENDS ||
           operation == LIST_BLOCKLIST;
}

bool mutation(Operation operation) {
    return operation == APPLY || operation == ACCEPT || operation == REJECT ||
           operation == REMOVE || operation == BLOCK || operation == UNBLOCK;
}

bool valid_character(const Character& character) {
    return character.realm_id() && character.character_id() &&
           character.unknown_fields().empty();
}

bool valid_command(const FriendCommand& command) {
    if (!command.unknown_fields().empty()) return false;
    if (listing(command.operation()) || command.operation() == WATCH_UPDATES)
        return !command.has_target() && command.mutation_id().empty() &&
               command.issued_at_ms() == 0;
    return mutation(command.operation()) && valid_character(command.target()) &&
           command.mutation_id().size() == 16 && command.issued_at_ms() > 0;
}

bool valid_result(const FriendCommandResult& result) {
    if (!result.unknown_fields().empty() || !Status_IsValid(result.status()) ||
        result.status() == STATUS_UNSPECIFIED ||
        (result.outcome_unknown() && friend_mutation_confirmed(result.status())) ||
        (result.status() != OK && !result.entries().empty()) ||
        static_cast<std::size_t>(result.entries_size()) > friend_list_max)
        return false;
    std::set<CharacterKey> seen;
    CharacterKey previous{};
    std::int64_t since{};
    for (const auto& entry : result.entries()) {
        const auto& character = entry.character();
        const CharacterKey key{character.realm_id(), character.character_id()};
        if (!entry.unknown_fields().empty() || !valid_character(character) ||
            !Presence_IsValid(entry.presence()) ||
            entry.name().empty() || entry.name().size() > max_character_name_bytes ||
            entry.name().find('\0') != std::string::npos ||
            (entry.expires_at_ms() && entry.expires_at_ms() <= entry.since_ms()) ||
            (!seen.empty() && (entry.since_ms() > since ||
                               (entry.since_ms() == since && key <= previous))) ||
            !seen.insert(key).second)
            return false;
        previous = key;
        since = entry.since_ms();
    }
    return true;
}

bool matches(const FriendCommandResult& result, Operation operation) {
    if ((!mutation(operation) && !listing(operation) && operation != WATCH_UPDATES) ||
        (!mutation(operation) && result.outcome_unknown()) ||
        (!listing(operation) && !result.entries().empty()))
        return false;
    for (const auto& entry : result.entries()) {
        if ((operation == LIST_REQUESTS) != (entry.expires_at_ms() != 0) ||
            (operation != LIST_FRIENDS && entry.presence() != PRESENCE_UNSPECIFIED))
            return false;
    }
    switch (result.status()) {
    case OK: return operation != APPLY && operation != ACCEPT;
    case REQUEST_PENDING:
    case ALREADY_FRIENDS: return operation == APPLY;
    case FRIEND_ADDED:
    case BLOCKED: return operation == APPLY || operation == ACCEPT;
    case REQUEST_NOT_FOUND: return operation == ACCEPT;
    case LIST_FULL: return operation == APPLY || operation == ACCEPT || operation == BLOCK;
    case CHARACTER_NOT_FOUND:
    case ID_CONFLICT:
    case EXPIRED: return mutation(operation);
    case BUSY:
    case UNAVAILABLE:
    case FORBIDDEN:
    case INVALID: return true;
    default: return false;
    }
}

bool valid_notice(const FriendNotice& notice) {
    return notice.unknown_fields().empty() && notice.pending_count() <= friend_list_max &&
           (notice.requests_changed() || notice.friends_changed());
}

std::optional<::realmmesh::protocol::common::v1::Envelope> parse(
    std::span<const std::byte> payload, MessageId expected) {
    if (payload.size() > friend_frame_max) return std::nullopt;
    auto envelope = detail::parse_envelope(payload);
    if (!envelope || !envelope->unknown_fields().empty() ||
        envelope->message_id() != static_cast<std::uint32_t>(expected) ||
        (expected == FRIEND_NOTICE) != (envelope->request_id() == 0))
        return std::nullopt;
    return envelope;
}

std::vector<std::byte> encode_result(const FriendCommandResult& result,
                                     std::uint64_t correlation,
                                     std::optional<Operation> operation) {
    if (!correlation) throw std::invalid_argument("missing friend command correlation");
    if (valid_result(result) && (!operation || matches(result, *operation))) {
        auto bytes = detail::encode_message(result, FRIEND_COMMAND_RESULT, correlation);
        if (bytes.size() <= friend_frame_max) return bytes;
    }
    FriendCommandResult unavailable;
    unavailable.set_status(UNAVAILABLE);
    unavailable.set_outcome_unknown(operation ? mutation(*operation) : result.outcome_unknown());
    return detail::encode_message(unavailable, FRIEND_COMMAND_RESULT, correlation);
}

}

bool friend_mutation_confirmed(friend_wire::Status status) noexcept {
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

std::vector<std::byte> encode_friend_command(
    const friend_wire::FriendCommand& command, std::uint64_t correlation) {
    if (!correlation || !valid_command(command))
        throw std::invalid_argument("invalid friend command");
    return detail::encode_message(command, friend_wire::FRIEND_COMMAND, correlation);
}

std::optional<std::pair<std::uint64_t, friend_wire::FriendCommand>>
decode_friend_command(std::span<const std::byte> payload) {
    const auto envelope = parse(payload, friend_wire::FRIEND_COMMAND);
    friend_wire::FriendCommand command;
    if (!envelope || !command.ParseFromString(envelope->payload()) || !valid_command(command))
        return std::nullopt;
    return std::pair{envelope->request_id(), std::move(command)};
}

std::vector<std::byte> encode_friend_command_result(
    const friend_wire::FriendCommandResult& result, std::uint64_t correlation) {
    return encode_result(result, correlation, std::nullopt);
}

std::vector<std::byte> encode_friend_command_result(
    const friend_wire::FriendCommandResult& result, std::uint64_t correlation,
    friend_wire::Operation operation) {
    return encode_result(result, correlation, operation);
}

std::optional<std::uint64_t> friend_command_result_id(std::span<const std::byte> payload) {
    const auto envelope = parse(payload, friend_wire::FRIEND_COMMAND_RESULT);
    if (!envelope) return std::nullopt;
    return envelope->request_id();
}

std::optional<friend_wire::FriendCommandResult> decode_friend_command_result(
    std::span<const std::byte> payload, friend_wire::Operation operation) {
    const auto envelope = parse(payload, friend_wire::FRIEND_COMMAND_RESULT);
    friend_wire::FriendCommandResult result;
    if (!envelope || !result.ParseFromString(envelope->payload()) ||
        !valid_result(result) || !matches(result, operation))
        return std::nullopt;
    return result;
}

std::vector<std::byte> encode_friend_notice(const friend_wire::FriendNotice& notice) {
    if (!valid_notice(notice)) throw std::invalid_argument("invalid friend notice");
    return detail::encode_message(notice, friend_wire::FRIEND_NOTICE, 0);
}

std::optional<friend_wire::FriendNotice> decode_friend_notice(std::span<const std::byte> payload) {
    const auto envelope = parse(payload, friend_wire::FRIEND_NOTICE);
    friend_wire::FriendNotice notice;
    if (!envelope || !notice.ParseFromString(envelope->payload()) || !valid_notice(notice))
        return std::nullopt;
    return notice;
}

}
