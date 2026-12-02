#include "realmmesh/game/client/scene_session.hpp"
#include "realmmesh/game/client/party_session.hpp"
#include <gtest/gtest.h>
#include <atomic>
#include <chrono>
#include <thread>
#include "realmmesh/game/client/wire_login_transport.hpp"
#include "realmmesh/game/common/edge_protocol.hpp"
#include "realmmesh/network/transport/transport_factory.hpp"

namespace realm::game::client {
namespace {
using namespace std::chrono_literals;
namespace scene = ::realmmesh::protocol::scene::v1;

common::SceneState destination_state() {
    common::SceneState state;
    state.set_phase(scene::PHASE_ACTIVE);
    state.set_last_scene_seq(3);
    state.set_binding_epoch(2);
    auto& location = *state.mutable_confirmed_location();
    location.set_shard_id(2);
    location.set_x(10);
    location.set_y(20);
    auto& result = *state.mutable_last_result();
    result.set_kind(scene::COMMAND_KIND_TRANSFER);
    result.set_scene_seq(3);
    result.set_binding_epoch(2);
    *result.mutable_location() = location;
    auto& snapshot = *state.mutable_snapshot();
    snapshot.set_shard_id(2);
    snapshot.set_shard_incarnation("destination-boot");
    snapshot.set_event_seq(10);
    auto& member = *snapshot.add_members();
    member.set_character_id(42);
    member.set_binding_epoch(2);
    *member.mutable_location() = location;
    return state;
}

class SceneSessionTest : public ::testing::Test {
protected:
    enum class RubbingReply { Confirmed, StillEmpty, Unowned, BothEquipped };
    enum class TransferReply { Attached, Missing, OtherMember, Replayed, Rejected };
    void reply_to_transfer(const network::TransportEvent& event) {
        const auto id = *common::scene_request_id(event.payload);
        const auto send = [&](const auto& bytes) {
            static_cast<void>(server_->send(event.session_id, bytes));
        };
        const auto mode = transfer_reply_.load();
        if (mode == TransferReply::Rejected) {
            common::EdgeError error;
            error.set_code(common::scene_error_outcome_unknown);
            error.set_message("transfer outcome unknown");
            send(common::encode(error, id));
            return;
        }
        const auto state = destination_state();
        auto result = state.last_result();
        result.set_replayed(mode == TransferReply::Replayed);
        if (mode == TransferReply::Attached || mode == TransferReply::OtherMember) {
            *result.mutable_snapshot() = state.snapshot();
            if (mode == TransferReply::OtherMember)
                result.mutable_snapshot()->mutable_members(0)->set_character_id(43);
        }
        if (mode == TransferReply::Attached) {
            common::SceneEvent move;
            move.set_kind(common::SceneEvent::KIND_MOVE);
            move.set_shard_incarnation(state.snapshot().shard_incarnation());
            *move.mutable_member() = state.snapshot().members(0);
            const auto send_move = [&](std::uint64_t shard, std::uint64_t event_seq) {
                move.set_shard_id(shard);
                move.set_event_seq(event_seq);
                move.mutable_member()->mutable_location()->set_shard_id(shard);
                send(common::encode(move));
            };
            common::SceneUnavailable unavailable;
            unavailable.set_shard_id(2);
            unavailable.set_binding_epoch(1);
            unavailable.set_retry_after_seconds(1);
            send_move(1, 20); // 源分片与目标分片可以共用实例代次。
            send(common::encode(unavailable));
            send_move(2, 10);
            send_move(2, 11);
            unavailable.set_binding_epoch(2);
            send(common::encode(unavailable));
        }
        send(common::encode(result, id));
    }

