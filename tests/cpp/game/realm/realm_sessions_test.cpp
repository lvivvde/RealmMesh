#include "realmmesh/game/realm/realm_sessions.hpp"

#include "realmmesh/game/common/edge_protocol.hpp"
#include "realmmesh/game/common/friend_client.hpp"
#include "realmmesh/game/common/realm_protocol.hpp"
#include "realmmesh/game/common/scene_protocol.hpp"
#include "realmmesh/game/realm/training_rule.hpp"
#include "realmmesh/test_support/in_memory_character_store.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;
using realm::game::common::CharacterRoster;
using realm::game::common::CreateCharacterOutcome;
using realm::game::common::CreateCharacterResult;
using realm::game::common::PlayerDataError;
using realm::game::common::RealmCharacter;
using realm::game::common::TrainingWrite;
using realm::game::common::TrainingWriteResult;
using realm::edge::EdgeConnectionId;
using realm::game::realm::RealmConfig;
using realm::game::realm::RealmSessionPhase;
using realm::game::realm::RealmSessions;
using realm::game::realm::TrainingRule;
namespace common = realm::game::common;

class RecordingOutbox final : public realm::game::realm::RealmOutbox {
public:
    struct Sent {
        EdgeConnectionId session;
        std::vector<std::byte> payload;
        std::chrono::steady_clock::time_point sent_at;
    };

    void send(EdgeConnectionId session, std::vector<std::byte> payload) override {
        sent.push_back({session, std::move(payload), std::chrono::steady_clock::now()});
    }
    void close(EdgeConnectionId session) override { closed.insert(session.value); }

    std::vector<Sent> sent;
    std::set<std::uint64_t> closed;
};

const std::filesystem::path shipped_rule =
    std::filesystem::path(REALMMESH_TEST_SOURCE_DIR) / "configs" / "services" /
    "realm" / "training.lua";

constexpr EdgeConnectionId first{1};
constexpr EdgeConnectionId second{2};
constexpr std::uint64_t account = 42;

class RealmSessionsTest : public ::testing::Test {
protected:
    RealmSessionsTest() : rule_(shipped_rule) {}

    [[nodiscard]] RealmSessions& sessions(RealmConfig config = {}) {
        return sessions_with(rule_, config);
    }

    [[nodiscard]] RealmSessions& sessions_with(
        TrainingRule& rule, RealmConfig config = {}) {
        config.training_rule_file = shipped_rule;
        sessions_.emplace(store_, rule, outbox_, config);
        return *sessions_;
    }

    template <typename Message>
    void request(EdgeConnectionId session, const Message& message,
                 std::uint64_t request_id) {
        ASSERT_TRUE(sessions_->handle(session, common::encode(message, request_id)));
    }

    [[nodiscard]] const std::vector<std::byte>& reply(
        EdgeConnectionId session, std::size_t count = 1) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (std::chrono::steady_clock::now() < deadline) {
            sessions_->complete(64);
            const auto replies = for_session(session);
            if (replies.size() >= count) return *replies[count - 1];
            std::this_thread::sleep_for(1ms);
        }
        ADD_FAILURE() << "no reply " << count << " for session "
                      << session.value;
        static const std::vector<std::byte> empty;
        return empty;
    }

    [[nodiscard]] std::vector<const std::vector<std::byte>*> for_session(
        EdgeConnectionId session) const {
        std::vector<const std::vector<std::byte>*> replies;
        for (const auto& sent : outbox_.sent) {
            if (sent.session == session) replies.push_back(&sent.payload);
        }
        return replies;
    }

    [[nodiscard]] static int error_code(const std::vector<std::byte>& payload) {
        const auto error = common::decode_edge_error(payload);
        return error.has_value() ? static_cast<int>(error->code()) : -1;
    }

    [[nodiscard]] std::uint64_t enter_game(EdgeConnectionId session) {
        sessions_->enter(session, account);
        common::CreateCharacter create;
        create.set_name("Ranger");
        request(session, create, 1);
        const auto created =
            common::decode_character_created(reply(session, 1));
        EXPECT_TRUE(created.has_value());
        const auto id = created->character().character_id();
        common::SelectCharacter select;
        select.set_character_id(id);
        request(session, select, 2);
        EXPECT_TRUE(common::decode_character_selected(reply(session, 2)));
        return id;
    }

    realm::test_support::InMemoryCharacterStore store_;
    TrainingRule rule_;
    RecordingOutbox outbox_;
    std::optional<RealmSessions> sessions_;
};

TEST_F(RealmSessionsTest, FriendCommandRequiresSelectionAndDoesNotDependOnScene) {
    auto& realm = sessions();
    common::friend_wire::FriendCommand list;
    list.set_operation(common::friend_wire::LIST_FRIENDS);
    const auto command = common::encode_friend_command(list, 17);
    EXPECT_FALSE(realm.handle(first, command));
    realm.enter(first, account);
    ASSERT_TRUE(realm.handle(first, command));
    EXPECT_EQ(error_code(reply(first)), common::edge_error_phase_mismatch);
    EXPECT_EQ(common::edge_request_id(reply(first)), 17u);
    outbox_.sent.clear();
    static_cast<void>(enter_game(first));
    ASSERT_TRUE(realm.handle(first, command));
    const auto& bytes = reply(first, 3);
    EXPECT_EQ(common::friend_command_result_id(bytes), 17u);
    const auto result = common::decode_friend_command_result(bytes, list.operation());
    ASSERT_TRUE(result);
    EXPECT_EQ(result->status(), common::friend_wire::UNAVAILABLE);
    EXPECT_FALSE(result->outcome_unknown());
    EXPECT_FALSE(realm.handle(first, bytes));
    EXPECT_FALSE(realm.handle(first, common::encode_friend_reply(
        common::friend_result(common::friend_wire::OK), 17)));
    EXPECT_EQ(realm.phase(first), RealmSessionPhase::InGame);
}

