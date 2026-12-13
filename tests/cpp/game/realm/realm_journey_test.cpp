#include "journey_fixture.hpp"
#include "realmmesh/network/tcp/tcp_listener.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <future>
#include <sstream>
#include <system_error>
#include <thread>

namespace realm::game::realm {
namespace {

template <typename T>
void expect_rejected(
    const client::RealmReply<T>& reply, int code, std::string_view step) {
    EXPECT_EQ(reply.status, RealmCallStatus::Rejected) << step;
    EXPECT_EQ(reply.error_code, code) << step;
}

[[nodiscard]] const client::RealmCharacterView* find_character(
    const client::RealmRoster& roster, std::uint64_t character_id) {
    for (const auto& character : roster.characters) {
        if (character.character_id == character_id) return &character;
    }
    return nullptr;
}

class JourneyPortReservationTest : public RealmJourneyTest {
protected:
    void prepare_services(const std::string&) override {
        for (const auto port :
             {ports_.login_verify, ports_.queue, ports_.gateway, ports_.realm}) {
            EXPECT_FALSE(test_support::loopback_port_open(port, 100ms));
            try {
                network::TcpListener competing_listener("127.0.0.1", port);
                ADD_FAILURE() << "service port " << port << " was reassigned";
            } catch (const std::system_error& error) {
                EXPECT_EQ(error.code().value(), EADDRINUSE);
            }
        }
    }
};

TEST_F(
    JourneyPortReservationTest, KeepsEntryAndRealmPortsUntilTheirProcessesStart) {
    EXPECT_TRUE(test_support::loopback_port_open(ports_.realm, 100ms));
    auto session = login();
    ASSERT_NE(session, nullptr);
    EXPECT_TRUE(session->heartbeat(soon()));
}

std::size_t child_processes(pid_t parent) {
    auto* output = ::popen("/bin/ps -axo pid=,ppid=", "r");
    if (!output) throw std::runtime_error("cannot inspect child processes");
    std::array<char, 256> line{};
    std::size_t count = 0;
    while (::fgets(line.data(), static_cast<int>(line.size()), output)) {
        std::istringstream fields(line.data());
        int pid = 0, ppid = 0;
        if (fields >> pid >> ppid && ppid == parent) ++count;
    }
    if (::pclose(output) != 0) throw std::runtime_error("child process inspection failed");
    return count;
}

class RealmTransactionFailureTest : public RealmJourneyTest {
protected:
    const test_support::MongodProcess& player_data() const override {
        return fault_mongo_;
    }
    void prepare_services(const std::string&) override {
        const auto config = realm_root_.path() / "common" / "player_data.lua";
        rewrite(config, "transaction_timeout_ms = 5000", "transaction_timeout_ms = 250");
        const auto realm = realm_root_.path() / "services" / "realm.lua";
        rewrite(realm, "data_request_timeout_ms = 6000", "data_request_timeout_ms = 500");
        rewrite(realm, "data_cleanup_reserve_ms = 1000", "data_cleanup_reserve_ms = 100");
    }
    void inject(const std::string& data, std::string mode = "'alwaysOn'") {
        fault_count_ = std::stoi(fault_mongo_.eval("admin",
            "const r = db.runCommand({configureFailPoint:'failCommand', mode:" +
            mode + ", data:" + data + "}); if (!r.ok) throw new Error(JSON.stringify(r));"
            "print(Number(r.count));"));
    }
    int clear_fault(int minimum = 1) {
        const auto after = fault_mongo_.eval("admin",
            "const r = db.runCommand({configureFailPoint:'failCommand', mode:'off'});"
            "if (!r.ok || Number(r.count) < " + std::to_string(fault_count_ + minimum) +
            ") throw new Error(JSON.stringify(r)); print(Number(r.count));");
        return std::stoi(after) - fault_count_;
    }
    template <typename Call>
    void expect_deadline(std::string_view step, Call&& call,
                         std::chrono::milliseconds limit = 750ms) {
        const auto started = client::Clock::now();
        const auto reply = call(started + std::max(3000ms, limit * 2));
        const auto elapsed = client::Clock::now() - started;
        expect_rejected(reply, common::edge_error_realm_data_unavailable, step);
        EXPECT_LT(elapsed, limit) << step;
        EXPECT_EQ(child_processes(realm_->pid()), 0U) << step;
        RecordProperty(std::string(step) + "_elapsed_us", std::to_string(
            std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count()));
    }
    void check_commit_failure(std::chrono::milliseconds limit) {
        auto session = login();
        ASSERT_NE(session, nullptr);
        inject(R"js({failCommands:['commitTransaction'],writeConcernError:{
            code:64,codeName:'WriteConcernFailed',errmsg:'injected commit acknowledgement failure'
        }})js");
        expect_deadline("commit", [&](auto deadline) {
            return session->create_character("Hero", deadline);
        }, limit);
        clear_fault(2);
        const auto roster = session->list_characters(soon());
        ASSERT_TRUE(roster.ok());
        ASSERT_EQ(roster.value.characters.size(), 1U);
        EXPECT_EQ(roster.value.characters.front().name, "Hero");
        EXPECT_TRUE(session->select_character(
            roster.value.characters.front().character_id, soon()).ok());
        EXPECT_TRUE(session->heartbeat(soon()));
    }

