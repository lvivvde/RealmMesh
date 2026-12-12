#include "realmmesh/common/v1/envelope.pb.h"
#include "realmmesh/game/common/friend_rpc.hpp"

#include <gtest/gtest.h>
#include <limits>

namespace realm::game::common {
namespace {
TEST(FriendProtocolTest, MaximumCompleteRequestQueueFitsOneFrame) {
    auto reply = friend_result(friend_wire::OK);
    const std::string longest_name(16 * 4, 'x');
    for (std::uint32_t i = 0; i < friend_list_max; ++i) {
        auto* entry = reply.add_entries();
        entry->mutable_character()->set_realm_id(UINT32_MAX);
        entry->mutable_character()->set_character_id(UINT64_MAX - i);
        entry->set_name(longest_name);
        entry->set_since_ms(INT64_MAX - 1);
        entry->set_expires_at_ms(INT64_MAX);
    }
    auto encoded = encode_friend_reply(reply, UINT64_MAX);
    EXPECT_LE(encoded.size(), friend_frame_max);
    EXPECT_FALSE(decode_friend_request(encoded));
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