TEST_F(RealmSessionsTest, FriendCallsRequireTheCurrentSelectedCharacter) {
    auto& realm = sessions();
    common::friend_wire::FriendRequest inbox;
    inbox.set_operation(common::friend_wire::LIST_REQUESTS);
    const auto prepare = [&](EdgeConnectionId id) {
        return realm.prepare_friend_call(id, inbox, std::chrono::steady_clock::now() + 2s);
    };
    EXPECT_FALSE(prepare(first));
    const auto character = enter_game(first);
    EXPECT_TRUE(prepare(first));
    realm.enter(second, account);
    EXPECT_FALSE(prepare(first));
    EXPECT_FALSE(prepare(second));
    common::SelectCharacter select;
    select.set_character_id(character);
    request(second, select, 3);
    ASSERT_TRUE(common::decode_character_selected(reply(second)));
    EXPECT_TRUE(prepare(second));
    realm.closed(second);
    EXPECT_FALSE(prepare(second));
}

TEST_F(RealmSessionsTest, FriendCallsRejectCallerSuppliedIdentity) {
    auto& realm = sessions();
    static_cast<void>(enter_game(first));
    common::friend_wire::FriendRequest list;
    list.set_operation(common::friend_wire::LIST_BLOCKLIST);
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    list.set_account_id(123);
    EXPECT_FALSE(realm.prepare_friend_call(first, list, deadline));
    list.clear_account_id();
    list.mutable_actor()->set_realm_id(1);
    list.mutable_actor()->set_character_id(7);
    EXPECT_FALSE(realm.prepare_friend_call(first, list, deadline));
}

TEST_F(RealmSessionsTest, SceneWireContractsAreNotHandledBeforeServiceWiring) {
    auto& realm = sessions();
    common::EnterScene enter;
    enter.set_scene_seq(1);
    realm.enter(first, account);
    EXPECT_FALSE(realm.handle(first, common::encode(enter, 1)));
    EXPECT_EQ(realm.phase(first), RealmSessionPhase::Selecting);
    static_cast<void>(enter_game(first));
    const auto count = outbox_.sent.size();
    EXPECT_FALSE(realm.handle(first, common::encode(enter, 3)));
    EXPECT_EQ(outbox_.sent.size(), count);
    EXPECT_EQ(realm.phase(first), RealmSessionPhase::InGame);
}

TEST_F(RealmSessionsTest, NewAccountListsEmptyRosterInSelection) {
    auto& realm = sessions();
    realm.enter(first, account);
    EXPECT_EQ(realm.phase(first), RealmSessionPhase::Selecting);
    request(first, common::ListCharacters{}, 7);
    const auto& payload = reply(first);
    EXPECT_EQ(common::realm_request_id(payload), 7U);
    const auto list = common::decode_character_list(payload);
    ASSERT_TRUE(list.has_value());
    EXPECT_EQ(list->characters_size(), 0);
    EXPECT_EQ(list->last_selected_character_id(), 0U);
}

TEST_F(RealmSessionsTest, ListCarriesLevelAndLastSelected) {
    store_.add(account, {.character_id = 5, .name = "Old", .exp = 250});
    auto& realm = sessions();
    realm.enter(first, account);
    common::SelectCharacter select;
    select.set_character_id(5);
    request(first, select, 1);
    static_cast<void>(reply(first, 1));
    sessions_->closed(first);

    realm.enter(second, account);
    request(second, common::ListCharacters{}, 2);
    const auto list = common::decode_character_list(reply(second));
    ASSERT_TRUE(list.has_value());
    ASSERT_EQ(list->characters_size(), 1);
    EXPECT_EQ(list->characters(0).name(), "Old");
    EXPECT_EQ(list->characters(0).exp(), 250U);
    EXPECT_EQ(list->characters(0).level(), 3U);
    EXPECT_EQ(list->last_selected_character_id(), 5U);
}

TEST_F(RealmSessionsTest, InvalidNameIsRejectedWithoutTouchingStore) {
    auto& realm = sessions();
    realm.enter(first, account);
    common::CreateCharacter create;
    create.set_name(" padded");
    request(first, create, 3);
    EXPECT_EQ(error_code(reply(first)), common::edge_error_invalid_character_name);
    EXPECT_EQ(store_.calls(), 0);
    EXPECT_EQ(realm.phase(first), RealmSessionPhase::Selecting);
}

TEST_F(RealmSessionsTest, CreateMapsTakenNameAndLimit) {
    store_.add(7, {.character_id = 1, .name = "Taken"});
    store_.add(account, {.character_id = 2, .name = "A"});
    store_.add(account, {.character_id = 3, .name = "B"});
    auto& realm = sessions();
    realm.enter(first, account);
    common::CreateCharacter create;
    create.set_name("Taken");
    request(first, create, 1);
    EXPECT_EQ(error_code(reply(first, 1)), common::edge_error_character_name_taken);

    create.set_name("C");
    request(first, create, 2);
    const auto created = common::decode_character_created(reply(first, 2));
    ASSERT_TRUE(created.has_value());
    EXPECT_EQ(created->character().name(), "C");
    EXPECT_EQ(created->character().exp(), 0U);
    EXPECT_EQ(created->character().level(), 1U);

    create.set_name("D");
    request(first, create, 3);
    EXPECT_EQ(
        error_code(reply(first, 3)), common::edge_error_character_limit_reached);
}

