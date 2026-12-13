#include "realmmesh/game/common/isolated_character_data.hpp"
#include "realmmesh/game/common/player_data_store.hpp"
#include "realmmesh/player_data_internal/v1/player_data_internal.pb.h"

#include "character_worker_ipc.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <utility>

namespace realm::game::common {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
namespace wire = realmmesh::protocol::player_data_internal::v1;
using character_worker::unavailable;

std::uint32_t milliseconds(std::chrono::milliseconds value) {
    if (value <= 0ms || value.count() > std::numeric_limits<std::int32_t>::max()) unavailable();
    return static_cast<std::uint32_t>(value.count());
}

constexpr std::uint32_t version = 2;
constexpr std::size_t max_character_limit = 1000;

void encode_character(const RealmCharacter& character, wire::Character& encoded) {
    encoded.set_character_id(character.character_id);
    encoded.set_name(character.name);
    encoded.set_exp(character.exp);
    encoded.set_last_training_seq(character.last_training_seq);
    encoded.set_training_tokens(character.training_tokens);
    encoded.set_expedition_letter_stage(character.expedition_letter_stage);
    encoded.set_training_token_equipped(character.training_token_equipped);
    encoded.set_star_chart_rubbing_equipped(character.star_chart_rubbing_equipped);
    encoded.set_supply_packs(character.supply_packs);
}

RealmCharacter decode_character(const wire::Character& character) {
    if (character.character_id() == 0 || character.name().empty()) unavailable();
    return {
        .character_id = character.character_id(),
        .name = character.name(),
        .exp = character.exp(),
        .last_training_seq = character.last_training_seq(),
        .training_tokens = character.training_tokens(),
        .expedition_letter_stage = character.expedition_letter_stage(),
        .training_token_equipped = character.training_token_equipped(),
        .star_chart_rubbing_equipped = character.star_chart_rubbing_equipped(),
        .supply_packs = character.supply_packs()};
}

wire::DataReply exchange(
    const PlayerDataConfig& config, Clock::time_point work_deadline,
    wire::DataRequest& request) {
    if (Clock::now() >= work_deadline) unavailable();
    request.set_version(version);
    request.set_uri(config.uri);
    request.set_database(config.database);
    request.set_server_selection_ms(milliseconds(config.options.server_selection_timeout));
    request.set_socket_ms(milliseconds(config.options.socket_timeout));
    request.set_write_concern_ms(milliseconds(config.options.write_concern_timeout));
    request.set_transaction_ms(milliseconds(config.options.transaction_timeout));
    request.set_pool_wait_ms(milliseconds(config.options.pool_wait_timeout));
    request.set_work_deadline_ns(std::chrono::duration_cast<std::chrono::nanoseconds>(
        work_deadline.time_since_epoch()).count());
    const auto bytes = character_worker::exchange(
        request.SerializeAsString(), work_deadline);
    wire::DataReply reply;
    if (!reply.ParseFromString(bytes) || reply.version() != version || !reply.ok())
        unavailable();
    return reply;
}

void report_character(
    wire::DataReply& reply, const std::optional<RealmCharacter>& result) {
    if (result) encode_character(*result, *reply.add_characters());
}

void report_creation(
    wire::DataReply& reply, const CreateCharacterResult& result) {
    switch (result.outcome) {
    case CreateCharacterOutcome::Created:
        reply.set_create_outcome(wire::CREATED);
        encode_character(result.character, *reply.add_characters());
        break;
    case CreateCharacterOutcome::NameTaken:
        reply.set_create_outcome(wire::NAME_TAKEN);
        break;
    case CreateCharacterOutcome::LimitReached:
        reply.set_create_outcome(wire::LIMIT_REACHED);
        break;
    }
}

using WorkerCommand = std::function<void(RealmCharacterStore&, wire::DataReply&)>;

WorkerCommand prepare_command(const wire::DataRequest& request) {
    const auto account = request.account_id();
    const auto realm = request.realm_id();
    const auto character = request.character_id();
    if (request.version() != version || account == 0 || realm == 0 ||
        request.uri().empty() || request.database().empty() ||
        !request.server_selection_ms() || !request.socket_ms() ||
        !request.write_concern_ms() || !request.transaction_ms() ||
        !request.pool_wait_ms() || request.write_concern_ms() > request.socket_ms())
        return {};

    switch (request.command_case()) {
    case wire::DataRequest::kList:
        if (character || !request.list()) return {};
        return [account, realm](auto& store, auto& reply) {
            const auto roster = store.list_characters(account, realm);
            for (const auto& entry : roster.characters)
                encode_character(entry, *reply.add_characters());
            reply.set_last_selected_character_id(roster.last_selected_character_id);
        };
    case wire::DataRequest::kCreate: {
        const auto& create = request.create();
        const auto limit = create.max_characters();
        if (character || create.name().empty() || !limit || limit > max_character_limit)
            return {};
        return [account, realm, name = create.name(), limit](auto& store, auto& reply) {
            report_creation(reply, store.create_character(account, realm, name, limit));
        };
    }
    case wire::DataRequest::kSelectCharacter:
        if (!character || !request.select_character()) return {};
        return [account, realm, character](auto& store, auto& reply) {
            report_character(reply, store.choose_character(account, realm, character));
        };
    case wire::DataRequest::kTrain: {
        if (!character || !request.train().seq()) return {};
        const TrainingWrite write{
            account, realm, character, request.train().seq(), request.train().exp()};
        return [write](auto& store, auto& reply) {
            const auto result = store.record_training(write);
            if (result) {
                reply.set_training_committed(result->committed);
                encode_character(result->character, *reply.add_characters());
            }
        };
    }
    case wire::DataRequest::kDeliverLetter:
        if (!character) return {};
        return [account, realm, character, deliver = request.deliver_letter()](
                   auto& store, auto& reply) {
            report_character(reply, store.update_expedition_letter(
                account, realm, character, deliver));
        };
    case wire::DataRequest::kEquipTrainingToken:
        if (!character) return {};
        return [account, realm, character, equipped = request.equip_training_token()](
                   auto& store, auto& reply) {
            report_character(reply, store.set_training_token_equipped(
                account, realm, character, equipped));
        };
    case wire::DataRequest::kEquipStarChartRubbing:
        if (!character) return {};
        return [account, realm, character, equipped = request.equip_star_chart_rubbing()](
                   auto& store, auto& reply) {
            report_character(reply, store.set_star_chart_rubbing_equipped(
                account, realm, character, equipped));
        };
    case wire::DataRequest::kRedeemSupply:
        if (!character || !request.redeem_supply()) return {};
        return [account, realm, character, target = request.redeem_supply()](
                   auto& store, auto& reply) {
            report_character(reply, store.redeem_camp_supply(
                account, realm, character, target));
        };
    default:
        return {};
    }
}

wire::DataRequest for_character(
    std::uint64_t account, std::uint32_t realm, std::uint64_t character = 0) {
    wire::DataRequest request;
    request.set_account_id(account);
    request.set_realm_id(realm);
    request.set_character_id(character);
    return request;
}

std::optional<RealmCharacter> single_character(const wire::DataReply& reply) {
    if (reply.characters_size() == 0) return std::nullopt;
    if (reply.characters_size() != 1) unavailable();
    return decode_character(reply.characters(0));
}

class IsolatedCharacterStore final : public RealmCharacterStore {
public:
    IsolatedCharacterStore(PlayerDataConfig config, Clock::time_point deadline)
        : config_(std::move(config)), deadline_(deadline) {}

