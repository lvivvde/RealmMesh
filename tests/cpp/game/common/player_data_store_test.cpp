#include "realmmesh/game/common/player_data_store.hpp"

#include "realmmesh/test_support/mongod_process.hpp"
#include "realmmesh/test_support/temporary_directory.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <future>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace realm::game::common {
namespace {

using namespace std::chrono_literals;

class PlayerDataStoreTest : public ::testing::Test {
protected:
    void TearDown() override { mongod_.drop_database(database_); }

    [[nodiscard]] MongoPlayerDataStore open_store(
        MongoPlayerDataOptions options = {}) const {
        return MongoPlayerDataStore(mongod_.uri(), database_, std::move(options));
    }

    [[nodiscard]] std::filesystem::path write_accounts(
        std::string_view contents) const {
        const auto path = directory_.path() / "accounts.lua";
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        stream << contents;
        return path;
    }

    [[nodiscard]] std::string stored_credential_hash(
        std::string_view account) const {
        return mongod_.eval(
            database_,
            "print(db.accounts.findOne({account_name: '" +
                std::string(account) + "'}).credential_hash)");
    }

    [[nodiscard]] std::string stored_character_field(
        std::uint64_t character_id, std::string_view field) const {
        return mongod_.eval(
            database_,
            "print(db.characters.findOne({_id: NumberLong('" +
                std::to_string(static_cast<std::int64_t>(character_id)) +
                "')})." + std::string(field) + ".toString())");
    }

    void provision_player(std::uint64_t account_id, std::string name) {
        auto store = open_store();
        store.provision_account(AccountProvisioning{
            .account_id = account_id,
            .account_name = std::move(name),
            .credential = "secret",
            .whitelisted = true,
        });
    }

    test_support::MongodProcess& mongod_{test_support::MongodProcess::shared()};
    std::string database_{test_support::MongodProcess::fresh_database()};
    test_support::TemporaryDirectory directory_{"player-data-store-test-"};
};

TEST_F(PlayerDataStoreTest, PersistsAccountAndSelectedCharacterAcrossReconnect) {
    {
        auto store = open_store();
        store.provision_account(AccountProvisioning{
            .account_id = 42,
            .account_name = "player",
            .credential = "secret",
            .whitelisted = true,
        });
        store.provision_character(CharacterRecord{
            .character_id = 7001,
            .account_id = 42,
            .realm_id = 1,
            .name = "Ranger",
            .revision = 3,
        });
        store.select_character(42, 7001);
    }

    auto reopened = open_store();
    const auto account = reopened.authenticate("player", "secret");
    ASSERT_TRUE(account.has_value());
    EXPECT_EQ(account->account_id, 42U);
    EXPECT_FALSE(account->banned);
    EXPECT_TRUE(account->whitelisted);

    const auto facts = reopened.login_facts(42);
    ASSERT_TRUE(facts.has_value());
    EXPECT_EQ(facts->account_id, 42U);

    const auto roster = reopened.list_characters(42, 1);
    ASSERT_EQ(roster.characters.size(), 1U);
    EXPECT_EQ(roster.characters[0].name, "Ranger");
    EXPECT_EQ(roster.last_selected_character_id, 7001U);
    EXPECT_EQ(stored_character_field(7001, "revision"), "3");
    EXPECT_FALSE(reopened.realm_character(43, 1, 7001).has_value());
    EXPECT_FALSE(reopened.realm_character(42, 2, 7001).has_value());
}

TEST_F(PlayerDataStoreTest, CommittedAccessUpdatesAreVisibleToOtherStores) {
    auto writer = open_store();
    writer.provision_account(AccountProvisioning{
        .account_id = 42,
        .account_name = "player",
        .credential = "secret",
        .whitelisted = true,
    });
    writer.provision_character(CharacterRecord{
        .character_id = 7001,
        .account_id = 42,
        .realm_id = 1,
        .name = "Ranger",
    });
    writer.select_character(42, 7001);

    auto reader = open_store();
    ASSERT_TRUE(reader.login_facts(42).has_value());

    writer.set_account_access(42, true, true);
    const auto banned = reader.authenticate("player", "secret");
    ASSERT_TRUE(banned.has_value());
    EXPECT_TRUE(banned->banned);
    EXPECT_FALSE(reader.login_facts(42).has_value());

    writer.set_account_access(42, false, false);
    const auto outside = reader.authenticate("player", "secret");
    ASSERT_TRUE(outside.has_value());
    EXPECT_FALSE(outside->whitelisted);
    EXPECT_FALSE(reader.login_facts(42).has_value());
}

TEST_F(PlayerDataStoreTest, PreservesFullUnsignedDomainIds) {
    constexpr std::uint64_t account_id = 0xF000'0000'0000'0001ULL;
    constexpr std::uint64_t character_id = 0xE000'0000'0000'0002ULL;
    auto store = open_store();
    store.provision_account(AccountProvisioning{
        .account_id = account_id,
        .account_name = "wide-id",
        .credential = "secret",
        .whitelisted = true,
    });
    store.provision_character(CharacterRecord{
        .character_id = character_id,
        .account_id = account_id,
        .realm_id = 1,
        .name = "Wide",
    });
    store.select_character(account_id, character_id);

    const auto authenticated = store.authenticate("wide-id", "secret");
    ASSERT_TRUE(authenticated.has_value());
    EXPECT_EQ(authenticated->account_id, account_id);
    const auto facts = store.login_facts(account_id);
    ASSERT_TRUE(facts.has_value());
    EXPECT_EQ(facts->account_id, account_id);
    EXPECT_EQ(
        store.list_characters(account_id, 1).last_selected_character_id,
        character_id);
    EXPECT_TRUE(store.realm_character(account_id, 1, character_id).has_value());
}

TEST_F(PlayerDataStoreTest, RejectsSelectingCharacterOwnedByAnotherAccount) {
    auto store = open_store();
    store.provision_account(AccountProvisioning{
        .account_id = 42,
        .account_name = "player",
        .credential = "secret",
        .whitelisted = true,
    });
    store.provision_account(AccountProvisioning{
        .account_id = 43,
        .account_name = "other",
        .credential = "secret",
        .whitelisted = true,
    });
    store.provision_character(CharacterRecord{
        .character_id = 7001,
        .account_id = 43,
        .realm_id = 1,
        .name = "Other",
    });

    EXPECT_THROW(store.select_character(42, 7001), PlayerDataError);
    EXPECT_EQ(store.list_characters(42, 1).last_selected_character_id, 0U);
}

TEST_F(PlayerDataStoreTest, BootstrapsLegacyConfigOnlyWhenDatabaseIsEmpty) {
    const auto accounts = directory_.path() / "accounts.lua";
    {
        std::ofstream stream(accounts, std::ios::binary);
        stream << R"lua(
return {
    accounts = {
        { account = "player", credential = "secret", account_id = 42,
          whitelisted = true },
    },
}
)lua";
    }

