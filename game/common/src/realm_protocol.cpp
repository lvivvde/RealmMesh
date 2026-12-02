#include "realmmesh/game/common/realm_protocol.hpp"

#include "envelope_codec.hpp"

namespace realm::game::common {
namespace {

namespace realm_v1 = ::realmmesh::protocol::realm::v1;

bool is_realm_message_id(std::uint32_t value) {
    switch (static_cast<RealmMessageId>(value)) {
    case realm_v1::MESSAGE_ID_C2S_LIST_CHARACTERS:
    case realm_v1::MESSAGE_ID_S2C_CHARACTER_LIST:
    case realm_v1::MESSAGE_ID_C2S_CREATE_CHARACTER:
    case realm_v1::MESSAGE_ID_S2C_CHARACTER_CREATED:
    case realm_v1::MESSAGE_ID_C2S_SELECT_CHARACTER:
    case realm_v1::MESSAGE_ID_S2C_CHARACTER_SELECTED:
    case realm_v1::MESSAGE_ID_C2S_TRAIN:
    case realm_v1::MESSAGE_ID_S2C_TRAIN_RESULT:
    case realm_v1::MESSAGE_ID_C2S_EXPEDITION_LETTER:
    case realm_v1::MESSAGE_ID_S2C_EXPEDITION_LETTER_RESULT:
    case realm_v1::MESSAGE_ID_C2S_SET_TRAINING_TOKEN_EQUIPPED:
    case realm_v1::MESSAGE_ID_S2C_TRAINING_TOKEN_EQUIPMENT_RESULT:
    case realm_v1::MESSAGE_ID_C2S_SET_STAR_CHART_RUBBING_EQUIPPED:
    case realm_v1::MESSAGE_ID_S2C_STAR_CHART_RUBBING_EQUIPMENT_RESULT:
    case realm_v1::MESSAGE_ID_C2S_REDEEM_CAMP_SUPPLY:
    case realm_v1::MESSAGE_ID_S2C_CAMP_SUPPLY_REDEEMED:
    case realm_v1::MESSAGE_ID_C2S_PARTY_COMMAND:
    case realm_v1::MESSAGE_ID_S2C_PARTY_STATE:
    case realm_v1::MESSAGE_ID_S2C_PARTY_CHANGED:
    case realm_v1::MESSAGE_ID_S2C_REALM_SESSION_DISPLACED:
        return true;
    case realm_v1::MESSAGE_ID_UNSPECIFIED:
        return false;
    default:
        return false;
    }
}

std::optional<::realmmesh::protocol::common::v1::Envelope>
parse_realm_envelope(std::span<const std::byte> payload) {
    auto envelope = detail::parse_envelope(payload);
    if (!envelope.has_value() || !is_realm_message_id(envelope->message_id())) {
        return std::nullopt;
    }
    return envelope;
}

}  // namespace

std::optional<RealmMessageId> realm_message_id(
    std::span<const std::byte> payload) {
    const auto envelope = parse_realm_envelope(payload);
    if (!envelope.has_value()) return std::nullopt;
    return static_cast<RealmMessageId>(envelope->message_id());
}

std::optional<std::uint64_t> realm_request_id(
    std::span<const std::byte> payload) {
    const auto envelope = parse_realm_envelope(payload);
    if (!envelope.has_value()) return std::nullopt;
    return envelope->request_id();
}

std::vector<std::byte> encode(
    const ListCharacters& message, std::uint64_t request_id) {
    return detail::encode_message(
        message, realm_v1::MESSAGE_ID_C2S_LIST_CHARACTERS, request_id);
}

std::vector<std::byte> encode(
    const CharacterList& message, std::uint64_t request_id) {
    return detail::encode_message(
        message, realm_v1::MESSAGE_ID_S2C_CHARACTER_LIST, request_id);
}

std::vector<std::byte> encode(
    const CreateCharacter& message, std::uint64_t request_id) {
    return detail::encode_message(
        message, realm_v1::MESSAGE_ID_C2S_CREATE_CHARACTER, request_id);
}

std::vector<std::byte> encode(
    const CharacterCreated& message, std::uint64_t request_id) {
    return detail::encode_message(
        message, realm_v1::MESSAGE_ID_S2C_CHARACTER_CREATED, request_id);
}

std::vector<std::byte> encode(
    const SelectCharacter& message, std::uint64_t request_id) {
    return detail::encode_message(
        message, realm_v1::MESSAGE_ID_C2S_SELECT_CHARACTER, request_id);
}

std::vector<std::byte> encode(
    const CharacterSelected& message, std::uint64_t request_id) {
    return detail::encode_message(
        message, realm_v1::MESSAGE_ID_S2C_CHARACTER_SELECTED, request_id);
}

std::vector<std::byte> encode(
    const Train& message, std::uint64_t request_id) {
    return detail::encode_message(
        message, realm_v1::MESSAGE_ID_C2S_TRAIN, request_id);
}

std::vector<std::byte> encode(
    const TrainResult& message, std::uint64_t request_id) {
    return detail::encode_message(
        message, realm_v1::MESSAGE_ID_S2C_TRAIN_RESULT, request_id);
}

std::vector<std::byte> encode(
    const RealmSessionDisplaced& message, std::uint64_t request_id) {
    return detail::encode_message(
        message, realm_v1::MESSAGE_ID_S2C_REALM_SESSION_DISPLACED, request_id);
}

std::optional<ListCharacters> decode_list_characters(
    std::span<const std::byte> payload) {
    return detail::decode_message<ListCharacters>(
        payload, realm_v1::MESSAGE_ID_C2S_LIST_CHARACTERS);
}

std::optional<CharacterList> decode_character_list(
    std::span<const std::byte> payload) {
    return detail::decode_message<CharacterList>(
        payload, realm_v1::MESSAGE_ID_S2C_CHARACTER_LIST);
}

std::optional<CreateCharacter> decode_create_character(
    std::span<const std::byte> payload) {
    return detail::decode_message<CreateCharacter>(
        payload, realm_v1::MESSAGE_ID_C2S_CREATE_CHARACTER);
}

std::optional<CharacterCreated> decode_character_created(
    std::span<const std::byte> payload) {
    return detail::decode_message<CharacterCreated>(
        payload, realm_v1::MESSAGE_ID_S2C_CHARACTER_CREATED);
}

std::optional<SelectCharacter> decode_select_character(
    std::span<const std::byte> payload) {
    return detail::decode_message<SelectCharacter>(
        payload, realm_v1::MESSAGE_ID_C2S_SELECT_CHARACTER);
}

std::optional<CharacterSelected> decode_character_selected(
    std::span<const std::byte> payload) {
    return detail::decode_message<CharacterSelected>(
        payload, realm_v1::MESSAGE_ID_S2C_CHARACTER_SELECTED);
}

std::optional<Train> decode_train(
    std::span<const std::byte> payload) {
    return detail::decode_message<Train>(
        payload, realm_v1::MESSAGE_ID_C2S_TRAIN);
}

std::optional<TrainResult> decode_train_result(
    std::span<const std::byte> payload) {
    return detail::decode_message<TrainResult>(
        payload, realm_v1::MESSAGE_ID_S2C_TRAIN_RESULT);
}

std::optional<RealmSessionDisplaced> decode_realm_session_displaced(
    std::span<const std::byte> payload) {
    return detail::decode_message<RealmSessionDisplaced>(
        payload, realm_v1::MESSAGE_ID_S2C_REALM_SESSION_DISPLACED);
}

std::vector<std::byte> encode(
    const ExpeditionLetterRequest& message, std::uint64_t request_id) {
    return detail::encode_message(
        message, realm_v1::MESSAGE_ID_C2S_EXPEDITION_LETTER, request_id);
}

std::vector<std::byte> encode(
    const ExpeditionLetterResult& message, std::uint64_t request_id) {
    return detail::encode_message(
        message, realm_v1::MESSAGE_ID_S2C_EXPEDITION_LETTER_RESULT, request_id);
}

std::optional<ExpeditionLetterRequest> decode_expedition_letter_request(
    std::span<const std::byte> payload) {
    return detail::decode_message<ExpeditionLetterRequest>(
        payload, realm_v1::MESSAGE_ID_C2S_EXPEDITION_LETTER);
}

std::optional<ExpeditionLetterResult> decode_expedition_letter_result(
    std::span<const std::byte> payload) {
    return detail::decode_message<ExpeditionLetterResult>(
        payload, realm_v1::MESSAGE_ID_S2C_EXPEDITION_LETTER_RESULT);
}

std::vector<std::byte> encode(
    const SetTrainingTokenEquipped& message, std::uint64_t request_id) {
    return detail::encode_message(
        message, realm_v1::MESSAGE_ID_C2S_SET_TRAINING_TOKEN_EQUIPPED, request_id);
}

std::vector<std::byte> encode(
    const TrainingTokenEquipmentResult& message, std::uint64_t request_id) {
    return detail::encode_message(
        message, realm_v1::MESSAGE_ID_S2C_TRAINING_TOKEN_EQUIPMENT_RESULT, request_id);
}

std::optional<SetTrainingTokenEquipped> decode_set_training_token_equipped(
    std::span<const std::byte> payload) {
    return detail::decode_message<SetTrainingTokenEquipped>(
        payload, realm_v1::MESSAGE_ID_C2S_SET_TRAINING_TOKEN_EQUIPPED);
}

std::optional<TrainingTokenEquipmentResult> decode_training_token_equipment_result(
    std::span<const std::byte> payload) {
    return detail::decode_message<TrainingTokenEquipmentResult>(
        payload, realm_v1::MESSAGE_ID_S2C_TRAINING_TOKEN_EQUIPMENT_RESULT);
}

std::vector<std::byte> encode(
    const SetStarChartRubbingEquipped& message, std::uint64_t request_id) {
    return detail::encode_message(
        message, realm_v1::MESSAGE_ID_C2S_SET_STAR_CHART_RUBBING_EQUIPPED, request_id);
}

std::vector<std::byte> encode(
    const StarChartRubbingEquipmentResult& message, std::uint64_t request_id) {
    return detail::encode_message(
        message, realm_v1::MESSAGE_ID_S2C_STAR_CHART_RUBBING_EQUIPMENT_RESULT, request_id);
}

std::optional<SetStarChartRubbingEquipped> decode_set_star_chart_rubbing_equipped(
    std::span<const std::byte> payload) {
    return detail::decode_message<SetStarChartRubbingEquipped>(
        payload, realm_v1::MESSAGE_ID_C2S_SET_STAR_CHART_RUBBING_EQUIPPED);
}

std::optional<StarChartRubbingEquipmentResult> decode_star_chart_rubbing_equipment_result(
    std::span<const std::byte> payload) {
    return detail::decode_message<StarChartRubbingEquipmentResult>(
        payload, realm_v1::MESSAGE_ID_S2C_STAR_CHART_RUBBING_EQUIPMENT_RESULT);
}

std::vector<std::byte> encode(const RedeemCampSupply& message, std::uint64_t request_id) {
    return detail::encode_message(message, realm_v1::MESSAGE_ID_C2S_REDEEM_CAMP_SUPPLY, request_id);
}

std::vector<std::byte> encode(const CampSupplyRedeemed& message, std::uint64_t request_id) {
    return detail::encode_message(message, realm_v1::MESSAGE_ID_S2C_CAMP_SUPPLY_REDEEMED, request_id);
}

std::optional<RedeemCampSupply> decode_redeem_camp_supply(std::span<const std::byte> payload) {
    return detail::decode_message<RedeemCampSupply>(payload, realm_v1::MESSAGE_ID_C2S_REDEEM_CAMP_SUPPLY);
}

std::optional<CampSupplyRedeemed> decode_camp_supply_redeemed(std::span<const std::byte> payload) {
    return detail::decode_message<CampSupplyRedeemed>(payload, realm_v1::MESSAGE_ID_S2C_CAMP_SUPPLY_REDEEMED);
}

std::vector<std::byte> encode(const PartyCommand& message, std::uint64_t request_id) {
    return detail::encode_message(message, realm_v1::MESSAGE_ID_C2S_PARTY_COMMAND, request_id);
}

std::vector<std::byte> encode(const PartyState& message, std::uint64_t request_id) {
    return detail::encode_message(message, realm_v1::MESSAGE_ID_S2C_PARTY_STATE, request_id);
}

std::vector<std::byte> encode_party_changed(const PartyState& message) {
    return detail::encode_message(message, realm_v1::MESSAGE_ID_S2C_PARTY_CHANGED, 0);
}

std::optional<PartyCommand> decode_party_command(std::span<const std::byte> payload) {
    return detail::decode_message<PartyCommand>(payload, realm_v1::MESSAGE_ID_C2S_PARTY_COMMAND);
}

std::optional<PartyState> decode_party_state(std::span<const std::byte> payload) {
    return detail::decode_message<PartyState>(payload, realm_v1::MESSAGE_ID_S2C_PARTY_STATE);
}

std::optional<PartyState> decode_party_changed(std::span<const std::byte> payload) {
    return detail::decode_message<PartyState>(payload, realm_v1::MESSAGE_ID_S2C_PARTY_CHANGED);
}

}  // namespace realm::game::common