    void SetUp() override {
        network::TransportConfig config;
        config.name = "realm";
        config.listen_address = "127.0.0.1";
        config.tls = network::TransportConfig::TlsServerIdentity{
            .certificate_chain_file = REALMMESH_TEST_TLS_CERTIFICATE,
            .private_key_file = REALMMESH_TEST_TLS_PRIVATE_KEY};
        auto transports =
            network::TransportFactory::create_enabled(std::vector{config});
        server_ = std::move(transports.front());
        port_ = server_->local_endpoint().port;
        server_thread_ = std::jthread([this](std::stop_token stop) {
            while (!stop.stop_requested()) {
                for (const auto& event : server_->poll_once(1ms)) {
                    if (event.kind !=
                        network::TransportEventKind::MessageReceived)
                        continue;
                    if (const auto request = common::decode_transfer_scene(event.payload)) {
                        EXPECT_TRUE(request->include_snapshot());
                        reply_to_transfer(event);
                        continue;
                    }
                    if (common::decode_get_scene_state(event.payload)) {
                        ++state_reads_;
                        auto state = destination_state();
                        state.mutable_snapshot()->set_event_seq(11);
                        state.mutable_last_result()->set_replayed(true);
                        static_cast<void>(server_->send(event.session_id, common::encode(
                            state, *common::scene_request_id(event.payload))));
                        continue;
                    }
                    if (common::decode_redeem_camp_supply(event.payload)) {
                        common::CampSupplyRedeemed result;
                        auto* character = result.mutable_character();
                        character->set_character_id(42);
                        character->set_training_tokens(1);
                        character->set_training_token_equipped(true);
                        character->set_supply_packs(1);
                        static_cast<void>(server_->send(event.session_id, common::encode(
                            result, *common::realm_request_id(event.payload))));
                        continue;
                    }
                    if (const auto request = common::decode_set_star_chart_rubbing_equipped(event.payload)) {
                        EXPECT_TRUE(request->has_equipped());
                        common::StarChartRubbingEquipmentResult result;
                        auto* character = result.mutable_character();
                        const auto mode = rubbing_reply_.load();
                        character->set_character_id(42);
                        character->set_expedition_letter_stage(mode == RubbingReply::Unowned ? 1 : 2);
                        character->set_training_tokens(1);
                        character->set_training_token_equipped(mode == RubbingReply::BothEquipped);
                        character->set_star_chart_rubbing_equipped(
                            request->equipped() && mode != RubbingReply::StillEmpty);
                        static_cast<void>(server_->send(event.session_id, common::encode(
                            result, *common::realm_request_id(event.payload))));
                        continue;
                    }
                    if (common::decode_party_command(event.payload)) {
                        common::PartyState invitation;
                        invitation.set_status(common::PartyState::INCOMING);
                        invitation.set_relation_id(42);
                        invitation.set_peer_character_id(11);
                        invitation.set_peer_name("旅人");
                        const auto send = [&](auto bytes) {
                            static_cast<void>(server_->send(event.session_id, bytes));
                        };
                        if (invalid_invitation_shard_) {
                            invitation.set_peer_shard_id(2);
                            send(common::encode(invitation, *common::realm_request_id(event.payload)));
                            send(common::encode_party_changed(invitation));
                            continue;
                        }
                        send(common::encode_party_changed(invitation));
                        send(common::encode(common::PartyState{}, *common::realm_request_id(event.payload)));
                        send(common::encode_party_changed(invitation));
                        send(common::encode_party_changed(common::PartyState{}));
                        common::SceneUnavailable unavailable;
                        unavailable.set_shard_id(1);
                        unavailable.set_binding_epoch(1);
                        unavailable.set_retry_after_seconds(1);
                        send(common::encode(unavailable));
                        continue;
                    }
                    const auto id = common::edge_request_id(event.payload);
                    if (!id || !common::decode_heartbeat_request(event.payload))
                        continue;
                    const auto count = burst_.exchange(0);
                    for (int i = 0; i < count; ++i) {
                        common::SceneEvent notice;
                        notice.set_shard_id(1);
                        notice.set_shard_incarnation("boot");
                        notice.set_event_seq(static_cast<std::uint64_t>(i + 1));
                        notice.set_kind(common::SceneEvent::KIND_MOVE);
                        notice.mutable_member()->set_character_id(10);
                        notice.mutable_member()->set_binding_epoch(1);
                        notice.mutable_member()
                            ->mutable_location()
                            ->set_shard_id(1);
                        static_cast<void>(server_->send(
                            event.session_id, common::encode(notice)));
                    }
                    static_cast<void>(server_->send(
                        event.session_id,
                        common::encode(common::HeartbeatResponse{}, *id)));
                }
            }
        });
    }
    void TearDown() override {
        server_thread_.request_stop();
        server_thread_.join();
        server_.reset();
    }
    std::unique_ptr<RealmSession> connect() {
        WireEndpoints endpoints;
        endpoints.verify_peer = false;
        WireLoginTransport transport(endpoints, redeemer_);
        const std::vector<network::client::EndpointCandidate> candidates{
            {.protocol = network::TransportProtocol::TlsTcp,
             .host = "127.0.0.1",
             .port = port_,
             .priority = 1}};
        auto result = transport.connect_realm(candidates, Clock::now() + 2s);
        if (!result.status.ok) {
            ADD_FAILURE() << result.status.detail;
            return nullptr;
        }
        return std::move(result.value);
    }
    WireEnterRealmRedeemer redeemer_;
    std::unique_ptr<network::IMessageTransport> server_;
    std::uint16_t port_{0};
    std::atomic_int burst_{0};
    std::atomic_bool invalid_invitation_shard_{false};
    std::atomic<RubbingReply> rubbing_reply_{RubbingReply::Confirmed};
    std::atomic<TransferReply> transfer_reply_{TransferReply::Attached};
    std::atomic_int state_reads_{0};
    std::jthread server_thread_;
};
TEST_F(SceneSessionTest, CampSupplyRequiresConfirmationOfRequestedTotal) {
    auto session = connect();
    ASSERT_TRUE(session);
    const auto first = session->redeem_camp_supply(1, Clock::now() + 2s);
    ASSERT_TRUE(first.ok());
    EXPECT_EQ(first.value.supply_packs, 1U);
    EXPECT_EQ(first.value.training_tokens, 1U);
    EXPECT_TRUE(first.value.training_token_equipped);
    EXPECT_EQ(session->redeem_camp_supply(2, Clock::now() + 2s).status, RealmCallStatus::Malformed);
}

TEST_F(SceneSessionTest, RubbingEquipmentRequiresConfirmedOwnedExclusiveSlot) {
    auto session = connect();
    ASSERT_TRUE(session);
    for (const bool equipped : {true, false}) {
        const auto reply = session->set_star_chart_rubbing_equipped(equipped, Clock::now() + 2s);
        ASSERT_TRUE(reply.ok());
        EXPECT_EQ(reply.value.star_chart_rubbing_equipped, equipped);
        EXPECT_FALSE(reply.value.training_token_equipped);
        EXPECT_EQ(reply.value.expedition_letter_stage, 2U);
    }
    for (const auto mode : {RubbingReply::StillEmpty, RubbingReply::Unowned, RubbingReply::BothEquipped}) {
        SCOPED_TRACE(static_cast<int>(mode));
        rubbing_reply_ = mode;
        auto invalid = connect();
        ASSERT_TRUE(invalid);
        EXPECT_EQ(invalid->set_star_chart_rubbing_equipped(true, Clock::now() + 2s).status,
                  RealmCallStatus::Malformed);
    }
}

TEST_F(SceneSessionTest, TransferUsesAttachedSnapshotOrReadsDestinationOnce) {
    for (const auto mode : {TransferReply::Attached, TransferReply::Missing,
                            TransferReply::OtherMember, TransferReply::Replayed}) {
        SCOPED_TRACE(static_cast<int>(mode));
        transfer_reply_ = mode;
        state_reads_ = 0;
        auto session = connect();
        ASSERT_NE(session, nullptr);
        const auto reply = session->scene()->transfer_scene_with_state(3, 2, 42, Clock::now() + 2s);
        ASSERT_TRUE(reply.ok());
        const bool attached = mode == TransferReply::Attached;
        EXPECT_EQ(state_reads_.load(), attached ? 0 : 1);
        const auto& state = reply.value;
        EXPECT_EQ(state.phase(), scene::PHASE_ACTIVE);
        EXPECT_EQ(state.binding_epoch(), 2U);
        EXPECT_EQ(state.last_scene_seq(), 3U);
        EXPECT_EQ(state.last_result().kind(), scene::COMMAND_KIND_TRANSFER);
        EXPECT_TRUE(state.last_result().replayed());
        EXPECT_FALSE(state.last_result().has_snapshot());
        EXPECT_EQ(state.confirmed_location().shard_id(), 2U);
        EXPECT_EQ(state.snapshot().event_seq(), attached ? 10U : 11U);
        EXPECT_EQ(state.snapshot().shard_incarnation(), "destination-boot");
        ASSERT_EQ(state.snapshot().members_size(), 1);
        EXPECT_EQ(state.snapshot().members(0).character_id(), 42U);
        if (attached) {
            const auto move = session->scene()->poll_scene(TimePoint{});
            ASSERT_TRUE(move && std::holds_alternative<common::SceneEvent>(*move));
            EXPECT_EQ(std::get<common::SceneEvent>(*move).shard_id(), 2U);
            EXPECT_EQ(std::get<common::SceneEvent>(*move).event_seq(), 11U);
            const auto unavailable = session->scene()->poll_scene(TimePoint{});
            ASSERT_TRUE(unavailable && std::holds_alternative<common::SceneUnavailable>(*unavailable));
            EXPECT_EQ(std::get<common::SceneUnavailable>(*unavailable).binding_epoch(), 2U);
            EXPECT_FALSE(session->scene()->poll_scene(TimePoint{}));
        }
    }
}

TEST_F(SceneSessionTest, TransferWithUnknownOutcomeReturnsErrorWithoutReadingState) {
    transfer_reply_ = TransferReply::Rejected;
    auto session = connect();
    ASSERT_NE(session, nullptr);
    const auto reply = session->scene()->transfer_scene_with_state(3, 2, 42, Clock::now() + 2s);
    EXPECT_EQ(reply.status, RealmCallStatus::Rejected);
    EXPECT_EQ(reply.error_code, common::scene_error_outcome_unknown);
    EXPECT_FALSE(reply.value.has_confirmed_location());
    EXPECT_EQ(state_reads_.load(), 0);
}

TEST_F(SceneSessionTest, HeartbeatKeepsInterleavedSceneNotificationsInOrder) {
    auto session = connect();
    ASSERT_NE(session, nullptr);
    burst_ = 2;
    ASSERT_TRUE(session->heartbeat(Clock::now() + 2s));
    for (std::uint64_t seq = 1; seq <= 2; ++seq) {
        const auto notice = session->scene()->poll_scene(Clock::now() + 1s);
        ASSERT_TRUE(notice);
        ASSERT_TRUE(std::holds_alternative<common::SceneEvent>(*notice));
        EXPECT_EQ(std::get<common::SceneEvent>(*notice).event_seq(), seq);
    }
}
TEST_F(SceneSessionTest, PartyReplySupersedesEarlierPushAndScenePollPreservesLatestChange) {
    auto session = connect();
    ASSERT_NE(session, nullptr);
    auto* party = session->party();
    ASSERT_NE(party, nullptr);
    common::PartyCommand get;
    get.set_action(common::PartyCommand::GET);
    const auto reply = party->party_command(get, Clock::now() + 2s);
    ASSERT_TRUE(reply.ok());
    EXPECT_EQ(reply.value.status(), common::PartyState::SOLO);
    EXPECT_FALSE(party->poll_party(TimePoint{}));

    ASSERT_TRUE(session->scene()->poll_scene(Clock::now() + 1s));
    const auto latest = party->poll_party(TimePoint{});
    ASSERT_TRUE(latest);
    EXPECT_EQ(latest->status(), common::PartyState::SOLO);
    EXPECT_FALSE(party->poll_party(TimePoint{}));
}

TEST_F(SceneSessionTest, InvitationWithPeerShardIsRejectedInReplyAndPush) {
    invalid_invitation_shard_ = true;
    auto session = connect();
    ASSERT_NE(session, nullptr);
    auto* party = session->party();
    ASSERT_NE(party, nullptr);
    common::PartyCommand get;
    get.set_action(common::PartyCommand::GET);
    const auto reply = party->party_command(get, Clock::now() + 2s);
    EXPECT_EQ(reply.status, RealmCallStatus::Malformed);
    EXPECT_FALSE(party->poll_party(Clock::now() + 1s));
    EXPECT_FALSE(session->heartbeat(Clock::now() + 1s));
}

TEST_F(
    SceneSessionTest,
    NotificationOverflowClosesOnlySlowSessionWithoutDereferencingReleasedStream) {
    auto slow = connect();
    ASSERT_NE(slow, nullptr);
    burst_ = 257;
    EXPECT_FALSE(slow->heartbeat(Clock::now() + 2s));
    EXPECT_FALSE(slow->heartbeat(Clock::now() + 1s));
    EXPECT_FALSE(slow->scene()->poll_scene(Clock::now() + 1s));
    auto healthy = connect();
    ASSERT_NE(healthy, nullptr);
    EXPECT_TRUE(healthy->heartbeat(Clock::now() + 2s));
}
}  // namespace
}  // namespace realm::game::client
