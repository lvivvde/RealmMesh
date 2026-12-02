#include "realmmesh/game/common/realm_protocol.hpp"

#include "realmmesh/game/common/edge_protocol.hpp"

#include <gtest/gtest.h>

namespace realm::game::common {
namespace {

TEST(RealmProtocolTest, ListCharactersCarriesIdAndRequestId) {
    const auto wire = encode(ListCharacters{}, 5);
    EXPECT_EQ(
        realm_message_id(wire), RealmMessageId::MESSAGE_ID_C2S_LIST_CHARACTERS);
    EXPECT_EQ(realm_request_id(wire), 5U);
    EXPECT_TRUE(decode_list_characters(wire).has_value());
}

TEST(RealmProtocolTest, CharacterListRoundTripsItemsAndLastSelected) {
    CharacterList list;
    auto* item = list.add_characters();
    item->set_character_id(7);
    item->set_name("勇者");
    item->set_exp(30);
    item->set_level(1);
    list.set_last_selected_character_id(7);
    const auto decoded = decode_character_list(encode(list, 2));
    ASSERT_TRUE(decoded.has_value());
    ASSERT_EQ(decoded->characters_size(), 1);
    EXPECT_EQ(decoded->characters(0).name(), "勇者");
    EXPECT_EQ(decoded->characters(0).exp(), 30U);
    EXPECT_EQ(decoded->characters(0).training_tokens(), 0U);
    EXPECT_FALSE(decoded->characters(0).training_token_equipped());
    EXPECT_FALSE(decoded->characters(0).star_chart_rubbing_equipped());
    EXPECT_EQ(decoded->characters(0).supply_packs(), 0U);
    EXPECT_EQ(decoded->last_selected_character_id(), 7U);
}

TEST(RealmProtocolTest, TrainResultRoundTripsReplayedFlag) {
    TrainResult result;
    result.set_character_id(7);
    result.set_exp(40);
    result.set_level(1);
    result.set_seq(4);
    result.set_replayed(true);
    const auto wire = encode(result, 9);
    EXPECT_EQ(
        realm_message_id(wire), RealmMessageId::MESSAGE_ID_S2C_TRAIN_RESULT);
    const auto decoded = decode_train_result(wire);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->seq(), 4U);
    EXPECT_TRUE(decoded->replayed());
    EXPECT_EQ(decoded->training_tokens(), 0U);
}

TEST(RealmProtocolTest, DisplacedIsAServerPush) {
    const auto wire = encode(RealmSessionDisplaced{});
    EXPECT_EQ(
        realm_message_id(wire),
        RealmMessageId::MESSAGE_ID_S2C_REALM_SESSION_DISPLACED);
    EXPECT_EQ(realm_request_id(wire), 0U);
    EXPECT_TRUE(decode_realm_session_displaced(wire).has_value());
}

TEST(RealmProtocolTest, EquipmentRequestDistinguishesExplicitRemovalFromMissingState) {
    SetTrainingTokenEquipped request;
    const auto absent = decode_set_training_token_equipped(encode(request, 1));
    ASSERT_TRUE(absent);
    EXPECT_FALSE(absent->has_equipped());

    request.set_equipped(false);
    const auto wire = encode(request, 2);
    EXPECT_EQ(realm_message_id(wire), RealmMessageId::MESSAGE_ID_C2S_SET_TRAINING_TOKEN_EQUIPPED);
    EXPECT_EQ(realm_request_id(wire), 2U);
    const auto removal = decode_set_training_token_equipped(wire);
    ASSERT_TRUE(removal);
    EXPECT_TRUE(removal->has_equipped());
    EXPECT_FALSE(removal->equipped());
    EXPECT_FALSE(decode_training_token_equipment_result(wire));
}

TEST(RealmProtocolTest, RubbingEquipmentUsesDistinctIdsAndPreservesExplicitFalse) {
    SetStarChartRubbingEquipped request;
    const auto absent = decode_set_star_chart_rubbing_equipped(encode(request, 4));
    ASSERT_TRUE(absent);
    EXPECT_FALSE(absent->has_equipped());

    request.set_equipped(false);
    const auto removal = encode(request, 5);
    EXPECT_EQ(realm_message_id(removal), RealmMessageId::MESSAGE_ID_C2S_SET_STAR_CHART_RUBBING_EQUIPPED);
    EXPECT_EQ(realm_request_id(removal), 5U);
    const auto decoded = decode_set_star_chart_rubbing_equipped(removal);
    ASSERT_TRUE(decoded && decoded->has_equipped());
    EXPECT_FALSE(decoded->equipped());
    EXPECT_FALSE(decode_set_training_token_equipped(removal));
    EXPECT_FALSE(decode_set_star_chart_rubbing_equipped(encode(SetTrainingTokenEquipped{}, 5)));

    StarChartRubbingEquipmentResult result;
    auto* character = result.mutable_character();
    character->set_expedition_letter_stage(2);
    character->set_star_chart_rubbing_equipped(true);
    const auto response = encode(result, 6);
    EXPECT_EQ(realm_message_id(response), RealmMessageId::MESSAGE_ID_S2C_STAR_CHART_RUBBING_EQUIPMENT_RESULT);
    EXPECT_EQ(realm_request_id(response), 6U);
    EXPECT_FALSE(decode_training_token_equipment_result(response));
    const auto confirmed = decode_star_chart_rubbing_equipment_result(response);
    ASSERT_TRUE(confirmed && confirmed->has_character());
    EXPECT_TRUE(confirmed->character().star_chart_rubbing_equipped());
    EXPECT_FALSE(confirmed->character().training_token_equipped());
}

TEST(RealmProtocolTest, CampSupplyRedemptionPreservesTargetCountAndRequestId) {
    constexpr std::uint64_t target = 0x20'0000'0000'0001ULL;
    RedeemCampSupply request;
    request.set_target_count(target);
    const auto wire = encode(request, 19);
    EXPECT_EQ(realm_message_id(wire), RealmMessageId::MESSAGE_ID_C2S_REDEEM_CAMP_SUPPLY);
    EXPECT_EQ(realm_request_id(wire), 19U);
    const auto decoded = decode_redeem_camp_supply(wire);
    ASSERT_TRUE(decoded);
    EXPECT_EQ(decoded->target_count(), target);
    EXPECT_FALSE(decode_camp_supply_redeemed(wire));

    CampSupplyRedeemed result;
    result.mutable_character()->set_supply_packs(target);
    const auto response = encode(result, 19);
    EXPECT_EQ(realm_message_id(response), RealmMessageId::MESSAGE_ID_S2C_CAMP_SUPPLY_REDEEMED);
    EXPECT_EQ(realm_request_id(response), 19U);
    const auto confirmed = decode_camp_supply_redeemed(response);
    ASSERT_TRUE(confirmed && confirmed->has_character());
    EXPECT_EQ(confirmed->character().supply_packs(), target);
}

TEST(RealmProtocolTest, PartyCommandsPreserveTargetAndRelationIds) {
    constexpr std::uint64_t target = 0xffff'ffff'ffff'ffffULL;
    constexpr std::uint64_t relation = 0x8000'0000'0000'0001ULL;
    PartyCommand invite;
    invite.set_action(PartyCommand::INVITE);
    invite.set_target_character_id(target);
    const auto wire = encode(invite, 15);
    EXPECT_EQ(realm_message_id(wire), RealmMessageId::MESSAGE_ID_C2S_PARTY_COMMAND);
    EXPECT_EQ(realm_request_id(wire), 15U);
    const auto invitation = decode_party_command(wire);
    ASSERT_TRUE(invitation);
    EXPECT_EQ(invitation->action(), PartyCommand::INVITE);
    EXPECT_EQ(invitation->target_character_id(), target);
    EXPECT_EQ(invitation->relation_id(), 0U);

    PartyCommand accept;
    accept.set_action(PartyCommand::ACCEPT);
    accept.set_relation_id(relation);
    const auto acceptance = decode_party_command(encode(accept, 16));
    ASSERT_TRUE(acceptance);
    EXPECT_EQ(acceptance->action(), PartyCommand::ACCEPT);
    EXPECT_EQ(acceptance->relation_id(), relation);
    EXPECT_EQ(acceptance->target_character_id(), 0U);
}

TEST(RealmProtocolTest, PartyStateReplyAndPushUseDistinctEnvelopes) {
    PartyState state;
    state.set_status(PartyState::GROUPED);
    state.set_relation_id(0x8000'0000'0000'0001ULL);
    state.set_peer_character_id(0xffff'ffff'ffff'ffffULL);
    state.set_peer_name("旅人");
    state.set_peer_shard_id(0x20000000000001ULL);

    const auto reply = encode(state, 17);
    const auto push = encode_party_changed(state);
    EXPECT_EQ(realm_message_id(reply), RealmMessageId::MESSAGE_ID_S2C_PARTY_STATE);
    EXPECT_EQ(realm_message_id(push), RealmMessageId::MESSAGE_ID_S2C_PARTY_CHANGED);
    EXPECT_EQ(realm_request_id(reply), 17U);
    EXPECT_EQ(realm_request_id(push), 0U);
    EXPECT_FALSE(decode_party_state(push));
    EXPECT_FALSE(decode_party_changed(reply));
    EXPECT_FALSE(decode_party_command(reply));

    const auto result = decode_party_state(reply);
    const auto notice = decode_party_changed(push);
    ASSERT_TRUE(result);
    ASSERT_TRUE(notice);
    EXPECT_EQ(result->status(), PartyState::GROUPED);
    EXPECT_EQ(result->relation_id(), state.relation_id());
    EXPECT_EQ(result->peer_character_id(), state.peer_character_id());
    EXPECT_EQ(result->peer_name(), "旅人");
    EXPECT_EQ(result->peer_shard_id(), state.peer_shard_id());
    EXPECT_EQ(notice->SerializeAsString(), result->SerializeAsString());
}

/// Realm 与 Edge 两组编号互不认领:各自的 message_id 解析只接受本组。
TEST(RealmProtocolTest, EdgeAndRealmIdsDoNotOverlap) {
    const auto realm_wire = encode(Train{}, 1);
    EXPECT_FALSE(edge_message_id(realm_wire).has_value());
    EXPECT_FALSE(realm_message_id(encode(HeartbeatRequest{}, 1)).has_value());
}

TEST(RealmProtocolTest, DecodeRejectsWrongMessageId) {
    EXPECT_FALSE(decode_select_character(encode(Train{}, 1)).has_value());
}

TEST(RealmProtocolTest, ErrorCodesFollowSpec) {
    EXPECT_EQ(edge_error_phase_mismatch, 3003);
    EXPECT_EQ(edge_error_invalid_character_name, 3004);
    EXPECT_EQ(edge_error_character_name_taken, 3005);
    EXPECT_EQ(edge_error_character_limit_reached, 3006);
    EXPECT_EQ(edge_error_character_not_owned, 3007);
    EXPECT_EQ(edge_error_max_level, 3008);
    EXPECT_EQ(edge_error_invalid_training_seq, 3009);
    EXPECT_EQ(edge_error_realm_data_unavailable, 3010);
    EXPECT_EQ(edge_error_equipment_unavailable, 3012);
    EXPECT_EQ(edge_error_party_unavailable, 3013);
    EXPECT_EQ(edge_error_camp_supply_unavailable, 3014);
}

}  // namespace
}  // namespace realm::game::common
