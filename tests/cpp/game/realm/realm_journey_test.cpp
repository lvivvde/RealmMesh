#include "journey_fixture.hpp"
#include "realmmesh/network/tcp/tcp_listener.hpp"

#include <nlohmann/json.hpp>
#include <array>
#include <fstream>
#include <cerrno>
#include <cstdio>
#include <sstream>
#include <system_error>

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
        rewrite(realm, "create_timeout_ms = 6000", "create_timeout_ms = 500");
        rewrite(realm, "create_cleanup_reserve_ms = 1000", "create_cleanup_reserve_ms = 100");
    }
    test_support::MongodProcess fault_mongo_{
        test_support::MongodProcess::TestCommands::Enabled};
};

TEST_F(RealmTransactionFailureTest, CommitFailureReturns3010AndRecoversByName) {
    auto session = login();
    ASSERT_NE(session, nullptr);
    static_cast<void>(fault_mongo_.eval("admin", R"js(
const r = db.runCommand({configureFailPoint: 'failCommand', mode: 'alwaysOn', data: {
  failCommands: ['commitTransaction'], writeConcernError: {
    code: 64, codeName: 'WriteConcernFailed', errmsg: 'injected commit acknowledgement failure'
  }
}});
if (!r.ok) throw new Error(JSON.stringify(r));
)js"));
    const auto started = client::Clock::now();
    const auto reply = session->create_character("Hero", started + 3s);
    // 先解除故障；即使旧实现耗尽客户端截止，服务进程也能退出并回收。
    static_cast<void>(fault_mongo_.eval("admin", R"js(
const r = db.runCommand({configureFailPoint: 'failCommand', mode: 'off'});
if (!r.ok) throw new Error(JSON.stringify(r));
)js"));
    expect_rejected(reply, common::edge_error_realm_data_unavailable, "commit timeout");
    // 3010 不代表回滚：按名字找回已提交角色，不以新身份重做。
    const auto roster = session->list_characters(soon());
    ASSERT_TRUE(roster.ok());
    ASSERT_EQ(roster.value.characters.size(), 1U);
    EXPECT_EQ(roster.value.characters.front().name, "Hero");
    EXPECT_TRUE(session->select_character(
        roster.value.characters.front().character_id, soon()).ok());
    EXPECT_TRUE(session->heartbeat(soon()));
}

TEST_F(RealmTransactionFailureTest, InFlightOperationHonorsRequestDeadline) {
    auto session = login();
    ASSERT_NE(session, nullptr);
    static_cast<void>(fault_mongo_.eval("admin", R"js(
const r = db.runCommand({setParameter: 1, transactionLifetimeLimitSeconds: 1});
if (!r.ok) throw new Error(JSON.stringify(r));
)js"));
    static_cast<void>(fault_mongo_.eval("admin", R"js(
const r = db.runCommand({configureFailPoint: 'failCommand', mode: 'alwaysOn', data: {
  failCommands: ['findAndModify'], blockConnection: true, blockTimeMS: 1500
}});
if (!r.ok) throw new Error(JSON.stringify(r));
)js"));
    const auto started = client::Clock::now();
    const auto reply = session->create_character("DeadlineHero", started + 3s);
    const auto elapsed = client::Clock::now() - started;
    const auto remaining_children = child_processes(realm_->pid());
    static_cast<void>(fault_mongo_.eval("admin", R"js(
const entered = db.runCommand({waitForFailPoint: 'failCommand', timesEntered: 1, maxTimeMS: 1000});
const r = db.runCommand({configureFailPoint: 'failCommand', mode: 'off'});
if (!entered.ok) throw new Error(JSON.stringify(entered));
if (!r.ok) throw new Error(JSON.stringify(r));
)js"));
    expect_rejected(reply, common::edge_error_realm_data_unavailable, "in-flight deadline");
    EXPECT_LT(elapsed, 750ms);
    EXPECT_EQ(remaining_children, 0U);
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
    const auto observed =
        std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
    RecordProperty("deadline_elapsed_us", std::to_string(observed));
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
            if (!fields.contains("released_us")) continue;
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