    auto store = open_store();
    EXPECT_TRUE(store.bootstrap_from_lua(accounts));
    ASSERT_TRUE(store.authenticate("player", "secret").has_value());
    ASSERT_TRUE(store.login_facts(42).has_value());
    const auto roster = store.list_characters(42, 1);
    ASSERT_EQ(roster.characters.size(), 1U);
    EXPECT_EQ(roster.characters[0].character_id, 42U);
    EXPECT_EQ(roster.characters[0].name, "player");
    EXPECT_EQ(roster.characters[0].exp, 0U);
    EXPECT_EQ(roster.characters[0].last_training_seq, 0U);
    EXPECT_EQ(roster.last_selected_character_id, 42U);

    {
        std::ofstream stream(accounts, std::ios::binary | std::ios::trunc);
        stream << R"lua(
return {
    accounts = {
        { account = "replacement", credential = "changed", account_id = 99,
          whitelisted = true },
    },
}
)lua";
    }
    EXPECT_FALSE(store.bootstrap_from_lua(accounts));
    EXPECT_TRUE(store.authenticate("player", "secret").has_value());
    EXPECT_FALSE(store.authenticate("replacement", "changed").has_value());
}

TEST_F(PlayerDataStoreTest, AnyProcessOpeningAnEmptyDatabaseRunsTheBootstrap) {
    const auto accounts = write_accounts(R"lua(
return {
    accounts = {
        { account = "player", credential = "secret", account_id = 42,
          whitelisted = true },
    },
}
)lua");

    const auto reader = open_store(
        MongoPlayerDataOptions{.bootstrap_accounts_file = accounts});
    ASSERT_TRUE(reader.login_facts(42).has_value());
    EXPECT_EQ(reader.list_characters(42, 1).last_selected_character_id, 42U);

    const auto replacement = write_accounts(R"lua(
return {
    accounts = {
        { account = "replacement", credential = "changed", account_id = 99,
          whitelisted = true },
    },
}
)lua");
    const auto later = open_store(
        MongoPlayerDataOptions{.bootstrap_accounts_file = replacement});
    EXPECT_TRUE(later.authenticate("player", "secret").has_value());
    EXPECT_FALSE(later.login_facts(99).has_value());
}

TEST_F(PlayerDataStoreTest, PopulatedDatabaseSkipsBootstrapWithoutReadingTheFile) {
    auto store = open_store();
    store.provision_account(AccountProvisioning{
        .account_id = 42,
        .account_name = "player",
        .credential = "secret",
        .whitelisted = true,
    });

    const auto unreadable = write_accounts("this is not lua");
    EXPECT_FALSE(store.bootstrap_from_lua(unreadable));
    EXPECT_NO_THROW(static_cast<void>(open_store(
        MongoPlayerDataOptions{.bootstrap_accounts_file = unreadable})));
}

TEST_F(PlayerDataStoreTest, CredentialHashCostIsRecordedInTheStoredHash) {
    {
        auto store = open_store(MongoPlayerDataOptions{
            .credential_hash_cost = CredentialHashCost::Minimum});
        store.provision_account(AccountProvisioning{
            .account_id = 42,
            .account_name = "robot",
            .credential = "secret",
            .whitelisted = true,
        });
    }
    {
        auto store = open_store();
        store.provision_account(AccountProvisioning{
            .account_id = 43,
            .account_name = "player",
            .credential = "secret",
            .whitelisted = true,
        });
        EXPECT_TRUE(store.authenticate("robot", "secret").has_value());
        EXPECT_FALSE(store.authenticate("robot", "wrong").has_value());
    }

    EXPECT_NE(stored_credential_hash("robot").find("m=8,t=1,"),
              std::string::npos);
    EXPECT_NE(stored_credential_hash("player").find("m=65536,t=2,"),
              std::string::npos);
}

TEST_F(PlayerDataStoreTest, RejectsReassigningCharacterOwnership) {
    auto store = open_store();
    for (const std::uint64_t account : {42U, 43U}) {
        store.provision_account(AccountProvisioning{
            .account_id = account,
            .account_name = "player-" + std::to_string(account),
            .credential = "secret",
            .whitelisted = true,
        });
    }
    store.provision_character(CharacterRecord{
        .character_id = 7001,
        .account_id = 42,
        .realm_id = 1,
        .name = "Ranger",
    });

    EXPECT_THROW(
        store.provision_character(CharacterRecord{
            .character_id = 7001,
            .account_id = 43,
            .realm_id = 1,
            .name = "Thief",
        }),
        PlayerDataError);
    EXPECT_THROW(
        store.provision_character(CharacterRecord{
            .character_id = 7001,
            .account_id = 42,
            .realm_id = 2,
            .name = "Ranger",
        }),
        PlayerDataError);
    store.provision_character(CharacterRecord{
        .character_id = 7001,
        .account_id = 42,
        .realm_id = 1,
        .name = "Renamed",
        .revision = 4,
    });
    const auto character = store.realm_character(42, 1, 7001);
    ASSERT_TRUE(character.has_value());
    EXPECT_EQ(character->name, "Renamed");
    EXPECT_EQ(stored_character_field(7001, "revision"), "4");
}

TEST_F(PlayerDataStoreTest, RejectsAccountNameTakenByAnotherId) {
    auto store = open_store();
    store.provision_account(AccountProvisioning{
        .account_id = 42,
        .account_name = "player",
        .credential = "secret",
    });
    EXPECT_THROW(
        store.provision_account(AccountProvisioning{
            .account_id = 43,
            .account_name = "player",
            .credential = "secret",
        }),
        PlayerDataError);
}

TEST_F(PlayerDataStoreTest, ReprovisioningAccountKeepsSelectedCharacter) {
    auto store = open_store();
    const AccountProvisioning account{
        .account_id = 42,
        .account_name = "player",
        .credential = "secret",
        .whitelisted = true,
    };
    store.provision_account(account);
    store.provision_character(CharacterRecord{
        .character_id = 7001,
        .account_id = 42,
        .realm_id = 1,
        .name = "Ranger",
    });
    store.select_character(42, 7001);

    auto rotated = account;
    rotated.credential = "rotated";
    store.provision_account(rotated);
    EXPECT_FALSE(store.authenticate("player", "secret").has_value());
    EXPECT_TRUE(store.authenticate("player", "rotated").has_value());
    EXPECT_EQ(store.list_characters(42, 1).last_selected_character_id, 7001U);
}

TEST_F(PlayerDataStoreTest, ConcurrentFirstStartsImportTheBootstrapOnce) {
    const auto accounts = write_accounts(R"lua(
return {
    accounts = {
        { account = "player", credential = "secret", account_id = 42,
          whitelisted = true },
        { account = "other", credential = "secret", account_id = 43,
          whitelisted = true },
    },
}
)lua");
    std::vector<std::optional<MongoPlayerDataStore>> stores(3);
    std::vector<std::exception_ptr> errors(stores.size());
    {
        std::vector<std::jthread> starters;
        for (std::size_t index = 0; index < stores.size(); ++index) {
            starters.emplace_back([&, index] {
                try {
                    stores[index].emplace(
                        mongod_.uri(),
                        database_,
                        MongoPlayerDataOptions{
                            .bootstrap_accounts_file = accounts,
                            .credential_hash_cost =
                                CredentialHashCost::Minimum});
                } catch (...) {
                    errors[index] = std::current_exception();
                }
            });
        }
    }
    for (const auto& error : errors) {
        if (error) std::rethrow_exception(error);
    }
    EXPECT_EQ(mongod_.eval(database_, "print(db.accounts.countDocuments())"),
              "2");
    EXPECT_EQ(
        mongod_.eval(database_, "print(db.characters.countDocuments())"), "2");
    EXPECT_TRUE(stores.front()->authenticate("other", "secret").has_value());
}