    int fault_count_{0};
    test_support::MongodProcess fault_mongo_{
        test_support::MongodProcess::TestCommands::Enabled};
};

class RealmColdConnectionTest : public RealmTransactionFailureTest {
protected:
    void prepare_services(const std::string& database) override {
        RealmTransactionFailureTest::prepare_services(database);
        static_cast<void>(fault_mongo_.eval(database,
            "db.createUser({user:'realm_worker',pwd:'fixture',roles:['readWrite']})"));
        auto uri = fault_mongo_.uri();
        uri.insert(std::string("mongodb://").size(), "realm_worker:fixture@");
        rewrite(realm_root_.path() / "common" / "player_data.lua",
                fault_mongo_.uri(), uri + "&authSource=" + database);
    }
};

TEST_F(RealmColdConnectionTest, SelectionAndAuthenticationShareTheColdConnectionBudget) {
    auto session = login();
    ASSERT_NE(session, nullptr);
    const auto list = [&](auto deadline) { return session->list_characters(deadline); };
    ASSERT_TRUE(list(soon()).ok());
    fault_mongo_.pause();
    expect_deadline("cold_connection", list);
    fault_mongo_.resume();
    ASSERT_TRUE(retry_unavailable(list).ok());
    inject("{failCommands:['saslStart','saslContinue'],blockConnection:true,blockTimeMS:1500}");
    expect_deadline("authentication", list);
    clear_fault();
    EXPECT_TRUE(list(soon()).ok());
    EXPECT_TRUE(session->heartbeat(soon()));
}

class RealmWorkerSaturationTest : public RealmTransactionFailureTest {
protected:
    void prepare_services(const std::string& database) override {
        RealmTransactionFailureTest::prepare_services(database);
        common::MongoPlayerDataStore store(fault_mongo_.uri(), database);
        store.provision_account({.account_id = 7002, .account_name = "second",
            .credential = "second-secret", .whitelisted = true});
        const auto realm = realm_root_.path() / "services" / "realm.lua";
        rewrite(realm, "data_request_timeout_ms = 500", "data_request_timeout_ms = 1200");
        rewrite(realm, "data_cleanup_reserve_ms = 100", "data_cleanup_reserve_ms = 200");
        rewrite(realm, "data_workers = 4", "data_workers = 2");
        rewrite(realm, "data_capacity = 256", "data_capacity = 2");
        rewrite(realm_root_.path() / "common" / "player_data.lua",
                fault_mongo_.uri(), fault_mongo_.uri() + "&maxPoolSize=1");
    }
};