TEST_F(RealmSessionsTest, SelectingForeignCharacterIsRejected) {
    store_.add(7, {.character_id = 11, .name = "Foreign"});
    auto& realm = sessions();
    realm.enter(first, account);
    common::SelectCharacter select;
    select.set_character_id(11);
    request(first, select, 4);
    EXPECT_EQ(error_code(reply(first)), common::edge_error_character_not_owned);
    EXPECT_EQ(realm.phase(first), RealmSessionPhase::Selecting);
    EXPECT_EQ(store_.last_selected(account), 0U);
}

TEST_F(RealmSessionsTest, PhaseMismatchKeepsSessionOpen) {
    auto& realm = sessions();
    realm.enter(first, account);
    common::Train train;
    train.set_seq(1);
    request(first, train, 1);
    EXPECT_EQ(error_code(reply(first, 1)), common::edge_error_phase_mismatch);

    common::CreateCharacter create;
    create.set_name("Ranger");
    request(first, create, 2);
    const auto created = common::decode_character_created(reply(first, 2));
    ASSERT_TRUE(created.has_value());
    common::SelectCharacter select;
    select.set_character_id(created->character().character_id());
    request(first, select, 3);
    const auto selected = common::decode_character_selected(reply(first, 3));
    ASSERT_TRUE(selected.has_value());
    EXPECT_EQ(selected->training_seq(), 0U);
    EXPECT_EQ(realm.phase(first), RealmSessionPhase::InGame);
    EXPECT_EQ(store_.last_selected(account), created->character().character_id());

    request(first, common::ListCharacters{}, 4);
    EXPECT_EQ(error_code(reply(first, 4)), common::edge_error_phase_mismatch);
    request(first, select, 5);
    EXPECT_EQ(error_code(reply(first, 5)), common::edge_error_phase_mismatch);
    EXPECT_TRUE(outbox_.closed.empty());
    EXPECT_TRUE(realm.contains(first));
}

TEST_F(RealmSessionsTest, ExpeditionLetterRequiresAnExplicitActionAndSelectedCharacter) {
    sessions().enter(first, account);
    common::ExpeditionLetterRequest letter;
    request(first, letter, 1);
    EXPECT_EQ(error_code(reply(first, 1)), common::edge_error_expedition_letter_unavailable);
    letter.set_action(common::ExpeditionLetterRequest::ACCEPT);
    request(first, letter, 2);
    EXPECT_EQ(error_code(reply(first, 2)), common::edge_error_phase_mismatch);
}

TEST_F(RealmSessionsTest, TrainingTokenEquipmentRequiresASelectedCharacter) {
    sessions().enter(first, account);
    common::SetTrainingTokenEquipped equipment;
    equipment.set_equipped(true);
    request(first, equipment, 1);
    EXPECT_EQ(error_code(reply(first)), common::edge_error_phase_mismatch);
    common::SetStarChartRubbingEquipped rubbing;
    request(first, rubbing, 2);
    EXPECT_EQ(error_code(reply(first, 2)), common::edge_error_equipment_unavailable);
    rubbing.set_equipped(true);
    request(first, rubbing, 3);
    EXPECT_EQ(error_code(reply(first, 3)), common::edge_error_phase_mismatch);
    EXPECT_EQ(store_.calls(), 0);
}

TEST_F(RealmSessionsTest, TrainingTokenEquipmentFollowsTrainingAndAcknowledgesStoredState) {
    static_cast<void>(sessions());
    const auto id = enter_game(first);
    common::SetTrainingTokenEquipped equipment;
    equipment.set_equipped(true);
    request(first, equipment, 3);
    EXPECT_EQ(error_code(reply(first, 3)), common::edge_error_equipment_unavailable);

    common::Train train;
    train.set_seq(1);
    request(first, train, 4);
    request(first, equipment, 5);
    request(first, equipment, 6);
    for (const auto count : {5U, 6U}) {
        const auto& payload = reply(first, count);
        ASSERT_EQ(common::realm_request_id(payload), count);
        const auto result = common::decode_training_token_equipment_result(payload);
        ASSERT_TRUE(result);
        EXPECT_EQ(result->character().character_id(), id);
        EXPECT_EQ(result->character().training_tokens(), 1U);
        EXPECT_TRUE(result->character().training_token_equipped());
    }

    request(first, common::SetTrainingTokenEquipped{}, 7);
    EXPECT_EQ(error_code(reply(first, 7)), common::edge_error_equipment_unavailable);
    EXPECT_TRUE(store_.stored(id)->training_token_equipped);

    equipment.set_equipped(false);
    store_.set_unavailable(true);
    request(first, equipment, 8);
    EXPECT_EQ(error_code(reply(first, 8)), common::edge_error_realm_data_unavailable);
    EXPECT_TRUE(store_.stored(id)->training_token_equipped);
    store_.set_unavailable(false);
    request(first, equipment, 9);
    const auto removed = common::decode_training_token_equipment_result(reply(first, 9));
    ASSERT_TRUE(removed);
    EXPECT_FALSE(removed->character().training_token_equipped());
    EXPECT_EQ(removed->character().training_tokens(), 1U);
    EXPECT_FALSE(store_.stored(id)->training_token_equipped);
}