TEST_F(PlayerDataStoreTest, AccountWithoutCharactersIsEligible) {
    provision_player(42, "fresh");
    auto store = open_store();
    ASSERT_TRUE(store.login_facts(42).has_value());
    const auto roster = store.list_characters(42, 1);
    EXPECT_TRUE(roster.characters.empty());
    EXPECT_EQ(roster.last_selected_character_id, 0U);
}

TEST_F(PlayerDataStoreTest, CreatedCharacterStartsAtZeroAndIsListedInOrder) {
    provision_player(42, "player");
    auto store = open_store();
    const auto first = store.create_character(42, 1, "Alpha", 3);
    const auto second = store.create_character(42, 1, "Beta", 3);
    ASSERT_EQ(first.outcome, CreateCharacterOutcome::Created);
    ASSERT_EQ(second.outcome, CreateCharacterOutcome::Created);
    EXPECT_NE(first.character.character_id, 0U);
    EXPECT_LT(first.character.character_id, 1ULL << 63U);
    EXPECT_NE(first.character.character_id, second.character.character_id);
    EXPECT_EQ(first.character.name, "Alpha");
    EXPECT_EQ(first.character.exp, 0U);
    EXPECT_EQ(first.character.last_training_seq, 0U);

    const auto roster = store.list_characters(42, 1);
    ASSERT_EQ(roster.characters.size(), 2U);
    EXPECT_EQ(roster.characters[0].character_id, first.character.character_id);
    EXPECT_EQ(roster.characters[1].character_id, second.character.character_id);
    EXPECT_TRUE(store.list_characters(42, 2).characters.empty());
}

TEST_F(PlayerDataStoreTest, CharacterNamesAreUniquePerRealm) {
    provision_player(42, "player");
    provision_player(43, "other");
    auto store = open_store();
    ASSERT_EQ(
        store.create_character(42, 1, "Ranger", 3).outcome,
        CreateCharacterOutcome::Created);
    EXPECT_EQ(
        store.create_character(43, 1, "Ranger", 3).outcome,
        CreateCharacterOutcome::NameTaken);
    EXPECT_EQ(
        store.create_character(43, 1, "ranger", 3).outcome,
        CreateCharacterOutcome::Created);
    EXPECT_EQ(
        store.create_character(43, 2, "Ranger", 3).outcome,
        CreateCharacterOutcome::Created);
}

TEST_F(PlayerDataStoreTest, CharacterCountIsLimitedPerAccountAndRealm) {
    provision_player(42, "player");
    auto store = open_store();
    for (const auto* name : {"A", "B", "C"}) {
        ASSERT_EQ(
            store.create_character(42, 1, name, 3).outcome,
            CreateCharacterOutcome::Created);
    }
    EXPECT_EQ(
        store.create_character(42, 1, "D", 3).outcome,
        CreateCharacterOutcome::LimitReached);
    EXPECT_EQ(
        store.create_character(42, 2, "D", 3).outcome,
        CreateCharacterOutcome::Created);
    EXPECT_EQ(store.list_characters(42, 1).characters.size(), 3U);
}

TEST_F(PlayerDataStoreTest, ConcurrentCreatesNeverExceedTheLimit) {
    provision_player(42, "player");
    auto store = open_store();
    constexpr int attempts = 6;
    std::vector<CreateCharacterOutcome> outcomes(attempts);
    {
        std::vector<std::jthread> creators;
        for (int index = 0; index < attempts; ++index) {
            creators.emplace_back([&, index] {
                outcomes[static_cast<std::size_t>(index)] =
                    store
                        .create_character(
                            42, 1, "Hero" + std::to_string(index), 3)
                        .outcome;
            });
        }
    }
    EXPECT_EQ(
        std::ranges::count(outcomes, CreateCharacterOutcome::Created), 3);
    EXPECT_EQ(
        std::ranges::count(outcomes, CreateCharacterOutcome::LimitReached), 3);
    EXPECT_EQ(store.list_characters(42, 1).characters.size(), 3U);
}

TEST_F(PlayerDataStoreTest, ConcurrentSameNameCreatesHaveOneWinner) {
    constexpr int attempts = 4;
    for (int index = 0; index < attempts; ++index) {
        provision_player(
            static_cast<std::uint64_t>(42 + index),
            "player" + std::to_string(index));
    }
    auto store = open_store();
    std::vector<CreateCharacterOutcome> outcomes(attempts);
    {
        std::vector<std::jthread> creators;
        for (int index = 0; index < attempts; ++index) {
            creators.emplace_back([&, index] {
                outcomes[static_cast<std::size_t>(index)] =
                    store
                        .create_character(
                            static_cast<std::uint64_t>(42 + index), 1, "Hero", 3)
                        .outcome;
            });
        }
    }
    EXPECT_EQ(
        std::ranges::count(outcomes, CreateCharacterOutcome::Created), 1);
    EXPECT_EQ(
        std::ranges::count(outcomes, CreateCharacterOutcome::NameTaken),
        attempts - 1);
}

TEST_F(PlayerDataStoreTest, ChoosingVerifiesOwnershipAndRecordsLastSelected) {
    provision_player(42, "player");
    provision_player(43, "other");
    auto store = open_store();
    const auto mine = store.create_character(42, 1, "Mine", 3).character;
    const auto theirs = store.create_character(43, 1, "Theirs", 3).character;
    const auto elsewhere = store.create_character(42, 2, "Elsewhere", 3).character;

    EXPECT_FALSE(store.choose_character(42, 1, theirs.character_id).has_value());
    EXPECT_FALSE(
        store.choose_character(42, 1, elsewhere.character_id).has_value());
    EXPECT_EQ(store.list_characters(42, 1).last_selected_character_id, 0U);

    const auto chosen = store.choose_character(42, 1, mine.character_id);
    ASSERT_TRUE(chosen.has_value());
    EXPECT_EQ(chosen->name, "Mine");
    EXPECT_EQ(
        store.list_characters(42, 1).last_selected_character_id,
        mine.character_id);
    ASSERT_TRUE(store.choose_character(42, 2, elsewhere.character_id));
    EXPECT_EQ(store.list_characters(42, 1).last_selected_character_id, 0U);
}