TEST_F(RealmWorkerSaturationTest, ReapsEveryBlockedClientAndRefillsAllWorkers) {
    auto first = login();
    auto second = login("second", "second-secret");
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    ASSERT_EQ(child_processes(realm_->pid()), 0U);
    for (const auto round : {1, 2, 3}) {
        SCOPED_TRACE(round);
        const bool recover = round == 3;
        if (recover)
            inject("{failCommands:['find'],blockConnection:true,blockTimeMS:250}", "{times:2}");
        else
            inject("{failCommands:['find'],blockConnection:true,blockTimeMS:2500}");
        std::promise<void> start;
        const auto ready = start.get_future().share();
        const auto run = [&](client::RealmSession& session) {
            ready.wait();
            auto reply = session.list_characters(client::Clock::now() + 4s);
            return std::pair{std::move(reply), client::Clock::now()};
        };
        auto a = std::async(std::launch::async, run, std::ref(*first));
        auto b = std::async(std::launch::async, run, std::ref(*second));
        const auto started = client::Clock::now();
        start.set_value();
        const auto observed = [&](std::size_t count) {
            while (client::Clock::now() < started + 1500ms) {
                if (child_processes(realm_->pid()) == count) return true;
                std::this_thread::sleep_for(10ms);
            }
            return false;
        };
        EXPECT_TRUE(observed(2));
        EXPECT_TRUE(observed(0));
        const auto released = client::Clock::now();
        const auto first_result = a.get();
        const auto second_result = b.get();
        EXPECT_EQ(child_processes(realm_->pid()), 0U);
        clear_fault(2);
        EXPECT_LT(released - started, 1450ms);
        const auto key = "round_" + std::to_string(round);
        RecordProperty(key + "_reaped_us", std::chrono::duration_cast<std::chrono::microseconds>(
            released - started).count());
        RecordProperty(key + "_observed_us", std::chrono::duration_cast<std::chrono::microseconds>(
            std::max(first_result.second, second_result.second) - started).count());
        for (const auto* result : {&first_result, &second_result}) {
            EXPECT_LT(result->second - started, 1450ms);
            if (recover) EXPECT_TRUE(result->first.ok());
            else expect_rejected(result->first, common::edge_error_realm_data_unavailable, "saturation");
        }
    }
    EXPECT_TRUE(first->heartbeat(soon()));
    EXPECT_TRUE(second->heartbeat(soon()));
}

TEST_F(RealmTransactionFailureTest, CommitFailureReturns3010AndRecoversByName) {
    check_commit_failure(750ms);
}

class RealmDefaultDeadlineTest : public RealmTransactionFailureTest {
protected:
    void prepare_services(const std::string&) override {}
};

TEST_F(RealmDefaultDeadlineTest, PersistentCommitFailureReturns3010WithinSixSeconds) {
    check_commit_failure(6s);
}

TEST_F(RealmTransactionFailureTest, LostAcknowledgementsKeepSelectionRetryableAndTrainingIdempotent) {
    auto session = login();
    ASSERT_NE(session, nullptr);
    const auto created = session->create_character("Ranger", soon());
    ASSERT_TRUE(created.ok());
    const auto hero = created.value.character_id;
    const auto fail_writes = [&] {
        inject(R"js({failCommands:['update','findAndModify'],writeConcernError:{
            code:64,codeName:'WriteConcernFailed',errmsg:'injected write acknowledgement failure'
        }})js");
    };
    fail_writes();
    expect_deadline("selection_ack", [&](auto deadline) {
        return session->select_character(hero, deadline);
    });
    clear_fault();
    const auto roster = session->list_characters(soon());
    ASSERT_TRUE(roster.ok());
    EXPECT_EQ(roster.value.last_selected_character_id, hero);
    ASSERT_TRUE(session->select_character(hero, soon()).ok());
    fail_writes();
    expect_deadline("training_ack", [&](auto deadline) { return session->train(1, deadline); });
    clear_fault();
    const auto replay = session->train(1, soon());
    ASSERT_TRUE(replay.ok());
    EXPECT_TRUE(replay.value.replayed);
    EXPECT_EQ(replay.value.training_tokens, 1U);
    EXPECT_EQ(replay.value.seq, 1U);
    EXPECT_EQ(replay.value.exp, 10U);
    const auto next = session->train(2, soon());
    ASSERT_TRUE(next.ok());
    EXPECT_FALSE(next.value.replayed);
    EXPECT_EQ(next.value.training_tokens, 2U);
    EXPECT_EQ(next.value.exp, 20U);
}

TEST_F(RealmTransactionFailureTest, BlockedAbortReleasesTheWorkerBeforePublishingFailure) {
    auto session = login();
    ASSERT_NE(session, nullptr);
    const auto created = session->create_character("Hero", soon());
    ASSERT_TRUE(created.ok());
    inject("{failCommands:['abortTransaction'],blockConnection:true,blockTimeMS:1500}");
    expect_deadline("abort", [&](auto deadline) {
        return session->create_character("Hero", deadline);
    });
    clear_fault();
    const auto roster = session->list_characters(soon());
    ASSERT_TRUE(roster.ok());
    ASSERT_EQ(roster.value.characters.size(), 1U);
    EXPECT_EQ(roster.value.characters.front().character_id, created.value.character_id);
    expect_rejected(session->create_character("Hero", soon()), 3005, "same name");
}