    CharacterRoster list_characters(std::uint64_t account, std::uint32_t realm) const override {
        auto request = for_character(account, realm);
        request.set_list(true);
        const auto reply = exchange(config_, deadline_, request);
        CharacterRoster roster;
        for (const auto& character : reply.characters())
            roster.characters.push_back(decode_character(character));
        roster.last_selected_character_id = reply.last_selected_character_id();
        return roster;
    }

    CreateCharacterResult create_character(
        std::uint64_t account, std::uint32_t realm, std::string_view name,
        std::size_t max_characters) override {
        if (max_characters > max_character_limit) unavailable();
        auto request = for_character(account, realm);
        request.mutable_create()->set_name(std::string(name));
        request.mutable_create()->set_max_characters(static_cast<std::uint32_t>(max_characters));
        const auto reply = exchange(config_, deadline_, request);
        switch (reply.create_outcome()) {
            case wire::CREATED:
                if (reply.characters_size() != 1 || reply.characters(0).name() != name)
                    unavailable();
                return {CreateCharacterOutcome::Created, decode_character(reply.characters(0))};
            case wire::NAME_TAKEN:
                if (reply.characters_size() != 0) unavailable();
                return {CreateCharacterOutcome::NameTaken, {}};
            case wire::LIMIT_REACHED:
                if (reply.characters_size() != 0) unavailable();
                return {CreateCharacterOutcome::LimitReached, {}};
            default:
                unavailable();
        }
    }

