#include "realmmesh/game/client/wire_login_transport.hpp"
#include "realmmesh/common/v1/envelope.pb.h"
#include "realmmesh/game/common/edge_protocol.hpp"
#include "realmmesh/network/client/edge_client_connection.hpp"
#include "realmmesh/network/codec/length_field_codec.hpp"
#include "realmmesh/network/core/byte_buffer.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace realm::game::client {
namespace {

namespace common = ::realm::game::common;
namespace edge_v1 = ::realmmesh::protocol::edge::v1;
namespace net_client = ::realm::network::client;

class CannedStream final : public net_client::ISecureByteStream {
public:
    std::vector<std::byte> canned;
    std::vector<std::byte> written;

    [[nodiscard]] bool write_all(std::span<const std::byte> data,
                                 net_client::StreamDeadline deadline) override {
        static_cast<void>(deadline);
        written.insert(written.end(), data.begin(), data.end());
        return true;
    }

    [[nodiscard]] std::optional<std::size_t> read_some(
        std::span<std::byte> out, net_client::StreamDeadline deadline) override {
        static_cast<void>(deadline);
        if (canned.empty()) {
            return std::nullopt;
        }
        const std::size_t count = std::min(out.size(), canned.size());
        std::copy_n(canned.begin(), count, out.begin());
        canned.erase(canned.begin(),
                     canned.begin() + static_cast<std::ptrdiff_t>(count));
        return count;
    }

    void shutdown() override {}
};

[[nodiscard]] std::vector<std::byte> framed(
    std::span<const std::byte> payload) {
    return network::LengthFieldCodec{net_client::kMaxEdgeFramePayload}.encode(
        payload);
}

[[nodiscard]] std::optional<common::EnterRealm> parse_enter_realm_request(
    std::span<const std::byte> written) {
    network::ByteBuffer buffer;
    buffer.append(written);
    const auto decoded = network::LengthFieldCodec{
        net_client::kMaxEdgeFramePayload}.try_decode(buffer);
    if (decoded.status != network::DecodeStatus::FrameReady) {
        return std::nullopt;
    }
    const auto message_id = common::edge_message_id(decoded.payload);
    if (!message_id.has_value() ||
        *message_id != edge_v1::MESSAGE_ID_C2S_ENTER_REALM) {
        return std::nullopt;
    }
    return common::decode_enter_realm(decoded.payload);
}

[[nodiscard]] PortStatus redeem_with(CannedStream& stream) {
    WireEnterRealmRedeemer redeemer;
    return redeemer.redeem(stream, "ert-1",
                           Clock::now() + std::chrono::seconds{1});
}

TEST(WireEnterRealmRedeemerTest, Sends1304AndAccepts1305) {
    common::EnterRealmAccepted accepted;
    accepted.set_account_id(42);
    CannedStream stream;
    stream.canned = framed(common::encode(accepted));

    const auto status = redeem_with(stream);

    ASSERT_TRUE(status.ok) << status.detail;
    const auto request = parse_enter_realm_request(stream.written);
    ASSERT_TRUE(request.has_value());
    EXPECT_EQ(request->enter_realm_ticket(), "ert-1");
}

TEST(WireEnterRealmRedeemerTest, MapsEdgeErrorToEnterRealmRejected) {
    common::EdgeError error;
    error.set_code(static_cast<std::uint32_t>(
        common::edge_error_invalid_enter_realm_ticket));
    error.set_message("invalid enter realm ticket");
    CannedStream stream;
    stream.canned = framed(common::encode(error));

    const auto status = redeem_with(stream);

    EXPECT_FALSE(status.ok);
    EXPECT_EQ(status.failure, ChainFailure::EnterRealmRejected);
    EXPECT_NE(status.detail.find("3002"), std::string::npos) << status.detail;
}

TEST(WireEnterRealmRedeemerTest, MapsBadFrameToEnterRealmRejected) {
    const std::vector<std::byte> garbage{std::byte{0xFF}};
    CannedStream stream;
    stream.canned = framed(garbage);

    const auto status = redeem_with(stream);

    EXPECT_FALSE(status.ok);
    EXPECT_EQ(status.failure, ChainFailure::EnterRealmRejected);
    EXPECT_NE(status.detail.find("坏帧"), std::string::npos) << status.detail;
}

TEST(WireEnterRealmRedeemerTest, MapsUndecodableAcceptedToEnterRealmRejected) {
    ::realmmesh::protocol::common::v1::Envelope envelope;
    envelope.set_protocol_version(common::kEdgeProtocolVersion);
    envelope.set_message_id(
        static_cast<std::uint32_t>(edge_v1::MESSAGE_ID_S2C_ENTER_REALM_ACCEPTED));
    envelope.set_request_id(0);
    envelope.set_payload("\xFF");
    std::string bytes;
    ASSERT_TRUE(envelope.SerializeToString(&bytes));
    const auto* begin = reinterpret_cast<const std::byte*>(bytes.data());

    CannedStream stream;
    stream.canned = framed({begin, begin + bytes.size()});

    const auto status = redeem_with(stream);

    EXPECT_FALSE(status.ok);
    EXPECT_EQ(status.failure, ChainFailure::EnterRealmRejected);
    EXPECT_NE(status.detail.find("坏帧"), std::string::npos) << status.detail;
}

TEST(WireEnterRealmRedeemerTest, MapsTimeoutToEnterRealmRejected) {
    CannedStream stream;

    const auto status = redeem_with(stream);

    EXPECT_FALSE(status.ok);
    EXPECT_EQ(status.failure, ChainFailure::EnterRealmRejected);
    EXPECT_TRUE(parse_enter_realm_request(stream.written).has_value())
        << status.detail;
}

}
}
