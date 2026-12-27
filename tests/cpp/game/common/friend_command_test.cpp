#include "realmmesh/game/common/friend_protocol.hpp"

#include "realmmesh/common/v1/envelope.pb.h"
#include "realmmesh/game/common/friend_rpc.hpp"

#include <gtest/gtest.h>
#include <array>
#include <stdexcept>
#include <string>

namespace realm::game::common {
namespace {

using namespace friend_wire;

template <typename Message>
std::vector<std::byte> frame(
    const Message& message, MessageId type, std::uint64_t id = 9, std::uint32_t version = 1) {
    ::realmmesh::protocol::common::v1::Envelope envelope;
    envelope.set_protocol_version(version);
    envelope.set_message_id(type);
    envelope.set_request_id(id);
    envelope.set_payload(message.SerializeAsString());
    const auto bytes = envelope.SerializeAsString();
    const auto view = std::as_bytes(std::span(bytes));
    return {view.begin(), view.end()};
}

FriendCommand mutation(Operation operation) {
    FriendCommand command;
    command.set_operation(operation);
    command.mutable_target()->set_realm_id(UINT32_MAX);
    command.mutable_target()->set_character_id(UINT64_MAX);
    command.set_mutation_id(std::string("id\0", 3) + std::string(13, 'x'));
    command.set_issued_at_ms(123456);
    return command;
}

TEST(FriendCommandTest, MutationsKeepTheirOriginalIdentityAcrossNewCorrelations) {
    for (const auto operation : {APPLY, ACCEPT, REJECT, REMOVE, BLOCK, UNBLOCK}) {
        const auto command = mutation(operation);
        for (const std::uint64_t id : std::array<std::uint64_t, 2>{1, UINT64_MAX}) {
            const auto encoded = encode_friend_command(command, id);
            EXPECT_EQ(encoded, frame(command, FRIEND_COMMAND, id));
            EXPECT_FALSE(decode_friend_request(encoded));
            const auto decoded = decode_friend_command(encoded);
            ASSERT_TRUE(decoded);
            EXPECT_EQ(decoded->first, id);
            EXPECT_EQ(decoded->second.SerializeAsString(), command.SerializeAsString());
        }
    }
}

TEST(FriendCommandTest, PrivateQueriesCannotSpecifyTargetOrMutation) {
    for (const auto operation : {LIST_FRIENDS, LIST_REQUESTS, LIST_BLOCKLIST, WATCH_UPDATES}) {
        FriendCommand query;
        query.set_operation(operation);
        const auto decoded = decode_friend_command(encode_friend_command(query, 1));
        ASSERT_TRUE(decoded);
        EXPECT_EQ(decoded->second.operation(), operation);
        query.mutable_target()->set_character_id(1);
        EXPECT_FALSE(decode_friend_command(frame(query, FRIEND_COMMAND)));
        query.clear_target();
        query.set_issued_at_ms(1);
        EXPECT_FALSE(decode_friend_command(frame(query, FRIEND_COMMAND)));
        query.clear_issued_at_ms();
        query.set_mutation_id(std::string(16, 'x'));
        EXPECT_FALSE(decode_friend_command(frame(query, FRIEND_COMMAND)));
        EXPECT_THROW(static_cast<void>(encode_friend_command(query, 1)), std::invalid_argument);
    }
}

TEST(FriendCommandTest, PresenceSyncIsRestrictedToTheInternalService) {
    FriendCommand command;
    command.set_operation(SYNC_PRESENCE);
    EXPECT_FALSE(decode_friend_command(frame(command, FRIEND_COMMAND)));
    command = mutation(SYNC_PRESENCE);
    EXPECT_FALSE(decode_friend_command(frame(command, FRIEND_COMMAND)));
    EXPECT_THROW(static_cast<void>(encode_friend_command(command, 9)), std::invalid_argument);
    FriendRequest request;
    request.set_operation(WATCH_UPDATES);
    request.add_presence_updates()->set_session_id("hidden");
    EXPECT_FALSE(decode_friend_command(frame(request, FRIEND_COMMAND)));
    FriendCommandResult result;
    result.set_status(OK);
    EXPECT_FALSE(decode_friend_command_result(frame(result, FRIEND_COMMAND_RESULT), SYNC_PRESENCE));
}

TEST(FriendCommandTest, WatchAcknowledgesWithoutEntriesOrAnUnknownMutation) {
    FriendCommandResult result;
    const auto decode = [&] {
        return decode_friend_command_result(frame(result, FRIEND_COMMAND_RESULT), WATCH_UPDATES);
    };
    for (const auto status : {OK, BUSY, UNAVAILABLE, FORBIDDEN, INVALID}) {
        result.set_status(status);
        ASSERT_TRUE(decode()) << status;
    }
    for (const auto status : {REQUEST_PENDING, FRIEND_ADDED, BLOCKED, ID_CONFLICT, EXPIRED}) {
        result.set_status(status);
        EXPECT_FALSE(decode()) << status;
    }
    result.set_status(UNAVAILABLE);
    result.set_outcome_unknown(true);
    EXPECT_FALSE(decode());
    result.set_outcome_unknown(false);
    result.set_status(OK);
    auto& entry = *result.add_entries();
    entry.mutable_character()->set_realm_id(2);
    entry.mutable_character()->set_character_id(8);
    entry.set_name("青石");
    EXPECT_FALSE(decode());
    const auto fallback = decode_friend_command_result(
        encode_friend_command_result(result, 3, WATCH_UPDATES), WATCH_UPDATES);
    ASSERT_TRUE(fallback);
    EXPECT_EQ(fallback->status(), UNAVAILABLE);
    EXPECT_TRUE(fallback->entries().empty());
    EXPECT_FALSE(fallback->outcome_unknown());
}

TEST(FriendCommandTest, PresenceOnlyTravelsWithFriendListsAndAllowsOlderEntries) {
    FriendCommandResult result;
    result.set_status(OK);
    auto& entry = *result.add_entries();
    entry.mutable_character()->set_realm_id(2);
    entry.mutable_character()->set_character_id(8);
    entry.set_name("青石");
    entry.set_since_ms(1000);
    for (const auto presence : {PRESENCE_UNSPECIFIED, ONLINE, OFFLINE}) {
        entry.set_presence(presence);
        const auto encoded = encode_friend_command_result(result, 42, LIST_FRIENDS);
        const auto decoded = decode_friend_command_result(encoded, LIST_FRIENDS);
        ASSERT_TRUE(decoded);
        ASSERT_EQ(decoded->entries_size(), 1);
        EXPECT_EQ(decoded->entries(0).presence(), presence);
    }
    for (const auto operation : {LIST_REQUESTS, LIST_BLOCKLIST}) {
        entry.set_expires_at_ms(operation == LIST_REQUESTS ? 2000 : 0);
        entry.clear_presence();
        ASSERT_TRUE(decode_friend_command_result(frame(result, FRIEND_COMMAND_RESULT), operation));
        for (const auto presence : {ONLINE, OFFLINE}) {
            entry.set_presence(presence);
            EXPECT_FALSE(decode_friend_command_result(frame(result, FRIEND_COMMAND_RESULT), operation));
            const auto encoded = encode_friend_command_result(result, 42, operation);
            const auto unavailable = decode_friend_command_result(encoded, operation);
            ASSERT_TRUE(unavailable);
            EXPECT_EQ(unavailable->status(), UNAVAILABLE);
            EXPECT_TRUE(unavailable->entries().empty());
        }
    }
    entry.set_presence(static_cast<Presence>(99));
    EXPECT_FALSE(decode_friend_command_result(frame(result, FRIEND_COMMAND_RESULT), LIST_FRIENDS));
    const auto invalid = decode_friend_command_result(
        encode_friend_command_result(result, 42, LIST_FRIENDS), LIST_FRIENDS);
    ASSERT_TRUE(invalid);
    EXPECT_EQ(invalid->status(), UNAVAILABLE);
    EXPECT_TRUE(invalid->entries().empty());
}

TEST(FriendCommandTest, FriendNoticesHaveNoCorrelationAndOnlyCarryChanges) {
    FriendNotice notice;
    EXPECT_FALSE(decode_friend_notice(frame(notice, FRIEND_NOTICE, 0)));
    EXPECT_THROW(static_cast<void>(encode_friend_notice(notice)), std::invalid_argument);
    notice.set_requests_changed(true);
    const auto empty = encode_friend_notice(notice);
    EXPECT_EQ(empty, frame(notice, FRIEND_NOTICE, 0));
    const auto cleared = decode_friend_notice(empty);
    ASSERT_TRUE(cleared);
    EXPECT_EQ(cleared->pending_count(), 0u);
    EXPECT_TRUE(cleared->requests_changed());
    EXPECT_FALSE(cleared->friends_changed());
    notice.set_pending_count(friend_list_max);
    notice.set_friends_changed(true);
    const auto maximum = encode_friend_notice(notice);
    const auto decoded = decode_friend_notice(maximum);
    ASSERT_TRUE(decoded);
    EXPECT_EQ(decoded->SerializeAsString(), notice.SerializeAsString());
    EXPECT_FALSE(decode_friend_command(maximum));
    EXPECT_FALSE(friend_command_result_id(maximum));
    EXPECT_FALSE(decode_friend_command_result(maximum, WATCH_UPDATES));
    EXPECT_FALSE(decode_friend_notice(frame(notice, FRIEND_COMMAND_RESULT, 0)));
    EXPECT_FALSE(decode_friend_notice(frame(notice, FRIEND_NOTICE, 1)));
    EXPECT_FALSE(decode_friend_notice(frame(notice, FRIEND_NOTICE, 0, 2)));
    auto truncated = maximum;
    truncated.pop_back();
    EXPECT_FALSE(decode_friend_notice(truncated));
    notice.set_pending_count(friend_list_max + 1);
    EXPECT_THROW(static_cast<void>(encode_friend_notice(notice)), std::invalid_argument);
    EXPECT_FALSE(decode_friend_notice(frame(notice, FRIEND_NOTICE, 0)));
}

TEST(FriendCommandTest, FriendNoticesRejectUnknownFieldsAndOversizedValidPayloads) {
    FriendNotice notice;
    notice.set_friends_changed(true);
    notice.mutable_unknown_fields()->assign("\x20\x01");
    EXPECT_THROW(static_cast<void>(encode_friend_notice(notice)), std::invalid_argument);
    EXPECT_FALSE(decode_friend_notice(frame(notice, FRIEND_NOTICE, 0)));
    ::realmmesh::protocol::common::v1::Envelope envelope;
    envelope.set_message_id(FRIEND_NOTICE);
    envelope.set_protocol_version(1);
    for (std::size_t size = 0; size < friend_frame_max; size += 2)
        envelope.mutable_payload()->append("\x18\x01");
    const auto bytes = envelope.SerializeAsString();
    ASSERT_TRUE(notice.ParseFromString(envelope.payload()));
    ASSERT_TRUE(notice.friends_changed());
    EXPECT_FALSE(decode_friend_notice(std::as_bytes(std::span(bytes))));
}

TEST(FriendCommandTest, RejectsInternalIdentityAndDeadlineEvenUnderPlayerMessageId) {
    FriendRequest request;
    request.set_operation(LIST_FRIENDS);
    EXPECT_FALSE(decode_friend_command(frame(request, FRIEND_REQUEST)));
    request.set_account_id(5);
    EXPECT_FALSE(decode_friend_command(frame(request, FRIEND_COMMAND)));
    request.clear_account_id();
    request.mutable_actor()->set_character_id(10);
    EXPECT_FALSE(decode_friend_command(frame(request, FRIEND_COMMAND)));
    request.clear_actor();
    request.set_deadline_ms(3000);
    EXPECT_FALSE(decode_friend_command(frame(request, FRIEND_COMMAND)));
    auto command = mutation(APPLY);
    command.mutable_target()->mutable_unknown_fields()->assign("\x18\x01");
    EXPECT_FALSE(decode_friend_command(frame(command, FRIEND_COMMAND)));
}

TEST(FriendCommandTest, RejectsInvalidOperationsBindingsVersionsAndPayloads) {
    auto command = mutation(BLOCK);
    EXPECT_FALSE(decode_friend_command(frame(command, FRIEND_COMMAND, 0)));
    EXPECT_FALSE(decode_friend_command(frame(command, FRIEND_COMMAND, 1, 2)));
    EXPECT_THROW(static_cast<void>(encode_friend_command(command, 0)), std::invalid_argument);
    command.set_operation(OPERATION_UNSPECIFIED);
    EXPECT_FALSE(decode_friend_command(frame(command, FRIEND_COMMAND)));
    command.set_operation(static_cast<Operation>(99));
    EXPECT_FALSE(decode_friend_command(frame(command, FRIEND_COMMAND)));
    command.set_operation(ACCEPT);
    command.mutable_target()->set_realm_id(0);
    EXPECT_FALSE(decode_friend_command(frame(command, FRIEND_COMMAND)));
    command.mutable_target()->set_realm_id(1);
    command.mutable_target()->set_character_id(0);
    EXPECT_FALSE(decode_friend_command(frame(command, FRIEND_COMMAND)));
    command.mutable_target()->set_character_id(9);
    command.clear_issued_at_ms();
    EXPECT_FALSE(decode_friend_command(frame(command, FRIEND_COMMAND)));
    command.set_issued_at_ms(1);
    for (const auto count : {0U, 15U, 17U, 32768U}) {
        command.set_mutation_id(std::string(count, 'y'));
        EXPECT_FALSE(decode_friend_command(frame(command, FRIEND_COMMAND)));
    }
}

TEST(FriendCommandTest, RepliesRequireMatchingOperationAndNonzeroCorrelation) {
    FriendCommandResult result;
    result.set_status(FRIEND_ADDED);
    const auto encoded = encode_friend_command_result(result, UINT64_MAX);
    EXPECT_EQ(encoded, frame(result, FRIEND_COMMAND_RESULT, UINT64_MAX));
    EXPECT_EQ(friend_command_result_id(encoded), UINT64_MAX);
    EXPECT_FALSE(decode_friend_command(encoded));
    EXPECT_TRUE(decode_friend_command_result(encoded, APPLY));
    EXPECT_TRUE(decode_friend_command_result(encoded, ACCEPT));
    EXPECT_FALSE(decode_friend_command_result(encoded, LIST_FRIENDS));
    EXPECT_FALSE(decode_friend_command_result(encoded, BLOCK));
    EXPECT_FALSE(decode_friend_command_result(frame(result, FRIEND_REPLY), APPLY));
    EXPECT_FALSE(decode_friend_command_result(frame(result, FRIEND_COMMAND_RESULT, 0), APPLY));
    EXPECT_FALSE(decode_friend_command_result(frame(result, FRIEND_COMMAND_RESULT, 1, 2), APPLY));
    EXPECT_THROW(static_cast<void>(encode_friend_command_result(result, 0)), std::invalid_argument);
    result.set_status(static_cast<Status>(100));
    EXPECT_FALSE(decode_friend_command_result(frame(result, FRIEND_COMMAND_RESULT), APPLY));
}

TEST(FriendCommandTest, ASecondFailureCannotConfirmAnEarlierMutation) {
    FriendCommandResult result;
    result.set_outcome_unknown(true);
    for (const auto status : {BUSY, UNAVAILABLE, FORBIDDEN, EXPIRED, INVALID, ID_CONFLICT}) {
        result.set_status(status);
        const auto encoded = encode_friend_command_result(result, 5);
        const auto decoded = decode_friend_command_result(encoded, APPLY);
        ASSERT_TRUE(decoded);
        EXPECT_EQ(decoded->status(), status);
        EXPECT_TRUE(decoded->outcome_unknown());
        EXPECT_FALSE(decode_friend_command_result(encoded, LIST_REQUESTS));
    }
    for (const auto status : {REQUEST_PENDING, ALREADY_FRIENDS, FRIEND_ADDED, BLOCKED,
                              CHARACTER_NOT_FOUND, LIST_FULL}) {
        result.set_status(status);
        EXPECT_FALSE(decode_friend_command_result(frame(result, FRIEND_COMMAND_RESULT), APPLY));
    }
}

TEST(FriendCommandTest, InvalidEntriesNeverProduceAPartialList) {
    FriendCommandResult result;
    result.set_status(OK);
    auto& first = *result.add_entries();
    first.mutable_character()->set_realm_id(1);
    first.mutable_character()->set_character_id(7);
    first.set_since_ms(100);
    first.set_name("青石");
    const auto decoded = [&] {
        return decode_friend_command_result(frame(result, FRIEND_COMMAND_RESULT), LIST_FRIENDS);
    };
    ASSERT_TRUE(decoded());
    EXPECT_FALSE(decode_friend_command_result(frame(result, FRIEND_COMMAND_RESULT), LIST_REQUESTS));
    EXPECT_FALSE(decode_friend_command_result(frame(result, FRIEND_COMMAND_RESULT), REMOVE));
    result.set_status(UNAVAILABLE);
    EXPECT_FALSE(decoded());
    result.set_status(OK);
    auto& next = *result.add_entries();
    next = first;
    next.set_since_ms(90);
    EXPECT_FALSE(decoded());
    next.mutable_character()->set_character_id(8);
    next.set_since_ms(101);
    EXPECT_FALSE(decoded());
    next.set_since_ms(100);
    ASSERT_TRUE(decoded());
    next.set_name(std::string("ab\0c", 4));
    EXPECT_FALSE(decoded());
    next.set_name(std::string(65, 'a'));
    EXPECT_FALSE(decoded());
    const auto fallback = decode_friend_command_result(encode_friend_command_result(result, 5), LIST_FRIENDS);
    ASSERT_TRUE(fallback);
    EXPECT_EQ(fallback->status(), UNAVAILABLE);
    EXPECT_TRUE(fallback->entries().empty());
}

TEST(FriendCommandTest, CompleteRequestQueueFitsOneReplyAndAnExtraEntryIsRejected) {
    FriendCommandResult result;
    result.set_status(OK);
    for (std::uint32_t index = 0; index < friend_list_max; ++index) {
        auto& entry = *result.add_entries();
        entry.mutable_character()->set_realm_id(UINT32_MAX);
        entry.mutable_character()->set_character_id(UINT64_MAX - index);
        entry.set_name(std::string(64, 'q'));
        entry.set_since_ms(INT64_MAX - 604800000 - index);
        entry.set_expires_at_ms(INT64_MAX - index);
    }
    const auto bytes = encode_friend_command_result(result, UINT64_MAX);
    EXPECT_LE(bytes.size(), friend_frame_max);
    EXPECT_GT(bytes.size(), 16U * 1024);
    const auto decoded = decode_friend_command_result(bytes, LIST_REQUESTS);
    ASSERT_TRUE(decoded);
    EXPECT_EQ(decoded->entries_size(), 256);
    EXPECT_FALSE(decode_friend_command_result(bytes, LIST_BLOCKLIST));
    auto extra = result.entries(255);
    extra.mutable_character()->set_character_id(1);
    extra.set_since_ms(1);
    *result.add_entries() = extra;
    EXPECT_FALSE(decode_friend_command_result(frame(result, FRIEND_COMMAND_RESULT), LIST_REQUESTS));
}

}
}