TEST_F(PlayerDataStoreTest, RanksCommittedExperienceWithinEachRealm) {
    provision_player(42, "player");
    auto writer = open_store();
    auto reader = open_store();
    EXPECT_TRUE(reader.experience_leaderboard(1).empty());
    for (std::uint64_t id = 1; id <= 21; ++id) {
        writer.provision_character({id, 42, 1, "Hero" + std::to_string(id)});
    }
    writer.provision_character({22, 42, 2, "OtherRealm"});
    for (const auto write : {TrainingWrite{42, 1, 3, 1, 20},
                             TrainingWrite{42, 1, 2, 1, 20},
                             TrainingWrite{42, 1, 1, 1, 10},
                             TrainingWrite{42, 2, 22, 1, 90}}) {
        const auto result = writer.record_training(write);
        ASSERT_TRUE(result.has_value());
        ASSERT_TRUE(result->committed);
    }
    const auto rows = reader.experience_leaderboard(1);
    ASSERT_EQ(rows.size(), 20U);
    EXPECT_EQ(rows[0].name, "Hero2");
    EXPECT_EQ(rows[0].character_id, 2U);
    EXPECT_EQ(rows[0].exp, 20U);
    EXPECT_EQ(rows[0].rank, 1U);
    EXPECT_EQ(rows[1].name, "Hero3");
    EXPECT_EQ(rows[1].rank, 1U);
    EXPECT_EQ(rows[2].name, "Hero1");
    EXPECT_EQ(rows[2].rank, 3U);
    EXPECT_EQ(rows.back().rank, 4U);
    const auto trained = writer.record_training({42, 1, 1, 2, 30});
    ASSERT_TRUE(trained && trained->committed);
    EXPECT_EQ(reader.experience_leaderboard(1).front().name, "Hero1");
}

TEST_F(PlayerDataStoreTest, ExpeditionLetterAdvancesOncePerOwnedCharacter) {
    provision_player(42, "messenger");
    auto store = open_store();
    store.provision_character({7001, 42, 1, "Courier"});
    store.provision_character({7002, 42, 1, "Scout"});
    // 模拟已经存在的角色。旧记录没有任务字段，领取前无需批量迁移。
    static_cast<void>(mongod_.eval(database_,
        "db.characters.updateOne({_id: NumberLong(7001)}, {$unset:{expedition_letter_stage:1}})"));
    EXPECT_FALSE(store.update_expedition_letter(43, 1, 7001, false));
    EXPECT_FALSE(store.update_expedition_letter(42, 2, 7001, false));
    const auto early = store.update_expedition_letter(42, 1, 7001, true);
    ASSERT_TRUE(early);
    EXPECT_EQ(early->expedition_letter_stage, 0U);
    const auto accept = store.update_expedition_letter(42, 1, 7001, false);
    ASSERT_TRUE(accept);
    EXPECT_EQ(accept->expedition_letter_stage, 1U);
    const auto retry = store.update_expedition_letter(42, 1, 7001, false);
    ASSERT_TRUE(retry);
    EXPECT_EQ(retry->expedition_letter_stage, 1U);
    auto other = open_store();
    auto pending = std::async(std::launch::async, [&] {
        return other.update_expedition_letter(42, 1, 7001, true);
    });
    const auto first = store.update_expedition_letter(42, 1, 7001, true);
    const auto second = pending.get();
    ASSERT_TRUE(first && second);
    EXPECT_EQ(first->expedition_letter_stage, 2U);
    EXPECT_EQ(second->expedition_letter_stage, 2U);
    const auto completed = open_store().update_expedition_letter(42, 1, 7001, false);
    ASSERT_TRUE(completed);
    EXPECT_EQ(completed->expedition_letter_stage, 2U);
    EXPECT_EQ(completed->exp, 0U);
    EXPECT_EQ(completed->last_training_seq, 0U);
    EXPECT_EQ(completed->training_tokens, 0U);
    EXPECT_EQ(stored_character_field(7001, "revision"), "3");
    const auto scout = other.realm_character(42, 1, 7002);
    ASSERT_TRUE(scout);
    EXPECT_EQ(scout->expedition_letter_stage, 0U);
}

TEST_F(PlayerDataStoreTest, RedeemsCampSuppliesOnceAndKeepsTheEquippedToken) {
    provision_player(42, "supplier");
    auto store = open_store();
    auto other = open_store();
    store.provision_character({7001, 42, 1, "Courier"});
    store.provision_character({7002, 42, 1, "Scout"});
    // 旧角色已经持有六枚徽记，但还没有补给包字段。
    static_cast<void>(mongod_.eval(database_,
        "db.characters.updateOne({_id:NumberLong(7001)},"
        "{$set:{training_tokens:NumberLong(6)},$unset:{supply_packs:1}})"));
    ASSERT_TRUE(store.set_training_token_equipped(42, 1, 7001, true));
    EXPECT_FALSE(store.redeem_camp_supply(43, 1, 7001, 1));
    EXPECT_FALSE(store.redeem_camp_supply(42, 2, 7001, 1));
    const auto skipped = store.redeem_camp_supply(42, 1, 7001, 2);
    ASSERT_TRUE(skipped);
    EXPECT_EQ(skipped->supply_packs, 0U);
    EXPECT_EQ(skipped->training_tokens, 6U);

    auto duplicate = std::async(std::launch::async, [&] {
        return other.redeem_camp_supply(42, 1, 7001, 1);
    });
    const auto first = store.redeem_camp_supply(42, 1, 7001, 1);
    const auto replay = duplicate.get();
    ASSERT_TRUE(first && replay);
    for (const auto* character : {&*first, &*replay}) {
        EXPECT_EQ(character->training_tokens, 4U);
        EXPECT_EQ(character->supply_packs, 1U);
        EXPECT_TRUE(character->training_token_equipped);
    }
    const auto second = store.redeem_camp_supply(42, 1, 7001, 2);
    ASSERT_TRUE(second);
    EXPECT_EQ(second->supply_packs, 2U);
    EXPECT_EQ(second->training_tokens, 2U);
    const auto reserved = store.redeem_camp_supply(42, 1, 7001, 3);
    ASSERT_TRUE(reserved);
    EXPECT_EQ(reserved->supply_packs, 2U);
    EXPECT_EQ(reserved->training_tokens, 2U);
    EXPECT_TRUE(reserved->training_token_equipped);
    EXPECT_EQ(stored_character_field(7001, "revision"), "4");

    ASSERT_TRUE(store.set_training_token_equipped(42, 1, 7001, false));
    const auto third = store.redeem_camp_supply(42, 1, 7001, 3);
    ASSERT_TRUE(third);
    EXPECT_EQ(third->training_tokens, 0U);
    EXPECT_EQ(third->supply_packs, 3U);
    for (const auto target : {0U, 1U, 3U, 4U}) {
        const auto state = other.redeem_camp_supply(42, 1, 7001, target);
        ASSERT_TRUE(state);
        EXPECT_EQ(state->training_tokens, 0U);
        EXPECT_EQ(state->supply_packs, 3U);
    }
    EXPECT_EQ(stored_character_field(7001, "revision"), "6");
    const auto selected = open_store().choose_character(42, 1, 7001);
    ASSERT_TRUE(selected);
    EXPECT_EQ(selected->supply_packs, 3U);
    const auto scout = other.realm_character(42, 1, 7002);
    ASSERT_TRUE(scout);
    EXPECT_EQ(scout->supply_packs, 0U);
}