TEST_F(RealmSessionsTest, StarChartRubbingRequiresDeliveryAndSharesTheAccessorySlot) {
    constexpr std::uint64_t id = 71;
    store_.add(account, {.character_id = id, .name = "Courier", .training_tokens = 1,
                         .expedition_letter_stage = 1, .training_token_equipped = true});
    sessions().enter(first, account);
    common::SelectCharacter select;
    select.set_character_id(id);
    request(first, select, 1);
    ASSERT_TRUE(common::decode_character_selected(reply(first, 1)));

    common::SetStarChartRubbingEquipped rubbing;
    rubbing.set_equipped(true);
    request(first, rubbing, 2);
    EXPECT_EQ(error_code(reply(first, 2)), common::edge_error_equipment_unavailable);
    ASSERT_TRUE(store_.stored(id)->training_token_equipped);
    ASSERT_TRUE(store_.update_expedition_letter(account, 1, id, true));

    request(first, rubbing, 3);
    common::SetTrainingTokenEquipped token;
    token.set_equipped(false);
    request(first, token, 4);
    const auto& equipped_payload = reply(first, 3);
    EXPECT_EQ(common::realm_request_id(equipped_payload), 3U);
    const auto equipped = common::decode_star_chart_rubbing_equipment_result(equipped_payload);
    ASSERT_TRUE(equipped);
    EXPECT_EQ(equipped->character().character_id(), id);
    EXPECT_EQ(equipped->character().expedition_letter_stage(), 2U);
    EXPECT_TRUE(equipped->character().star_chart_rubbing_equipped());
    EXPECT_FALSE(equipped->character().training_token_equipped());
    const auto unchanged = common::decode_training_token_equipment_result(reply(first, 4));
    ASSERT_TRUE(unchanged);
    EXPECT_TRUE(unchanged->character().star_chart_rubbing_equipped());

    token.set_equipped(true);
    request(first, token, 5);
    const auto swapped = common::decode_training_token_equipment_result(reply(first, 5));
    ASSERT_TRUE(swapped);
    EXPECT_TRUE(swapped->character().training_token_equipped());
    EXPECT_FALSE(swapped->character().star_chart_rubbing_equipped());
}

class RealmPartyTest : public RealmSessionsTest {
protected:
    using Command = common::PartyCommand;
    using State = common::PartyState;
    static constexpr EdgeConnectionId third{3};

    void SetUp() override {
        static_cast<void>(sessions());
        for (const auto connection : {first, second, third}) {
            const auto owner = 100 + connection.value;
            const auto character = 200 + connection.value;
            store_.add(owner, {.character_id = character,
                               .name = "Hero" + std::to_string(connection.value)});
            sessions_->enter(connection, owner);
            common::SelectCharacter select;
            select.set_character_id(character);
            request(connection, select, 1);
        }
    }

    // 第一次 GET 可与选角流水发送；读取本次请求号，跳过先抵达的选角回包。
    std::vector<std::byte> act(EdgeConnectionId id, Command::Action action,
                               std::uint64_t target = 0, std::uint64_t relation = 0) {
        Command command;
        command.set_action(action);
        command.set_target_character_id(target);
        command.set_relation_id(relation);
        const auto request_id = ++request_id_;
        auto count = for_session(id).size();
        request(id, command, request_id);
        for (;;) {
            const auto& result = reply(id, ++count);
            if (result.empty() || common::realm_request_id(result) == request_id ||
                common::edge_request_id(result) == request_id) return result;
        }
    }

    State state(EdgeConnectionId id, Command::Action action = Command::GET,
                std::uint64_t target = 0, std::uint64_t relation = 0) {
        auto response = common::decode_party_state(act(id, action, target, relation));
        EXPECT_TRUE(response);
        return response.value_or(State{});
    }

    State latest_change(EdgeConnectionId id) {
        const auto messages = for_session(id);
        EXPECT_FALSE(messages.empty());
        if (messages.empty()) return {};
        const auto& last = *messages.back();
        EXPECT_EQ(common::realm_request_id(last), 0U);
        const auto update = common::decode_party_changed(last);
        EXPECT_TRUE(update);
        return update.value_or(State{});
    }

private:
    std::uint64_t request_id_{1};
};

TEST_F(RealmPartyTest, OnlySubscribedPartnersCanFormAndLeaveTheSameRelation) {
    constexpr int unavailable = common::edge_error_party_unavailable;
    EXPECT_EQ(state(first).status(), State::SOLO);
    static_cast<void>(reply(second));  // 已选角的旧客户端没有订阅组队。
    EXPECT_EQ(error_code(act(first, Command::INVITE, 202)), unavailable);
    EXPECT_EQ(for_session(second).size(), 1U);
    EXPECT_EQ(error_code(act(second, Command::INVITE, 201)), unavailable);
    EXPECT_EQ(state(second).status(), State::SOLO);
    EXPECT_EQ(state(third).status(), State::SOLO);
    EXPECT_EQ(error_code(act(first, Command::GET, 201)), unavailable);
    EXPECT_EQ(error_code(act(first, Command::INVITE, 201)), unavailable);
    EXPECT_EQ(error_code(act(first, Command::INVITE, 202, 7)), unavailable);

    const auto offered = state(first, Command::INVITE, 202);
    const auto relation = offered.relation_id();
    ASSERT_NE(relation, 0U);
    EXPECT_EQ(offered.status(), State::OUTGOING);
    EXPECT_EQ(offered.peer_character_id(), 202U);
    EXPECT_EQ(offered.peer_name(), "Hero2");
    const auto incoming = latest_change(second);
    EXPECT_EQ(incoming.status(), State::INCOMING);
    EXPECT_EQ(incoming.relation_id(), relation);
    EXPECT_EQ(incoming.peer_character_id(), 201U);
    EXPECT_EQ(incoming.peer_name(), "Hero1");
    EXPECT_EQ(error_code(act(third, Command::ACCEPT, 0, relation)), unavailable);
    EXPECT_EQ(error_code(act(third, Command::INVITE, 202)), unavailable);
    EXPECT_EQ(error_code(act(first, Command::ACCEPT, 0, relation)), unavailable);
    EXPECT_EQ(error_code(act(second, Command::CANCEL, 0, relation)), unavailable);
    EXPECT_EQ(error_code(act(second, Command::ACCEPT, 201, relation)), unavailable);
    EXPECT_EQ(state(second).status(), State::INCOMING);

    EXPECT_EQ(state(second, Command::ACCEPT, 0, relation).status(), State::GROUPED);
    EXPECT_EQ(latest_change(first).status(), State::GROUPED);
    EXPECT_EQ(error_code(act(second, Command::ACCEPT, 0, relation)), unavailable);
    EXPECT_EQ(error_code(act(first, Command::CANCEL, 0, relation)), unavailable);
    EXPECT_EQ(state(first, Command::LEAVE, 0, relation).status(), State::SOLO);
    EXPECT_EQ(latest_change(second).peer_character_id(), 0U);
    EXPECT_EQ(state(second).relation_id(), 0U);

    const auto next = state(second, Command::INVITE, 201).relation_id();
    ASSERT_NE(next, relation);
    EXPECT_EQ(error_code(act(first, Command::DECLINE, 0, relation)), unavailable);
    EXPECT_EQ(state(first, Command::DECLINE, 0, next).status(), State::SOLO);
    EXPECT_EQ(latest_change(second).status(), State::SOLO);
    const auto cancelled = state(first, Command::INVITE, 202).relation_id();
    EXPECT_EQ(state(first, Command::CANCEL, 0, cancelled).status(), State::SOLO);
    EXPECT_EQ(latest_change(second).status(), State::SOLO);
}

