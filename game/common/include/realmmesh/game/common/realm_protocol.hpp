#pragma once

#include "realmmesh/realm/v1/realm.pb.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace realm::game::common {

// Realm Session 业务消息(#93)。与 Edge 消息共用 Envelope 与 1999 EdgeError;
// 错误码常量见 edge_protocol.hpp。
using CharacterSummary = ::realmmesh::protocol::realm::v1::CharacterSummary;
using ListCharacters = ::realmmesh::protocol::realm::v1::ListCharacters;
using CharacterList = ::realmmesh::protocol::realm::v1::CharacterList;
using CreateCharacter = ::realmmesh::protocol::realm::v1::CreateCharacter;
using CharacterCreated = ::realmmesh::protocol::realm::v1::CharacterCreated;
using SelectCharacter = ::realmmesh::protocol::realm::v1::SelectCharacter;
using CharacterSelected = ::realmmesh::protocol::realm::v1::CharacterSelected;
using Train = ::realmmesh::protocol::realm::v1::Train;
using TrainResult = ::realmmesh::protocol::realm::v1::TrainResult;
using ExpeditionLetterRequest = ::realmmesh::protocol::realm::v1::ExpeditionLetterRequest;
using ExpeditionLetterResult = ::realmmesh::protocol::realm::v1::ExpeditionLetterResult;
using SetTrainingTokenEquipped = ::realmmesh::protocol::realm::v1::SetTrainingTokenEquipped;
using TrainingTokenEquipmentResult = ::realmmesh::protocol::realm::v1::TrainingTokenEquipmentResult;
using SetStarChartRubbingEquipped = ::realmmesh::protocol::realm::v1::SetStarChartRubbingEquipped;
using StarChartRubbingEquipmentResult = ::realmmesh::protocol::realm::v1::StarChartRubbingEquipmentResult;
using RedeemCampSupply = ::realmmesh::protocol::realm::v1::RedeemCampSupply;
using CampSupplyRedeemed = ::realmmesh::protocol::realm::v1::CampSupplyRedeemed;
using PartyCommand = ::realmmesh::protocol::realm::v1::PartyCommand;
using PartyState = ::realmmesh::protocol::realm::v1::PartyState;
using RealmSessionDisplaced =
    ::realmmesh::protocol::realm::v1::RealmSessionDisplaced;
using RealmMessageId = ::realmmesh::protocol::realm::v1::MessageId;

/// 只认领 1401-1420。Edge 编号（含 1999）交给 edge_message_id。
[[nodiscard]] std::optional<RealmMessageId> realm_message_id(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<std::uint64_t> realm_request_id(
    std::span<const std::byte> payload);

[[nodiscard]] std::vector<std::byte> encode(
    const ListCharacters& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const CharacterList& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const CreateCharacter& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const CharacterCreated& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const SelectCharacter& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const CharacterSelected& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const Train& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const TrainResult& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const ExpeditionLetterRequest& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const ExpeditionLetterResult& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const SetTrainingTokenEquipped& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const TrainingTokenEquipmentResult& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const SetStarChartRubbingEquipped& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const StarChartRubbingEquipmentResult& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const RedeemCampSupply& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const CampSupplyRedeemed& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const PartyCommand& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode(
    const PartyState& message, std::uint64_t request_id = 0);
[[nodiscard]] std::vector<std::byte> encode_party_changed(const PartyState& message);
[[nodiscard]] std::vector<std::byte> encode(
    const RealmSessionDisplaced& message, std::uint64_t request_id = 0);

[[nodiscard]] std::optional<ListCharacters> decode_list_characters(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<CharacterList> decode_character_list(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<CreateCharacter> decode_create_character(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<CharacterCreated> decode_character_created(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<SelectCharacter> decode_select_character(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<CharacterSelected> decode_character_selected(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<Train> decode_train(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<TrainResult> decode_train_result(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<ExpeditionLetterRequest> decode_expedition_letter_request(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<ExpeditionLetterResult> decode_expedition_letter_result(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<SetTrainingTokenEquipped> decode_set_training_token_equipped(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<TrainingTokenEquipmentResult> decode_training_token_equipment_result(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<SetStarChartRubbingEquipped> decode_set_star_chart_rubbing_equipped(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<StarChartRubbingEquipmentResult> decode_star_chart_rubbing_equipment_result(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<RedeemCampSupply> decode_redeem_camp_supply(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<CampSupplyRedeemed> decode_camp_supply_redeemed(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<PartyCommand> decode_party_command(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<PartyState> decode_party_state(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<PartyState> decode_party_changed(
    std::span<const std::byte> payload);
[[nodiscard]] std::optional<RealmSessionDisplaced>
decode_realm_session_displaced(std::span<const std::byte> payload);

}  // namespace realm::game::common