TEST_F(PlayerDataStoreTest, EquipsOwnedTrainingTokenAndPublishesCommittedState) {
    provision_player(42, "player");
    auto store = open_store();
    auto reader = open_store();
    store.provision_character({7001, 42, 1, "Veteran"});
    // 旧角色可能同时缺少背包和佩戴字段。
    static_cast<void>(mongod_.eval(database_,
        "db.characters.updateOne({_id:NumberLong(7001)},"
        "{$unset:{training_tokens:1,training_token_equipped:1}})"));
    const auto initial_board = reader.experience_leaderboard(1);
    ASSERT_EQ(initial_board.size(), 1U);
    EXPECT_FALSE(initial_board.front().training_token_equipped);
    const auto denied = store.set_training_token_equipped(42, 1, 7001, true);
    ASSERT_TRUE(denied);
    EXPECT_FALSE(denied->training_token_equipped);
    EXPECT_EQ(denied->training_tokens, 0U);
    const auto empty_slot = store.set_training_token_equipped(42, 1, 7001, false);
    ASSERT_TRUE(empty_slot);
    EXPECT_FALSE(empty_slot->training_token_equipped);
    EXPECT_EQ(stored_character_field(7001, "revision"), "1");

    const auto first = store.record_training({42, 1, 7001, 1, 10});
    ASSERT_TRUE(first && first->committed);
    auto training = std::async(std::launch::async, [&] {
        return reader.record_training({42, 1, 7001, 2, 20});
    });
    auto quest = std::async(std::launch::async, [&] {
        return reader.update_expedition_letter(42, 1, 7001, false);
    });
    const auto equipped = store.set_training_token_equipped(42, 1, 7001, true);
    const auto trained = training.get();
    const auto accepted = quest.get();
    ASSERT_TRUE(equipped && equipped->training_token_equipped);
    ASSERT_TRUE(trained && trained->committed);
    ASSERT_TRUE(accepted && accepted->expedition_letter_stage == 1U);
    EXPECT_FALSE(store.set_training_token_equipped(43, 1, 7001, false));
    EXPECT_FALSE(store.set_training_token_equipped(42, 2, 7001, false));
    const auto replay = store.set_training_token_equipped(42, 1, 7001, true);
    ASSERT_TRUE(replay && replay->training_token_equipped);
    EXPECT_EQ(replay->training_tokens, 2U);
    EXPECT_EQ(replay->exp, 20U);
    EXPECT_EQ(replay->last_training_seq, 2U);
    EXPECT_EQ(replay->expedition_letter_stage, 1U);
    EXPECT_EQ(stored_character_field(7001, "revision"), "5");

    const auto roster = open_store().list_characters(42, 1);
    ASSERT_EQ(roster.characters.size(), 1U);
    EXPECT_TRUE(roster.characters.front().training_token_equipped);
    const auto board = reader.experience_leaderboard(1);
    ASSERT_EQ(board.size(), 1U);
    EXPECT_TRUE(board.front().training_token_equipped);
    EXPECT_EQ(board.front().exp, 20U);
    EXPECT_EQ(board.front().rank, 1U);
    for (int attempt = 0; attempt < 2; ++attempt) {
        const auto removed = store.set_training_token_equipped(42, 1, 7001, false);
        ASSERT_TRUE(removed);
        EXPECT_FALSE(removed->training_token_equipped);
        EXPECT_EQ(removed->training_tokens, 2U);
    }
    const auto final_board = reader.experience_leaderboard(1);
    ASSERT_EQ(final_board.size(), 1U);
    EXPECT_FALSE(final_board.front().training_token_equipped);
    EXPECT_EQ(stored_character_field(7001, "revision"), "6");
}

TEST_F(PlayerDataStoreTest, ExchangesOwnedAccessoriesInOnePersistentSlot) {
    provision_player(42, "courier");
    auto store = open_store();
    auto reader = open_store();
    store.provision_character({7001, 42, 1, "Courier"});
    const auto trained = store.record_training({42, 1, 7001, 1, 10});
    ASSERT_TRUE(trained && trained->committed);
    ASSERT_TRUE(store.set_training_token_equipped(42, 1, 7001, true));
    // 已佩戴徽记的旧角色没有拓片装备字段。
    static_cast<void>(mongod_.eval(database_,
        "db.characters.updateOne({_id:NumberLong(7001)},{$unset:{star_chart_rubbing_equipped:1}})"));
    const auto legacy = reader.experience_leaderboard(1);
    ASSERT_EQ(legacy.size(), 1U);
    EXPECT_TRUE(legacy.front().training_token_equipped);
    EXPECT_FALSE(legacy.front().star_chart_rubbing_equipped);

    ASSERT_TRUE(store.update_expedition_letter(42, 1, 7001, false));
    const auto denied = store.set_star_chart_rubbing_equipped(42, 1, 7001, true);
    ASSERT_TRUE(denied);
    EXPECT_TRUE(denied->training_token_equipped);
    EXPECT_FALSE(denied->star_chart_rubbing_equipped);
    EXPECT_EQ(denied->expedition_letter_stage, 1U);
    ASSERT_TRUE(store.update_expedition_letter(42, 1, 7001, true));
    EXPECT_FALSE(store.set_star_chart_rubbing_equipped(43, 1, 7001, true));
    EXPECT_FALSE(store.set_star_chart_rubbing_equipped(42, 2, 7001, true));
    for (int attempt = 0; attempt < 2; ++attempt) {
        const auto chart = store.set_star_chart_rubbing_equipped(42, 1, 7001, true);
        ASSERT_TRUE(chart);
        EXPECT_TRUE(chart->star_chart_rubbing_equipped);
        EXPECT_FALSE(chart->training_token_equipped);
        EXPECT_EQ(chart->training_tokens, 1U);
        EXPECT_EQ(chart->expedition_letter_stage, 2U);
    }
    const auto stale_remove = store.set_training_token_equipped(42, 1, 7001, false);
    ASSERT_TRUE(stale_remove && stale_remove->star_chart_rubbing_equipped);
    const auto roster = reader.list_characters(42, 1);
    ASSERT_EQ(roster.characters.size(), 1U);
    EXPECT_TRUE(roster.characters.front().star_chart_rubbing_equipped);
    const auto board = reader.experience_leaderboard(1);
    ASSERT_EQ(board.size(), 1U);
    EXPECT_TRUE(board.front().star_chart_rubbing_equipped);
    EXPECT_FALSE(board.front().training_token_equipped);
    EXPECT_EQ(stored_character_field(7001, "revision"), "6");

    for (int attempt = 0; attempt < 2; ++attempt) {
        const auto removed = store.set_star_chart_rubbing_equipped(42, 1, 7001, false);
        ASSERT_TRUE(removed);
        EXPECT_FALSE(removed->star_chart_rubbing_equipped);
        EXPECT_FALSE(removed->training_token_equipped);
        EXPECT_EQ(removed->expedition_letter_stage, 2U);
    }
    ASSERT_TRUE(store.set_star_chart_rubbing_equipped(42, 1, 7001, true));
    const auto token = store.set_training_token_equipped(42, 1, 7001, true);
    ASSERT_TRUE(token && token->training_token_equipped);
    EXPECT_FALSE(token->star_chart_rubbing_equipped);
    const auto stale_chart_remove = store.set_star_chart_rubbing_equipped(42, 1, 7001, false);
    ASSERT_TRUE(stale_chart_remove && stale_chart_remove->training_token_equipped);
    ASSERT_TRUE(store.set_training_token_equipped(42, 1, 7001, false));

    auto concurrent_chart = std::async(std::launch::async, [&] {
        return reader.set_star_chart_rubbing_equipped(42, 1, 7001, true);
    });
    const auto concurrent_token = store.set_training_token_equipped(42, 1, 7001, true);
    const auto chart = concurrent_chart.get();
    ASSERT_TRUE(concurrent_token && chart);
    EXPECT_TRUE(concurrent_token->training_token_equipped);
    EXPECT_FALSE(concurrent_token->star_chart_rubbing_equipped);
    EXPECT_FALSE(chart->training_token_equipped);
    EXPECT_TRUE(chart->star_chart_rubbing_equipped);
    const auto current = reader.realm_character(42, 1, 7001);
    ASSERT_TRUE(current);
    EXPECT_NE(current->training_token_equipped, current->star_chart_rubbing_equipped);
    EXPECT_EQ(stored_character_field(7001, "revision"), "12");
}