TEST_F(RealmPartyTest, ClosingOrDisplacingEitherMemberClearsOnlyTheOriginalPair) {
    static_cast<void>(state(first));
    static_cast<void>(state(second));
    static_cast<void>(state(third));
    const auto relation = state(first, Command::INVITE, 202).relation_id();
    EXPECT_EQ(state(second, Command::ACCEPT, 0, relation).status(), State::GROUPED);
    const EdgeConnectionId replacement{4};
    sessions_->enter(replacement, 101);  // 同账号顶替已组队的角色。
    EXPECT_EQ(outbox_.closed.count(first.value), 1U);
    EXPECT_EQ(latest_change(second).status(), State::SOLO);
    EXPECT_EQ(error_code(act(replacement, Command::GET)), common::edge_error_phase_mismatch);
    common::SelectCharacter select;
    select.set_character_id(201);
    request(replacement, select, 20);
    EXPECT_EQ(state(replacement).status(), State::SOLO);

    const auto next = state(third, Command::INVITE, 202).relation_id();
    sessions_->closed(first);  // 旧连接的迟到关闭不应解散后来的邀请。
    EXPECT_EQ(state(second).relation_id(), next);
    sessions_->closed(second);
    EXPECT_EQ(latest_change(third).status(), State::SOLO);
    EXPECT_EQ(error_code(act(replacement, Command::INVITE, 202)),
              common::edge_error_party_unavailable);
}

TEST_F(RealmSessionsTest, TrainingFollowsTheSeqProtocol) {
    static_cast<void>(sessions());
    const auto id = enter_game(first);

    common::Train train;
    train.set_seq(1);
    request(first, train, 3);
    auto result = common::decode_train_result(reply(first, 3));
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->character_id(), id);
    EXPECT_EQ(result->exp(), 10U);
    EXPECT_EQ(result->level(), 1U);
    EXPECT_EQ(result->seq(), 1U);
    EXPECT_FALSE(result->replayed());
    EXPECT_EQ(store_.stored(id)->exp, 10U);

    request(first, train, 4);
    result = common::decode_train_result(reply(first, 4));
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->exp(), 10U);
    EXPECT_EQ(result->seq(), 1U);
    EXPECT_TRUE(result->replayed());
    EXPECT_EQ(store_.stored(id)->exp, 10U);

    train.set_seq(3);
    request(first, train, 5);
    EXPECT_EQ(error_code(reply(first, 5)), common::edge_error_invalid_training_seq);
    train.set_seq(0);
    request(first, train, 6);
    EXPECT_EQ(error_code(reply(first, 6)), common::edge_error_invalid_training_seq);

    train.set_seq(2);
    request(first, train, 7);
    result = common::decode_train_result(reply(first, 7));
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->exp(), 20U);
    EXPECT_EQ(result->seq(), 2U);
}

TEST_F(RealmSessionsTest, SeqZeroBeforeAnyTrainingReplaysCurrentState) {
    static_cast<void>(sessions());
    const auto id = enter_game(first);

    common::Train train;
    train.set_seq(0);
    request(first, train, 3);
    const auto result = common::decode_train_result(reply(first, 3));
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->exp(), 0U);
    EXPECT_EQ(result->level(), 1U);
    EXPECT_EQ(result->seq(), 0U);
    EXPECT_TRUE(result->replayed());
    EXPECT_EQ(store_.stored(id)->exp, 0U);
}

TEST_F(RealmSessionsTest, MaxLevelRejectsTraining) {
    store_.add(account, {.character_id = 5, .name = "Max", .exp = 900,
                         .last_training_seq = 90});
    auto& realm = sessions();
    realm.enter(first, account);
    common::SelectCharacter select;
    select.set_character_id(5);
    request(first, select, 1);
    const auto selected = common::decode_character_selected(reply(first, 1));
    ASSERT_TRUE(selected.has_value());
    EXPECT_EQ(selected->character().level(), 10U);
    EXPECT_EQ(selected->training_seq(), 90U);

    common::Train train;
    train.set_seq(91);
    request(first, train, 2);
    EXPECT_EQ(error_code(reply(first, 2)), common::edge_error_max_level);
    EXPECT_EQ(store_.stored(5)->last_training_seq, 90U);
}