class RealmShortReadTest : public RealmTransactionFailureTest {
protected:
    void prepare_services(const std::string& database) override {
        RealmTransactionFailureTest::prepare_services(database);
        rewrite(realm_root_.path() / "services" / "realm.lua",
                "data_request_timeout_ms = 500", "data_request_timeout_ms = 1300");
    }
};

TEST_F(RealmShortReadTest, ShortReadsCannotRestartTheSelectionDeadline) {
    auto session = login();
    ASSERT_NE(session, nullptr);
    const auto hero = session->create_character("Hero", soon());
    ASSERT_TRUE(hero.ok());
    inject("{failCommands:['find'],blockConnection:true,blockTimeMS:675}");
    expect_deadline("cumulative", [&](auto deadline) {
        return session->select_character(hero.value.character_id, deadline);
    }, 1550ms);
    RecordProperty("cumulative_reads", clear_fault(2));
    const auto roster = session->list_characters(soon());
    ASSERT_TRUE(roster.ok());
    EXPECT_EQ(roster.value.last_selected_character_id, 0U);
    EXPECT_TRUE(session->select_character(hero.value.character_id, soon()).ok());
}

TEST_F(RealmTransactionFailureTest, RosterDoesNotRequireSchemaWritesAfterStartup) {
    auto session = login();
    ASSERT_NE(session, nullptr);
    const auto hero = session->create_character("Ranger", soon());
    ASSERT_TRUE(hero.ok());
    inject("{failCommands:['createIndexes','findAndModify'],errorCode:13}");
    const auto roster = session->list_characters(soon());
    clear_fault(0);
    ASSERT_TRUE(roster.ok());
    ASSERT_EQ(roster.value.characters.size(), 1U);
    EXPECT_EQ(roster.value.characters.front().character_id, hero.value.character_id);
}

TEST_F(RealmTransactionFailureTest, BlockedCharacterWritesShareOneRequestDeadline) {
    auto session = login();
    ASSERT_NE(session, nullptr);
    const auto created = session->create_character("Ranger", soon());
    ASSERT_TRUE(created.ok());
    const auto hero = created.value.character_id;
    const auto selection = [&](auto deadline) { return session->select_character(hero, deadline); };
    inject("{failCommands:['update'],blockConnection:true,blockTimeMS:1500}");
    expect_deadline("selection", selection);
    clear_fault();
    ASSERT_TRUE(session->list_characters(soon()).ok());
    ASSERT_TRUE(selection(soon()).ok());

    inject("{failCommands:['findAndModify'],blockConnection:true,blockTimeMS:1500}");
    expect_deadline("training", [&](auto deadline) { return session->train(1, deadline); });
    clear_fault();
    const auto trained = session->train(1, soon());
    ASSERT_TRUE(trained.ok());
    EXPECT_EQ(trained.value.exp, 10U);
    EXPECT_EQ(trained.value.training_tokens, 1U);

    inject("{failCommands:['findAndModify'],blockConnection:true,blockTimeMS:1500}");
    expect_deadline("equipment", [&](auto deadline) {
        return session->set_training_token_equipped(true, deadline);
    });
    clear_fault();
    const auto equipped = session->set_training_token_equipped(true, soon());
    ASSERT_TRUE(equipped.ok());
    EXPECT_TRUE(equipped.value.training_token_equipped);
    EXPECT_EQ(equipped.value.training_tokens, 1U);
    EXPECT_TRUE(session->heartbeat(soon()));
}

TEST_F(RealmTransactionFailureTest, BlockedRosterReturns3010AndReleasesWorker) {
    auto session = login();
    ASSERT_NE(session, nullptr);
    inject("{failCommands:['find'],blockConnection:true,blockTimeMS:1500}", "{skip:1}");
    expect_deadline("roster", [&](auto deadline) { return session->list_characters(deadline); });
    clear_fault();
    EXPECT_TRUE(session->list_characters(soon()).ok());
}