TEST_F(PlayerDataStoreTest, TrainingWriteIsConditionalOnThePreviousSeq) {
    provision_player(42, "player");
    auto store = open_store();
    const auto id = store.create_character(42, 1, "Trainee", 3)
                        .character.character_id;

    const auto first = store.record_training(TrainingWrite{
        .account_id = 42, .realm_id = 1, .character_id = id, .seq = 1, .exp = 10});
    ASSERT_TRUE(first.has_value());
    EXPECT_TRUE(first->committed);
    EXPECT_EQ(first->character.exp, 10U);
    EXPECT_EQ(first->character.last_training_seq, 1U);
    EXPECT_EQ(first->character.training_tokens, 1U);
    EXPECT_EQ(stored_character_field(id, "revision"), "2");

    const auto again = store.record_training(TrainingWrite{
        .account_id = 42, .realm_id = 1, .character_id = id, .seq = 1, .exp = 20});
    ASSERT_TRUE(again.has_value());
    EXPECT_FALSE(again->committed);
    EXPECT_EQ(again->character.exp, 10U);
    EXPECT_EQ(again->character.last_training_seq, 1U);
    EXPECT_EQ(again->character.training_tokens, 1U);

    const auto skipped = store.record_training(TrainingWrite{
        .account_id = 42, .realm_id = 1, .character_id = id, .seq = 3, .exp = 20});
    ASSERT_TRUE(skipped.has_value());
    EXPECT_FALSE(skipped->committed);
    EXPECT_EQ(skipped->character.training_tokens, 1U);
    EXPECT_EQ(stored_character_field(id, "revision"), "2");

    EXPECT_FALSE(store
                     .record_training(TrainingWrite{
                         .account_id = 43,
                         .realm_id = 1,
                         .character_id = id,
                         .seq = 2,
                         .exp = 20})
                     .has_value());
    // 同一训练序号由两个连接同时提交，两个调用都应看到同一份奖励。
    auto other = open_store();
    TrainingWrite next{.account_id = 42, .realm_id = 1, .character_id = id,
                       .seq = 2, .exp = 20};
    auto pending = std::async(std::launch::async, [&] { return other.record_training(next); });
    const auto left = store.record_training(next);
    const auto right = pending.get();
    ASSERT_TRUE(left && right);
    EXPECT_NE(left->committed, right->committed);
    EXPECT_EQ(left->character.training_tokens, 2U);
    EXPECT_EQ(right->character.training_tokens, 2U);
}

TEST_F(PlayerDataStoreTest, MigratesSchemaOneCharacters) {
    static_cast<void>(mongod_.eval(
        database_,
        "db.store_metadata.insertOne({_id: 'schema', version: NumberLong(1)});"
        "db.accounts.insertOne({_id: NumberLong(42), account_name: 'old',"
        " credential_hash: 'x', banned: false, whitelisted: true,"
        " selected_character_id: NumberLong(7001)});"
        "db.characters.insertOne({_id: NumberLong(7001),"
        " account_id: NumberLong(42), realm_id: NumberLong(1),"
        " name: 'Veteran', revision: NumberLong(5)})"));

    auto store = open_store();
    const auto veteran = store.realm_character(42, 1, 7001);
    ASSERT_TRUE(veteran.has_value());
    EXPECT_EQ(veteran->exp, 0U);
    EXPECT_EQ(veteran->last_training_seq, 0U);
    EXPECT_EQ(veteran->training_tokens, 0U);
    EXPECT_EQ(
        mongod_.eval(
            database_,
            "print(db.store_metadata.findOne({_id: 'schema'}).version"
            ".toString())"),
        "2");
    EXPECT_TRUE(store
                    .record_training(TrainingWrite{
                        .account_id = 42,
                        .realm_id = 1,
                        .character_id = 7001,
                        .seq = 1,
                        .exp = 10})
                    ->committed);
    const auto roster = open_store().list_characters(42, 1);
    ASSERT_EQ(roster.characters.size(), 1U);
    EXPECT_EQ(roster.characters.front().training_tokens, 1U);
}

TEST_F(PlayerDataStoreTest, RefusesSchemaNewerThanThisBinary) {
    static_cast<void>(open_store());
    static_cast<void>(mongod_.eval(
        database_,
        "db.store_metadata.updateOne({_id: 'schema'}, "
        "{$set: {version: NumberLong(3)}})"));
    EXPECT_THROW(static_cast<void>(open_store()), PlayerDataError);
}

TEST_F(PlayerDataStoreTest, UnreachableDeploymentFailsWithinServerSelectionTimeout) {
    const auto port = test_support::unused_loopback_ports(1).at(0);
    const auto started = std::chrono::steady_clock::now();
    EXPECT_THROW(
        static_cast<void>(MongoPlayerDataStore(
            "mongodb://127.0.0.1:" + std::to_string(port) + "/?replicaSet=rs0",
            database_,
            MongoPlayerDataOptions{.server_selection_timeout = 200ms})),
        PlayerDataError);
    EXPECT_LT(std::chrono::steady_clock::now() - started, 5s);
}

TEST_F(PlayerDataStoreTest, RejectsNonPositiveWriteConcernTimeout) {
    // 写关注等待与套接字超时分开配置，各自校验。
    EXPECT_THROW(
        static_cast<void>(open_store(
            MongoPlayerDataOptions{.write_concern_timeout = 0ms})),
        PlayerDataError);
}

TEST_F(PlayerDataStoreTest, RejectsNonPositiveTransactionTimeout) {
    EXPECT_THROW(
        static_cast<void>(open_store(
            MongoPlayerDataOptions{.transaction_timeout = 0ms})),
        PlayerDataError);
}