TEST_F(RealmSessionsTest, PipelinedRequestsRunInArrivalOrder) {
    auto& realm = sessions();
    realm.enter(first, account);
    store_.add(account, {.character_id = 5, .name = "Hero"});
    common::SelectCharacter select;
    select.set_character_id(5);
    common::Train train;
    train.set_seq(1);
    request(first, select, 1);
    request(first, train, 2);
    EXPECT_TRUE(common::decode_character_selected(reply(first, 1)));
    const auto result = common::decode_train_result(reply(first, 2));
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->exp(), 10U);
}

TEST_F(RealmSessionsTest, DisplacementNotifiesAndClosesOldSession) {
    static_cast<void>(sessions());
    const auto id = enter_game(first);

    store_.close_gate();
    common::Train train;
    train.set_seq(1);
    request(first, train, 3);
    sessions_->enter(second, account);
    EXPECT_FALSE(sessions_->contains(first));
    EXPECT_EQ(outbox_.closed.count(first.value), 1U);
    const auto replies = for_session(first);
    ASSERT_EQ(replies.size(), 3U);
    EXPECT_TRUE(common::decode_realm_session_displaced(*replies[2]));
    EXPECT_EQ(common::realm_request_id(*replies[2]), 0U);
    EXPECT_EQ(sessions_->phase(second), RealmSessionPhase::Selecting);

    store_.open_gate();
    request(second, common::ListCharacters{}, 1);
    const auto list = common::decode_character_list(reply(second, 1));
    ASSERT_TRUE(list.has_value());
    ASSERT_EQ(list->characters_size(), 1);
    EXPECT_EQ(store_.stored(id)->exp, 10U);
    EXPECT_EQ(for_session(first).size(), 3U);
}

TEST_F(RealmSessionsTest, AClosedSessionCannotPublishIntoANewSelection) {
    RealmConfig config;
    config.data_workers = 1;
    auto& realm = sessions(config);
    realm.enter(first, account);
    store_.close_gate();
    request(first, common::ListCharacters{}, 11);
    realm.closed(first);
    realm.enter(first, account);
    request(first, common::ListCharacters{}, 12);
    store_.open_gate();
    const auto& roster = reply(first);
    EXPECT_EQ(common::realm_request_id(roster), 12U);
    EXPECT_TRUE(common::decode_character_list(roster));
    EXPECT_EQ(for_session(first).size(), 1U);
}

TEST_F(RealmSessionsTest, CancellingExpiredTrainingUnblocksReplacementSelection) {
    RealmConfig config;
    config.data_workers = 1;
    config.data_capacity = 2;
    config.data_request_timeout = 150ms;
    config.data_cleanup_reserve = 30ms;
    auto& realm = sessions(config);
    const auto character = enter_game(first);
    const EdgeConnectionId busy{3};
    realm.enter(busy, 43);
    store_.pause_next_call();
    request(busy, common::ListCharacters{}, 1);
    if (!store_.wait_for_paused_call(2s)) {
        store_.open_gate();
        FAIL() << "roster request did not reach the store";
    }
    common::Train train;
    train.set_seq(1);
    request(first, train, 3);
    realm.enter(second, account);
    std::this_thread::sleep_for(config.data_request_timeout);
    common::SelectCharacter select;
    select.set_character_id(character);
    request(second, select, 4);
    realm.complete(64);
    store_.open_gate();
    const auto selected = common::decode_character_selected(reply(second));
    ASSERT_TRUE(selected);
    EXPECT_EQ(selected->training_seq(), 0U);
    EXPECT_EQ(selected->character().training_tokens(), 0U);
    EXPECT_EQ(for_session(first).size(), 3U);
    EXPECT_EQ(for_session(second).size(), 1U);
}

TEST_F(RealmSessionsTest, ReplacementSelectWaitsForTrainingRewardAndSequence) {
    RealmConfig config;
    config.data_workers = 2;
    auto& realm = sessions(config);
    const auto character_id = enter_game(first);

    common::Train train;
    train.set_seq(1);
    store_.pause_next_call();
    request(first, train, 3);
    if (!store_.wait_for_paused_call(5s)) {
        store_.open_gate();
        FAIL() << "training write did not enter the store";
    }

    realm.enter(second, account);
    common::SelectCharacter select;
    select.set_character_id(character_id);
    request(second, select, 1);
    // 让另一账号的读取在空闲 worker 上执行完，确认同角色选角在等旧写。
    const EdgeConnectionId peer{3};
    realm.enter(peer, 43);
    request(peer, common::ListCharacters{}, 1);
    const auto peer_list = common::decode_character_list(reply(peer));
    const bool selected_early = !for_session(second).empty();
    store_.open_gate();
    ASSERT_TRUE(peer_list);
    EXPECT_FALSE(selected_early);

    const auto selected = common::decode_character_selected(reply(second));
    ASSERT_TRUE(selected);
    EXPECT_EQ(selected->training_seq(), 1U);
    EXPECT_EQ(selected->character().training_tokens(), 1U);
    request(second, train, 2);
    const auto replay = common::decode_train_result(reply(second, 2));
    ASSERT_TRUE(replay);
    EXPECT_TRUE(replay->replayed());
    EXPECT_EQ(replay->training_tokens(), 1U);
}

