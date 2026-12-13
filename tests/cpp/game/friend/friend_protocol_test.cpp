#include "realmmesh/common/v1/envelope.pb.h"
#include "realmmesh/game/common/character_name_limits.hpp"
#include "realmmesh/game/common/friend_rpc.hpp"

#include <gtest/gtest.h>
#include <limits>

namespace realm::game::common {
namespace {
TEST(FriendProtocolTest, MaximumCompleteRequestQueueFitsOneFrame) {
    auto reply = friend_result(friend_wire::OK);
    std::string longest_name;
    for (std::size_t i = 0; i < max_character_name_code_points; ++i)
        longest_name += "\U00020000";
    ASSERT_EQ(longest_name.size(), 64u);
    for (std::uint32_t i = 0; i < friend_list_max; ++i) {
        auto* entry = reply.add_entries();
        entry->mutable_character()->set_realm_id(UINT32_MAX);
        entry->mutable_character()->set_character_id(UINT64_MAX - i);
        entry->set_name(longest_name);
        entry->set_since_ms(INT64_MAX - 604800000);
        entry->set_expires_at_ms(INT64_MAX);
    }
    auto encoded = encode_friend_reply(reply, UINT64_MAX);
    EXPECT_EQ(encoded.size(), 27414u);
    EXPECT_LE(encoded.size(), friend_frame_max);
    EXPECT_FALSE(decode_friend_request(encoded));

    for (auto& entry : *reply.mutable_entries()) {
        entry.set_since_ms(INT64_MAX);
        entry.clear_expires_at_ms();
    }
    encoded = encode_friend_reply(reply, UINT64_MAX);
    EXPECT_EQ(encoded.size(), 24854u);
    EXPECT_LE(encoded.size(), friend_frame_max);

    for (auto& entry : *reply.mutable_entries()) {
        entry.set_since_ms(INT64_MIN);
        entry.set_expires_at_ms(INT64_MIN + 604800000);
    }
    encoded = encode_friend_reply(reply, UINT64_MAX);
    EXPECT_EQ(encoded.size(), 27926u);
    EXPECT_LE(encoded.size(), friend_frame_max);
}

TEST(FriendProtocolTest, OversizedReplyReportsUnavailableWithoutPartialEntries) {
    auto reply = friend_result(friend_wire::OK);
    reply.add_entries()->set_name("旅人");
    reply.add_entries()->set_name(std::string(friend_frame_max, 'x'));
    const auto encoded = encode_friend_reply(reply, UINT64_MAX);
    ASSERT_LE(encoded.size(), friend_frame_max);
    ::realmmesh::protocol::common::v1::Envelope envelope;
    ASSERT_TRUE(envelope.ParseFromArray(encoded.data(), encoded.size()));
    EXPECT_EQ(envelope.request_id(), UINT64_MAX);
    EXPECT_EQ(envelope.message_id(), friend_wire::FRIEND_REPLY);
    friend_wire::FriendReply decoded;
    ASSERT_TRUE(decoded.ParseFromString(envelope.payload()));
    EXPECT_EQ(decoded.status(), friend_wire::UNAVAILABLE);
    EXPECT_TRUE(decoded.entries().empty());
}

TEST(
    FriendProtocolTest,
    RejectsZeroCorrelationWrongVersionAndOversizedEnvelope) {
    ::realmmesh::protocol::common::v1::Envelope envelope;
    envelope.set_message_id(friend_wire::FRIEND_REQUEST);
    envelope.set_protocol_version(1);
    auto decode = [&] {
        const auto bytes = envelope.SerializeAsString();
        return decode_friend_request(std::as_bytes(std::span(bytes)));
    };
    EXPECT_FALSE(decode());
    envelope.set_request_id(5);
    ASSERT_TRUE(decode());
    envelope.set_protocol_version(2);
    EXPECT_FALSE(decode());
    envelope.set_protocol_version(1);
    envelope.mutable_payload()->assign(friend_frame_max, 'x');
    EXPECT_FALSE(decode());
}
}
}