TEST_F(PlayerDataStoreTest, RejectsSocketTimeoutShorterThanWriteConcernTimeout) {
    // 驱动先断开时写关注超时观察不到；相等(生产默认)仍接受。
    EXPECT_THROW(
        static_cast<void>(open_store(MongoPlayerDataOptions{
            .socket_timeout = 1'000ms, .write_concern_timeout = 1'500ms})),
        PlayerDataError);
    EXPECT_NO_THROW(static_cast<void>(open_store(MongoPlayerDataOptions{
        .socket_timeout = 1'500ms, .write_concern_timeout = 1'500ms})));
}

TEST_F(PlayerDataStoreTest, RejectsNonPositivePoolWaitAndUriOverrides) {
    EXPECT_THROW(
        static_cast<void>(open_store(
            MongoPlayerDataOptions{.pool_wait_timeout = 0ms})),
        PlayerDataError);
    EXPECT_THROW(
        static_cast<void>(open_store(
            MongoPlayerDataOptions{.pool_wait_timeout = -1ms})),
        PlayerDataError);
    for (const auto* option : {"waitQueueTimeoutMS=0", "waitQueueTimeoutMS=10",
                               "WAITQUEUETIMEOUTMS=10"}) {
        EXPECT_THROW(
            static_cast<void>(MongoPlayerDataStore(
                mongod_.uri() + "&" + option, database_)),
            PlayerDataError);
    }
}