TEST_F(RealmSessionsTest, ReplacementSelectSeesPriorEquipmentWriteAndReportsItToParty) {
    RealmConfig config;
    config.data_workers = 2;
    auto& realm = sessions(config);
    store_.add(account, {.character_id = 5, .name = "Ranger", .training_tokens = 1});
    store_.add(43, {.character_id = 6, .name = "Scout"});
    realm.enter(first, account);
    common::SelectCharacter select;
    select.set_character_id(5);
    request(first, select, 1);
    ASSERT_TRUE(common::decode_character_selected(reply(first)));

    common::SetTrainingTokenEquipped equip;
    equip.set_equipped(true);
    store_.pause_next_call();
    request(first, equip, 2);
    if (!store_.wait_for_paused_call(5s)) {
        store_.open_gate();
        FAIL() << "equipment write did not enter the store";
    }

    realm.enter(second, account);
    request(second, select, 3);
    const EdgeConnectionId replacement{4};
    realm.enter(replacement, account);
    request(replacement, select, 4);
    // 第一条写仍占一个 worker。另一账号选角已由另一个 worker 完成时，
    // FIFO 中更早的同角色选角若越过旧写，此时就已读到了旧饰品。
    const EdgeConnectionId peer{3};
    realm.enter(peer, 43);
    select.set_character_id(6);
    request(peer, select, 5);
    const auto healthy = common::decode_character_selected(reply(peer));
    const bool selected_early = !for_session(replacement).empty();
    store_.open_gate();
    ASSERT_TRUE(healthy);
    EXPECT_FALSE(selected_early);
    const auto selected = common::decode_character_selected(reply(replacement));
    ASSERT_TRUE(selected);
    EXPECT_TRUE(selected->character().training_token_equipped());

    common::PartyCommand party;
    party.set_action(common::PartyCommand::GET);
    request(peer, party, 6);
    ASSERT_TRUE(common::decode_party_state(reply(peer, 2)));
    request(replacement, party, 7);
    ASSERT_TRUE(common::decode_party_state(reply(replacement, 2)));
    party.set_action(common::PartyCommand::INVITE);
    party.set_target_character_id(6);
    request(replacement, party, 8);
    const auto incoming = common::decode_party_changed(reply(peer, 3));
    ASSERT_TRUE(incoming);
    party.set_action(common::PartyCommand::ACCEPT);
    party.clear_target_character_id();
    party.set_relation_id(incoming->relation_id());
    request(peer, party, 9);
    const auto grouped = common::decode_party_state(reply(peer, 4));
    ASSERT_TRUE(grouped);
    EXPECT_EQ(grouped->peer_character_id(), 5U);
    EXPECT_EQ(grouped->peer_accessory(), common::PartyState::TRAINING_TOKEN);
}

TEST_F(RealmSessionsTest, UnavailableDataKeepsSessionOpen) {
    auto& realm = sessions();
    realm.enter(first, account);
    store_.set_unavailable(true);
    request(first, common::ListCharacters{}, 1);
    EXPECT_EQ(
        error_code(reply(first, 1)), common::edge_error_realm_data_unavailable);
    store_.set_unavailable(false);
    request(first, common::ListCharacters{}, 2);
    EXPECT_TRUE(common::decode_character_list(reply(first, 2)));
    EXPECT_TRUE(outbox_.closed.empty());
}

TEST_F(RealmSessionsTest, FullDataPoolThrottlesWithRetryAfter) {
    RealmConfig config;
    config.data_workers = 1;
    config.data_capacity = 1;
    config.retry_after = 3s;
    auto& realm = sessions(config);
    realm.enter(first, account);
    realm.enter(second, 43);
    store_.close_gate();
    request(first, common::ListCharacters{}, 1);
    request(second, common::ListCharacters{}, 2);
    const auto& throttled = reply(second, 1);
    const auto error = common::decode_edge_error(throttled);
    ASSERT_TRUE(error.has_value());
    EXPECT_EQ(error->code(), static_cast<std::uint32_t>(common::edge_error_throttled));
    EXPECT_EQ(error->retry_after_seconds(), 3U);
    store_.open_gate();
    EXPECT_TRUE(common::decode_character_list(reply(first, 1)));
    EXPECT_TRUE(realm.contains(second));
}

TEST_F(RealmSessionsTest, OverlongPerSessionBacklogIsThrottled) {
    RealmConfig config;
    config.max_pending_per_session = 2;
    auto& realm = sessions(config);
    realm.enter(first, account);
    store_.close_gate();
    request(first, common::ListCharacters{}, 1);
    request(first, common::ListCharacters{}, 2);
    request(first, common::ListCharacters{}, 3);
    EXPECT_EQ(error_code(reply(first, 1)), common::edge_error_throttled);
    EXPECT_EQ(common::edge_request_id(reply(first, 1)), 3U);
    store_.open_gate();
    EXPECT_EQ(common::realm_request_id(reply(first, 2)), 1U);
    EXPECT_EQ(common::realm_request_id(reply(first, 3)), 2U);
}