TEST_F(RealmTransactionFailureTest, InFlightOperationHonorsRequestDeadline) {
    auto session = login();
    ASSERT_NE(session, nullptr);
    static_cast<void>(fault_mongo_.eval("admin", R"js(
const r = db.runCommand({setParameter: 1, transactionLifetimeLimitSeconds: 1});
if (!r.ok) throw new Error(JSON.stringify(r));
)js"));
    inject("{failCommands:['findAndModify'],blockConnection:true,blockTimeMS:1500}");
    expect_deadline("deadline", [&](auto deadline) {
        return session->create_character("DeadlineHero", deadline);
    });
    clear_fault();
    const auto roster = session->list_characters(soon());
    ASSERT_TRUE(roster.ok());
    EXPECT_TRUE(roster.value.characters.empty());
    const auto recovered = retry_unavailable([&](auto deadline) {
        return session->create_character("DeadlineHero", deadline);
    });
    ASSERT_TRUE(recovered.ok()) << "status=" << static_cast<int>(recovered.status)
        << " code=" << recovered.error_code;
    const auto final_roster = session->list_characters(soon());
    ASSERT_TRUE(final_roster.ok());
    ASSERT_EQ(final_roster.value.characters.size(), 1U);
    EXPECT_EQ(final_roster.value.characters.front().name, "DeadlineHero");
    EXPECT_EQ(final_roster.value.characters.front().character_id, recovered.value.character_id);
    EXPECT_EQ(child_processes(realm_->pid()), 0U);
    session.reset();
    realm_.reset();
    for (const auto& file : std::filesystem::directory_iterator(
             realm_root_.path() / "logs" / "realm")) {
        std::ifstream input(file.path());
        std::string line;
        while (std::getline(input, line)) {
            const auto event = nlohmann::json::parse(line, nullptr, false);
            if (!event.is_object() ||
                event.value("event_name", "") != "realm_data_unavailable")
                continue;
            const auto& fields = event.at("attributes");
            if (!fields.contains("released_us") || fields.at("request_id") != 1) continue;
            const auto released = fields.at("released_us").get<std::int64_t>();
            const auto outbox = fields.at("outbox_us").get<std::int64_t>();
            RecordProperty("deadline_released_us", std::to_string(released));
            RecordProperty("deadline_outbox_us", std::to_string(outbox));
            EXPECT_GT(released, 0);
            EXPECT_LE(released, outbox);
            EXPECT_LT(outbox, 750000);
            return;
        }
    }
    FAIL() << "missing Realm worker release and outbox timings";
}

TEST_F(RealmJourneyTest, CharacterLifecycleSurvivesReloginAndRealmRestart) {
    auto first = login();
    ASSERT_NE(first, nullptr);
    {
        const auto roster = first->list_characters(soon());
        ASSERT_TRUE(roster.ok());
        EXPECT_TRUE(roster.value.characters.empty());
        EXPECT_EQ(roster.value.last_selected_character_id, 0U);
    }

    const auto hero = first->create_character("Hero", soon());
    ASSERT_TRUE(hero.ok());
    EXPECT_EQ(hero.value.name, "Hero");
    EXPECT_EQ(hero.value.exp, 0U);
    EXPECT_EQ(hero.value.training_tokens, 0U);
    EXPECT_EQ(hero.value.level, 1U);
    const auto hero_id = hero.value.character_id;

    expect_rejected(
        first->create_character("Hero", soon()), 3005, "same-account name");
    expect_rejected(
        first->create_character(other_account_character_name, soon()),
        3005,
        "other account's name");
    const auto mage = first->create_character("Mage", soon());
    ASSERT_TRUE(mage.ok());
    const auto mage_id = mage.value.character_id;
    ASSERT_TRUE(first->create_character("Rogue", soon()).ok());
    expect_rejected(
        first->create_character("Bard", soon()), 3006, "fourth character");

    expect_rejected(
        first->select_character(other_account_character_id, soon()),
        3007,
        "other account's character");

    expect_rejected(first->train(1, soon()), 3003, "train while selecting");

    {
        const auto selected = first->select_character(hero_id, soon());
        ASSERT_TRUE(selected.ok());
        EXPECT_EQ(selected.value.character.character_id, hero_id);
        EXPECT_EQ(selected.value.training_seq, 0U);
    }

    expect_rejected(first->list_characters(soon()), 3003, "list in game");
    expect_rejected(
        first->create_character("Late", soon()), 3003, "create in game");
    EXPECT_TRUE(first->heartbeat(soon()));

    for (std::uint64_t seq = 1; seq <= 3; ++seq) {
        const auto trained = first->train(seq, soon());
        ASSERT_TRUE(trained.ok()) << "seq " << seq;
        EXPECT_EQ(trained.value.exp, seq * 10);
        EXPECT_EQ(trained.value.level, 1U);
        EXPECT_EQ(trained.value.seq, seq);
        EXPECT_FALSE(trained.value.replayed);
        EXPECT_EQ(trained.value.training_tokens, seq);
    }

    {
        const auto replayed = first->train(3, soon());
        ASSERT_TRUE(replayed.ok());
        EXPECT_TRUE(replayed.value.replayed);
        EXPECT_EQ(replayed.value.exp, 30U);
        EXPECT_EQ(replayed.value.seq, 3U);
        EXPECT_EQ(replayed.value.training_tokens, 3U);
    }
    expect_rejected(first->train(5, soon()), 3009, "skipped seq");
    expect_rejected(first->train(2, soon()), 3009, "stale seq");

    first->close();
    first.reset();
    auto second = login();
    ASSERT_NE(second, nullptr);
    {
        const auto roster = second->list_characters(soon());
        ASSERT_TRUE(roster.ok());
        EXPECT_EQ(roster.value.characters.size(), 3U);
        EXPECT_EQ(roster.value.last_selected_character_id, hero_id);
        const auto* stored = find_character(roster.value, hero_id);
        ASSERT_NE(stored, nullptr);
        EXPECT_EQ(stored->exp, 30U);
        EXPECT_EQ(stored->training_tokens, 3U);
        EXPECT_EQ(stored->level, 1U);
    }

    {
        const auto selected = second->select_character(mage_id, soon());
        ASSERT_TRUE(selected.ok());
        EXPECT_EQ(selected.value.training_seq, 0U);
    }
    // 长循环容忍瞬时 3010:同一 seq 重放，首次写若已落库则回 replayed,
    // 经验与等级仍须精确，故这里不断言 replayed;上面 3 次训练保持严格。
    for (std::uint64_t seq = 1; seq <= 90; ++seq) {
        const auto trained = retry_unavailable(
            [&](client::TimePoint deadline) {
                return second->train(seq, deadline);
            });
        ASSERT_TRUE(trained.ok())
            << "seq " << seq << " error " << trained.error_code;
        EXPECT_EQ(trained.value.exp, seq * 10);
        EXPECT_EQ(trained.value.level, seq * 10 / 100 + 1);
    }
    expect_rejected(second->train(91, soon()), 3008, "beyond max level");

    auto third = login();
    ASSERT_NE(third, nullptr);
    {
        const auto displaced = second->train(91, soon());
        EXPECT_EQ(displaced.status, RealmCallStatus::Displaced);
        EXPECT_FALSE(second->heartbeat(client::Clock::now() + 200ms));
    }
    expect_rejected(third->train(1, soon()), 3003, "new session selecting");
    {
        const auto roster = third->list_characters(soon());
        ASSERT_TRUE(roster.ok());
        EXPECT_EQ(roster.value.last_selected_character_id, mage_id);
    }

    restart_realm();
    EXPECT_FALSE(third->heartbeat(client::Clock::now() + 500ms));
    third.reset();
    second.reset();
    auto fourth = login();
    ASSERT_NE(fourth, nullptr);
    {
        const auto roster = fourth->list_characters(soon());
        ASSERT_TRUE(roster.ok());
        EXPECT_EQ(roster.value.characters.size(), 3U);
        EXPECT_EQ(roster.value.last_selected_character_id, mage_id);
        const auto* stored_hero = find_character(roster.value, hero_id);
        ASSERT_NE(stored_hero, nullptr);
        EXPECT_EQ(stored_hero->exp, 30U);
        const auto* stored_mage = find_character(roster.value, mage_id);
        ASSERT_NE(stored_mage, nullptr);
        EXPECT_EQ(stored_mage->exp, 900U);
        EXPECT_EQ(stored_mage->training_tokens, 90U);
        EXPECT_EQ(stored_mage->level, 10U);
    }
    {
        const auto selected = fourth->select_character(hero_id, soon());
        ASSERT_TRUE(selected.ok());
        EXPECT_EQ(selected.value.training_seq, 3U);
        EXPECT_EQ(selected.value.character.exp, 30U);
        EXPECT_EQ(selected.value.character.training_tokens, 3U);
    }
    const auto resumed = fourth->train(4, soon());
    ASSERT_TRUE(resumed.ok());
    EXPECT_EQ(resumed.value.exp, 40U);
    EXPECT_EQ(resumed.value.training_tokens, 4U);
    fourth->close();
}

}
}