TEST(PlayerDataPoolTest, ExhaustedPoolFailsWithinBudgetAndRecovers) {
    test_support::MongodProcess mongod(
        test_support::MongodProcess::TestCommands::Enabled);
    MongoPlayerDataStore store(
        mongod.uri() + "&maxPoolSize=1",
        test_support::MongodProcess::fresh_database(),
        {.socket_timeout = 5s, .pool_wait_timeout = 150ms});
    store.provision_account({.account_id = 42, .account_name = "player",
                             .credential = "secret", .whitelisted = true});
    static_cast<void>(mongod.eval("admin", R"js(
const r = db.runCommand({configureFailPoint: 'failCommand', mode: {times: 1}, data: {
  failCommands: ['find'], blockConnection: true, blockTimeMS: 3000
}});
if (!r.ok) throw new Error(JSON.stringify(r));
)js"));
    auto holder = std::async(std::launch::async, [&] { return store.login_facts(42); });
    // 等真实请求进入故障点，确保它持有唯一客户端；不用固定睡眠猜测时序。
    static_cast<void>(mongod.eval("admin", R"js(
const r = db.runCommand({waitForFailPoint: 'failCommand', timesEntered: 1, maxTimeMS: 3000});
if (!r.ok) throw new Error(JSON.stringify(r));
)js"));
    auto waiting = std::async(std::launch::async, [&] {
        try {
            static_cast<void>(store.login_facts(42));
            return false;
        } catch (const PlayerDataError&) {
            return true;
        }
    });
    const auto ready = waiting.wait_for(1s);
    // 被占用的连接会在故障点的有限阻塞结束后归还；旧实现失败也能收尾。
    EXPECT_TRUE(holder.get().has_value());
    EXPECT_EQ(ready, std::future_status::ready);
    EXPECT_TRUE(waiting.get());
    EXPECT_TRUE(store.login_facts(42).has_value());
}

TEST(PlayerDataTransactionTest, CharacterIdCollisionsShareTheOriginalBudget) {
    test_support::MongodProcess mongod(
        test_support::MongodProcess::TestCommands::Enabled);
    MongoPlayerDataStore store(
        mongod.uri(), test_support::MongodProcess::fresh_database(),
        {.transaction_timeout = 425ms, .bootstrap_accounts_file = std::nullopt});
    store.provision_account({.account_id = 42, .account_name = "player",
                             .credential = "secret", .whitelisted = true});
    const auto before = mongod.eval("admin", R"js(
const r = db.runCommand({configureFailPoint:'failCommand',mode:'alwaysOn',data:{
  failCommands:['insert'],blockConnection:true,blockTimeMS:125,errorCode:11000,
  errorExtraInfo:{keyPattern:{_id:1},keyValue:{_id:7001}}
}});
if (!r.ok) throw new Error(JSON.stringify(r));
print(Number(r.count));
)js");
    const auto started = std::chrono::steady_clock::now();
    EXPECT_THROW(static_cast<void>(store.create_character(42, 1, "Ranger", 3)), PlayerDataError);
    const auto elapsed = std::chrono::steady_clock::now() - started;
    const auto after = mongod.eval("admin", R"js(
const r = db.runCommand({configureFailPoint:'failCommand',mode:'off'});
if (!r.ok) throw new Error(JSON.stringify(r));
print(Number(r.count));
)js");
    const auto attempts = std::stoi(after) - std::stoi(before);
    RecordProperty("collision_attempts", attempts);
    EXPECT_GE(attempts, 2);
    EXPECT_LE(attempts, 4);
    EXPECT_LT(elapsed, 750ms);
    EXPECT_TRUE(store.list_characters(42, 1).characters.empty());
    EXPECT_EQ(store.create_character(42, 1, "Ranger", 3).outcome, CreateCharacterOutcome::Created);
}

TEST(PlayerDataTransactionTest, TransientCommitErrorCannotReplayAnUnconfirmedTransactionBody) {
    test_support::MongodProcess mongod(
        test_support::MongodProcess::TestCommands::Enabled);
    MongoPlayerDataStore store(
        mongod.uri(), test_support::MongodProcess::fresh_database(),
        {.transaction_timeout = 10s});
    store.provision_account({.account_id = 42, .account_name = "player",
                             .credential = "secret", .whitelisted = true});
    static_cast<void>(mongod.eval("admin", R"js(
const r = db.runCommand({configureFailPoint:'failCommand',mode:'alwaysOn',data:{
  failCommands:['commitTransaction'],writeConcernError:{
    code:64,codeName:'WriteConcernFailed',errmsg:'lost commit confirmation'
  }
}});
if (!r.ok) throw new Error(JSON.stringify(r));
const gate = db.runCommand({configureFailPoint:'waitAfterCommandFinishesExecution',
  mode:{skip:2},data:{commands:['commitTransaction']}});
if (!gate.ok) throw new Error(JSON.stringify(gate));
)js"));
    auto result = std::async(std::launch::async, [&] {
        return store.create_character(42, 1, "Ranger", 3);
    });
    const auto before = mongod.eval("admin", R"js(
try {
  const entered = db.runCommand({waitForFailPoint:'waitAfterCommandFinishesExecution',
    timesEntered:1,maxTimeMS:4000});
  if (!entered.ok) throw new Error(JSON.stringify(entered));
  const r = db.runCommand({configureFailPoint:'failCommand',mode:{times:1},data:{
    failCommands:['commitTransaction'],errorCode:112,errorLabels:['TransientTransactionError']
  }});
  if (!r.ok) throw new Error(JSON.stringify(r));
  print(Number(r.count));
} finally {
  db.runCommand({configureFailPoint:'waitAfterCommandFinishesExecution',mode:'off'});
}
)js");
    EXPECT_EQ(std::stoi(before), 3);
    try {
        static_cast<void>(result.get());
        FAIL() << "unconfirmed transaction succeeded";
    } catch (const PlayerDataError& error) {
        EXPECT_STREQ(error.what(), "mongodb commit outcome remains unknown");
    }
    const auto after = mongod.eval("admin",
        "print(Number(db.runCommand({configureFailPoint:'failCommand',mode:'off'}).count))");
    EXPECT_EQ(std::stoi(after), std::stoi(before) + 1);
    const auto roster = store.list_characters(42, 1);
    ASSERT_EQ(roster.characters.size(), 1U);
    EXPECT_EQ(roster.characters.front().name, "Ranger");
}

MongoPlayerDataStore open_retry_store(const test_support::MongodProcess& mongod) {
    const auto database = test_support::MongodProcess::fresh_database();
    {
        MongoPlayerDataStore setup(mongod.uri(), database);
        setup.provision_account({.account_id = 42, .account_name = "player",
                                 .credential = "secret", .whitelisted = true});
    }
    PlayerDataConfig config{
        .uri = mongod.uri(),
        .database = database,
        .options = {.server_selection_timeout = 200ms, .socket_timeout = 200ms,
                    .write_concern_timeout = 150ms, .transaction_timeout = 250ms}};
    return MongoPlayerDataStore(std::move(config), std::chrono::steady_clock::now() + 60s);
}

TEST(PlayerDataTransactionTest, BoundsPersistentCommitFailure) {
    test_support::MongodProcess mongod(
        test_support::MongodProcess::TestCommands::Enabled);
    auto store = open_retry_store(mongod);
    static_cast<void>(mongod.eval("admin", R"js(
const r = db.runCommand({configureFailPoint: 'failCommand', mode: 'alwaysOn', data: {
  failCommands: ['commitTransaction'], writeConcernError: {
    code: 64, codeName: 'WriteConcernFailed', errmsg: 'injected commit acknowledgement failure'
  }
}});
if (!r.ok) throw new Error(JSON.stringify(r));
)js"));
    auto result = std::async(std::launch::async, [&] {
        try {
            static_cast<void>(store.create_character(42, 1, "Ranger", 1));
            return false;
        } catch (const PlayerDataError&) {
            return true;
        }
    });
    const auto ready = result.wait_for(3s);
    // 先解除故障再断言，旧实现也能有界退出，失败测试不等待驱动的 120 秒。
    static_cast<void>(mongod.eval("admin", R"js(
const r = db.runCommand({configureFailPoint: 'failCommand', mode: 'off'});
if (!r.ok) throw new Error(JSON.stringify(r));
)js"));
    EXPECT_EQ(ready, std::future_status::ready);
    EXPECT_TRUE(result.get());
    // 注入的是确认丢失，写可能已提交；重试不得创建第二个角色。
    const auto retry = store.create_character(42, 1, "Ranger", 1);
    EXPECT_NE(retry.outcome, CreateCharacterOutcome::Created);
    EXPECT_EQ(store.list_characters(42, 1).characters.size(), 1U);
}

class PlayerDataRetryFailureTest : public ::testing::TestWithParam<bool> {};

TEST_P(PlayerDataRetryFailureTest, BoundsNetworkOrCallbackRetries) {
    test_support::MongodProcess mongod(
        test_support::MongodProcess::TestCommands::Enabled);
    auto store = open_retry_store(mongod);
    if (GetParam()) {
        // 提交前断网会留下服务端事务；缩短本例独占副本集的过期清理，
        // 验证清理后恢复，不把客户端预算到期误当成服务端已回滚。
        static_cast<void>(mongod.eval("admin", R"js(
const r = db.runCommand({setParameter: 1, transactionLifetimeLimitSeconds: 1});
if (!r.ok) throw new Error(JSON.stringify(r));
)js"));
    }
    const auto fault = GetParam()
        ? R"js({failCommands: ['commitTransaction'], closeConnection: true})js"
        : R"js({failCommands: ['findAndModify'], errorCode: 112,
                  errorLabels: ['TransientTransactionError']})js";
    static_cast<void>(mongod.eval("admin",
        std::string("const r = db.runCommand({configureFailPoint: 'failCommand', ") +
        "mode: 'alwaysOn', data: " + fault +
        "}); if (!r.ok) throw new Error(JSON.stringify(r));"));
    auto result = std::async(std::launch::async, [&] {
        try {
            static_cast<void>(store.create_character(42, 1, "Ranger", 1));
            return false;
        } catch (const PlayerDataError&) {
            return true;
        }
    });
    const auto ready = result.wait_for(3s);
    static_cast<void>(mongod.eval("admin", R"js(
const r = db.runCommand({configureFailPoint: 'failCommand', mode: 'off'});
if (!r.ok) throw new Error(JSON.stringify(r));
)js"));
    EXPECT_EQ(ready, std::future_status::ready);
    EXPECT_TRUE(result.get());
    // 故障解除后等待驱动监视器重新发现 primary，以同一名字重试。
    std::optional<CreateCharacterResult> recovered;
    std::string recovery_error;
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!recovered && std::chrono::steady_clock::now() < deadline) {
        try {
            recovered = store.create_character(42, 1, "Ranger", 1);
        } catch (const PlayerDataError& error) {
            recovery_error = error.what();
            std::this_thread::sleep_for(5ms);
        }
    }
    ASSERT_TRUE(recovered) << recovery_error;
    EXPECT_EQ(recovered->outcome, CreateCharacterOutcome::Created);
    EXPECT_EQ(store.list_characters(42, 1).characters.size(), 1U);
}
INSTANTIATE_TEST_SUITE_P(
    PersistentFailure, PlayerDataRetryFailureTest, ::testing::Bool());

TEST(PlayerDataTransactionTest, RetriesTransientBodyFailureWithinBudget) {
    test_support::MongodProcess mongod(
        test_support::MongodProcess::TestCommands::Enabled);
    MongoPlayerDataStore store(
        mongod.uri(), test_support::MongodProcess::fresh_database());
    store.provision_account({.account_id = 42, .account_name = "player",
                             .credential = "secret", .whitelisted = true});
    static_cast<void>(mongod.eval("admin", R"js(
const r = db.runCommand({configureFailPoint: 'failCommand', mode: {times: 1}, data: {
  failCommands: ['findAndModify'], errorCode: 112,
  errorLabels: ['TransientTransactionError']
}});
if (!r.ok) throw new Error(JSON.stringify(r));
)js"));
    EXPECT_EQ(store.create_character(42, 1, "Ranger", 1).outcome,
              CreateCharacterOutcome::Created);
    EXPECT_EQ(store.list_characters(42, 1).characters.size(), 1U);
}

TEST_F(PlayerDataStoreTest, RejectsTimeoutsEmbeddedInTheUri) {
    EXPECT_THROW(
        static_cast<void>(MongoPlayerDataStore(
            mongod_.uri() + "&socketTimeoutMS=10", database_)),
        PlayerDataError);
    EXPECT_THROW(
        static_cast<void>(MongoPlayerDataStore(mongod_.uri(), "")),
        PlayerDataError);
}

}
}