TEST_F(RealmSessionsTest, RuleErrorsAnswerUnavailableAndKeepSession) {
    const auto path = std::filesystem::temp_directory_path() /
                      "realm_sessions_faulty_rule.lua";
    std::ofstream(path) << R"lua(
return {
    level = function(exp)
        if exp >= 500 then error("level boom") end
        return 1
    end,
    train = function(exp)
        if exp >= 10 then error("train boom") end
        return exp + 10
    end,
}
)lua";
    TrainingRule faulty(path);
    std::filesystem::remove(path);
    auto& realm = sessions_with(faulty);
    store_.add(account, {.character_id = 5, .name = "Broken", .exp = 500});
    const auto id = enter_game(first);

    realm.enter(second, account);
    common::SelectCharacter select;
    select.set_character_id(5);
    request(second, select, 1);
    EXPECT_EQ(
        error_code(reply(second, 1)), common::edge_error_realm_data_unavailable);
    EXPECT_EQ(realm.phase(second), RealmSessionPhase::Selecting);

    select.set_character_id(id);
    request(second, select, 2);
    EXPECT_TRUE(common::decode_character_selected(reply(second, 2)));
    common::Train train;
    train.set_seq(1);
    request(second, train, 3);
    EXPECT_TRUE(common::decode_train_result(reply(second, 3)));
    train.set_seq(2);
    request(second, train, 4);
    EXPECT_EQ(
        error_code(reply(second, 4)), common::edge_error_realm_data_unavailable);
    EXPECT_TRUE(realm.contains(second));
    EXPECT_EQ(store_.stored(id)->exp, 10U);
}

TEST_F(RealmSessionsTest, ANewArrivalReclaimsExpiredCapacityBeforeThrottle) {
    RealmConfig config;
    config.data_workers = 1;
    config.data_capacity = 2;
    config.max_pending_per_session = 1;
    config.data_request_timeout = 150ms;
    config.data_cleanup_reserve = 30ms;
    auto& realm = sessions(config);
    realm.enter(first, account);
    realm.enter(second, 43);
    store_.pause_next_call();
    request(first, common::ListCharacters{}, 1);
    if (!store_.wait_for_paused_call(2s)) {
        store_.open_gate();
        FAIL() << "roster request did not reach the store";
    }
    common::CreateCharacter create;
    create.set_name("Expired");
    const auto start = std::chrono::steady_clock::now();
    request(second, create, 2);
    std::this_thread::sleep_until(start + config.data_request_timeout);
    request(second, common::ListCharacters{}, 3);
    store_.open_gate();
    const auto& expired = reply(second);
    EXPECT_EQ(common::edge_request_id(expired), 2U);
    EXPECT_EQ(error_code(expired), common::edge_error_realm_data_unavailable);
    const auto sent_after = outbox_.sent.front().sent_at - start;
    RecordProperty("queued_outbox_us",
        std::chrono::duration_cast<std::chrono::microseconds>(sent_after).count());
    EXPECT_LT(sent_after, 400ms);
    const auto roster = common::decode_character_list(reply(second, 2));
    ASSERT_TRUE(roster);
    EXPECT_TRUE(roster->characters().empty());
    EXPECT_EQ(for_session(second).size(), 2U);
}

TEST_F(RealmSessionsTest, InGameCreateKeepsPhaseErrorDuringPendingTraining) {
    RealmConfig config;
    config.data_workers = 1;
    config.data_request_timeout = 40ms;
    config.data_cleanup_reserve = 10ms;
    auto& realm = sessions(config);
    realm.enter(first, account);
    store_.add(account, {.character_id = 5, .name = "Ranger"});
    common::SelectCharacter select;
    select.set_character_id(5);
    request(first, select, 1);
    ASSERT_TRUE(common::decode_character_selected(reply(first)));
    store_.pause_next_call();
    common::Train train;
    train.set_seq(1);
    request(first, train, 2);
    if (!store_.wait_for_paused_call(2s)) {
        store_.open_gate();
        FAIL() << "training did not reach the store";
    }
    common::CreateCharacter create;
    create.set_name("Second");
    request(first, create, 3);
    EXPECT_EQ(for_session(first).size(), 2U);
    const auto rejected = reply(first, 2);
    store_.open_gate();
    EXPECT_EQ(common::edge_request_id(rejected), 3u);
    EXPECT_EQ(error_code(rejected), common::edge_error_phase_mismatch);
    EXPECT_TRUE(common::decode_train_result(reply(first, 3)));
    EXPECT_EQ(sessions_->phase(first), RealmSessionPhase::InGame);
}

TEST_F(RealmSessionsTest, ExpiredCreatesLeaveBothQueuesWithoutStartingDatabaseWork) {
    RealmConfig config;
    config.data_workers = 1;
    config.data_request_timeout = 40ms;
    config.data_cleanup_reserve = 10ms;
    auto& realm = sessions(config);
    realm.enter(first, account);
    realm.enter(second, 43);
    store_.pause_next_call();
    request(first, common::ListCharacters{}, 1);
    if (!store_.wait_for_paused_call(2s)) {
        store_.open_gate();
        FAIL() << "roster request did not reach the store";
    }
    common::CreateCharacter create;
    create.set_name("Expired");
    request(first, create, 2);
    request(second, create, 3);
    const auto first_reply = reply(first);
    const auto second_reply = reply(second);
    store_.open_gate();
    EXPECT_EQ(error_code(first_reply), common::edge_error_realm_data_unavailable);
    EXPECT_EQ(common::edge_request_id(first_reply), 2U);
    EXPECT_EQ(error_code(second_reply), common::edge_error_realm_data_unavailable);
    EXPECT_EQ(common::edge_request_id(second_reply), 3U);
    EXPECT_TRUE(common::decode_character_list(reply(first, 2)));
    sessions_.reset();
}

TEST_F(RealmSessionsTest, NonRealmOrServerMessagesAreNotHandled) {
    auto& realm = sessions();
    realm.enter(first, account);
    EXPECT_FALSE(realm.handle(first, common::encode(common::HeartbeatRequest{}, 1)));
    EXPECT_FALSE(realm.handle(first, common::encode(common::CharacterList{}, 1)));
    EXPECT_FALSE(realm.handle(second, common::encode(common::ListCharacters{}, 1)));
    std::vector<std::byte> garbage(3, std::byte{0x7F});
    EXPECT_FALSE(realm.handle(first, garbage));
}

}