    std::optional<RealmCharacter> choose_character(
        std::uint64_t account, std::uint32_t realm, std::uint64_t character) override {
        auto request = for_character(account, realm, character);
        request.set_select_character(true);
        return single_character(exchange(config_, deadline_, request));
    }

    std::optional<TrainingWriteResult> record_training(const TrainingWrite& write) override {
        auto request = for_character(write.account_id, write.realm_id, write.character_id);
        request.mutable_train()->set_seq(write.seq);
        request.mutable_train()->set_exp(write.exp);
        const auto reply = exchange(config_, deadline_, request);
        auto character = single_character(reply);
        if (!character) return std::nullopt;
        return TrainingWriteResult{reply.training_committed(), std::move(*character)};
    }

    std::optional<RealmCharacter> update_expedition_letter(
        std::uint64_t account, std::uint32_t realm, std::uint64_t character, bool deliver) override {
        auto request = for_character(account, realm, character);
        request.set_deliver_letter(deliver);
        return single_character(exchange(config_, deadline_, request));
    }

    std::optional<RealmCharacter> set_training_token_equipped(
        std::uint64_t account, std::uint32_t realm, std::uint64_t character, bool equipped) override {
        auto request = for_character(account, realm, character);
        request.set_equip_training_token(equipped);
        return single_character(exchange(config_, deadline_, request));
    }

    std::optional<RealmCharacter> set_star_chart_rubbing_equipped(
        std::uint64_t account, std::uint32_t realm, std::uint64_t character, bool equipped) override {
        auto request = for_character(account, realm, character);
        request.set_equip_star_chart_rubbing(equipped);
        return single_character(exchange(config_, deadline_, request));
    }

    std::optional<RealmCharacter> redeem_camp_supply(
        std::uint64_t account, std::uint32_t realm, std::uint64_t character,
        std::uint64_t target_count) override {
        auto request = for_character(account, realm, character);
        request.set_redeem_supply(target_count);
        return single_character(exchange(config_, deadline_, request));
    }

private:
    PlayerDataConfig config_;
    Clock::time_point deadline_;
};
}

std::unique_ptr<RealmCharacterStore> isolated_character_store(
    PlayerDataConfig config, Clock::time_point work_deadline) {
    return std::make_unique<IsolatedCharacterStore>(std::move(config), work_deadline);
}

int run_character_worker() noexcept {
    try {
        wire::DataRequest request;
        if (!request.ParseFromString(character_worker::receive_request()))
            return 2;
        const auto command = prepare_command(request);
        if (!command) return 2;
        const auto deadline = Clock::time_point{
            std::chrono::duration_cast<Clock::duration>(
                std::chrono::nanoseconds(request.work_deadline_ns()))};
        const auto now = Clock::now();
        if (deadline <= now || deadline > now + 60s) return 2;
        auto monitor = character_worker::monitor_parent(deadline);
        wire::DataReply reply;
        reply.set_version(version);
        std::optional<MongoPlayerDataStore> store;
        try {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - Clock::now());
            if (remaining <= 0ms) unavailable();
            const auto bound = [&](std::uint32_t configured) {
                return std::min(std::chrono::milliseconds(configured), remaining);
            };
            MongoPlayerDataOptions options;
            options.server_selection_timeout = bound(request.server_selection_ms());
            options.socket_timeout = bound(request.socket_ms());
            options.write_concern_timeout = bound(request.write_concern_ms());
            options.transaction_timeout = bound(request.transaction_ms());
            options.pool_wait_timeout = bound(request.pool_wait_ms());
            store.emplace(PlayerDataConfig{request.uri(), request.database(), options}, deadline);
            if (Clock::now() >= deadline) unavailable();
            command(*store, reply);
            reply.set_ok(true);
        } catch (...) {
            reply.set_ok(false);
        }
        character_worker::send_reply(reply.SerializeAsString(), deadline);
    } catch (...) { return 2; }
}
}
