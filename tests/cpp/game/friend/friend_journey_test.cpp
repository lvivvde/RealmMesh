#include "realmmesh/cluster/etcd_service_registry.hpp"
#include "realmmesh/game/common/friend_rpc.hpp"
#include "realmmesh/game/common/player_data_store.hpp"
#include "realmmesh/network/client/tls_client_stream.hpp"
#include "realmmesh/test_support/mesh_process.hpp"
#include "realmmesh/test_support/mongod_process.hpp"
#include "realmmesh/test_support/temporary_directory.hpp"

#include <gtest/gtest.h>
#include <atomic>
#include <future>
#include <map>

namespace realm::game::friends {
namespace {
using namespace std::chrono;
using namespace common::friend_wire;
using test_support::rewrite;

class FriendJourneyTest : public ::testing::Test {
protected:
    void SetUp() override {
        const auto& backend = test_support::MongodProcess::shared();
        common::MongoPlayerDataStore players(backend.uri(), database);
        for (std::uint64_t id = 1; id <= 4; ++id) {
            players.provision_account(
                {.account_id = id,
                 .account_name = "owner" + std::to_string(id),
                 .credential = "secret"});
            players.provision_character(
                {.character_id = id + 10,
                 .account_id = id,
                 .realm_id = id == 2 ? 2u : 1u,
                 .name = "角色" + std::to_string(id)});
        }
        configure(first.path(), "friend-a");
        configure(second.path(), "friend-b");
        etcd.wait_ready();
        a.emplace(first.path());
        b.emplace(second.path());
        discover_instances();
    }

    void discover_instances() {
        ports.clear();
        cluster::EtcdServiceRegistry registry({.endpoint = etcd.endpoint()});
        const auto deadline = steady_clock::now() + seconds{10};
        while (steady_clock::now() < deadline) {
            for (const auto& instance : registry.discover("friend")) {
                ASSERT_EQ(instance.endpoints.size(), 1u);
                const auto& endpoint = instance.endpoints.front();
                ASSERT_EQ(endpoint.name, "friend_internal");
                ASSERT_EQ(
                    endpoint.protocol, network::TransportProtocol::TlsTcp);
                ports[instance.instance_id] = endpoint.port;
            }
            if (ports.size() == 2) break;
            std::this_thread::sleep_for(milliseconds{25});
        }
        ASSERT_TRUE(ports.contains("friend-a") && ports.contains("friend-b"));
    }

    void configure(
        const std::filesystem::path& root, const std::string& instance) {
        test_support::copy_configs(
            root,
            test_support::read_file(
                std::filesystem::path(REALMMESH_TEST_SOURCE_DIR) /
                "deploy/friend/main.config"));
        test_support::point_player_data_at(
            root, test_support::MongodProcess::shared(), database);
        const auto config = root / "services/friend.lua";
        rewrite(config, "listen_port = 7400", "listen_port = 0");
        rewrite(config, "metrics_port = 9108", "metrics_port = 0");
        rewrite(config, "max_requests = 100", "max_requests = 2");
        rewrite(config, "max_friends = 200", "max_friends = 1");
        rewrite(config, "friend-dev-01", instance);
        rewrite(
            config,
            "{ \"realm-dev-01.realm.service\" }",
            "{ \"realm-dev-01.realm.service\", \"realm-dev-02.realm.service\" }");
        rewrite(
            config,
            "service\"] = 1",
            "service\"] = 1, [\"realm-dev-02.realm.service\"] = 2");
        rewrite(
            config,
            "client_ca_file_environment = \"REALMMESH_SERVICE_CA_FILE\"",
            "client_ca_file = \"" + (tls / "ca.pem").string() + "\"");
        rewrite(
            config,
            "certificate_chain_file_environment = \"REALMMESH_FRIEND_CERTIFICATE_FILE\"",
            "certificate_chain_file = \"" + (tls / "friend.pem").string() +
                "\"");
        rewrite(
            config,
            "private_key_file_environment = \"REALMMESH_FRIEND_PRIVATE_KEY_FILE\"",
            "private_key_file = \"" + (tls / "friend.key").string() + "\"");
        rewrite(
            root / "common/discovery.lua", "enabled = false", "enabled = true");
        rewrite(
            root / "common/discovery.lua",
            "http://127.0.0.1:2379",
            etcd.endpoint());
    }

    static FriendRequest request(
        Operation operation, int actor, int target = 0) {
        FriendRequest req;
        req.set_operation(operation);
        req.set_account_id(actor);
        req.mutable_actor()->set_realm_id(actor == 2 ? 2 : 1);
        req.mutable_actor()->set_character_id(actor + 10);
        if (target) {
            req.mutable_target()->set_realm_id(target == 2 ? 2 : 1);
            req.mutable_target()->set_character_id(target + 10);
            static std::atomic<int> mutation{0};
            const auto id = std::to_string(++mutation);
            req.set_mutation_id(std::string(16 - id.size(), '0') + id);
            req.set_issued_at_ms(
                duration_cast<milliseconds>(
                    system_clock::now().time_since_epoch())
                    .count());
        }
        return req;
    }

    FriendReply call(
        const FriendRequest& req,
        std::string instance = "friend-a",
        std::string role = {}) const {
        if (role.empty())
            role = req.actor().realm_id() == 2 ? "realm2" : "realm";
        network::client::TlsClientOptions options{
            .ca_file = (tls / "ca.pem").string(),
            .certificate_chain_file = (tls / (role + ".pem")).string(),
            .private_key_file = (tls / (role + ".key")).string(),
            .server_identity = "friend-dev-01.friend.service"};
        return common::call_friend(
            "127.0.0.1",
            ports.at(instance),
            options,
            req,
            steady_clock::now() + seconds{4});
    }

    test_support::EtcdProcess etcd;
    test_support::TemporaryDirectory first{"friend-a-"}, second{"friend-b-"};
    std::optional<test_support::MeshProcess> a, b;
    std::map<std::string, std::uint16_t> ports;
    std::filesystem::path tls{REALMMESH_TEST_SERVICE_TLS_DIRECTORY};
    std::string database = test_support::MongodProcess::fresh_database();
};

TEST_F(
    FriendJourneyTest, CrossRealmConsentDeletionAndReplaySurviveInstanceLoss) {
    const auto apply = request(APPLY, 1, 2);
    ASSERT_EQ(call(apply).status(), REQUEST_PENDING);
    const auto before_consent = call(request(LIST_FRIENDS, 1));
    ASSERT_EQ(before_consent.status(), OK);
    EXPECT_TRUE(before_consent.entries().empty());
    const auto pending = call(request(LIST_REQUESTS, 2), "friend-b");
    ASSERT_EQ(pending.status(), OK);
    ASSERT_EQ(pending.entries_size(), 1);
    EXPECT_EQ(pending.entries(0).name(), "角色1");
    EXPECT_EQ(
        pending.entries(0).expires_at_ms() - pending.entries(0).since_ms(),
        7 * 86400000);
    EXPECT_EQ(call(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    const auto repeated = call(request(LIST_REQUESTS, 2));
    ASSERT_EQ(repeated.entries_size(), 1);
    EXPECT_EQ(repeated.entries(0).since_ms(), pending.entries(0).since_ms());
    const auto accept = request(ACCEPT, 2, 1);
    ASSERT_EQ(call(accept, "friend-b").status(), FRIEND_ADDED);
    const auto after_consent = call(request(LIST_REQUESTS, 2));
    ASSERT_EQ(after_consent.status(), OK);
    EXPECT_TRUE(after_consent.entries().empty());
    a->crash();
    const auto own = call(request(LIST_FRIENDS, 1), "friend-b");
    const auto other = call(request(LIST_FRIENDS, 2), "friend-b");
    ASSERT_EQ(own.entries_size(), 1);
    ASSERT_EQ(other.entries_size(), 1);
    EXPECT_EQ(own.entries(0).name(), "角色2");
    EXPECT_EQ(own.entries(0).character().realm_id(), 2u);
    EXPECT_EQ(other.entries(0).character().character_id(), 11u);
    EXPECT_EQ(own.entries(0).since_ms(), other.entries(0).since_ms());
    ASSERT_EQ(call(request(REMOVE, 1, 2), "friend-b").status(), OK);
    EXPECT_EQ(call(apply, "friend-b").status(), REQUEST_PENDING);
    EXPECT_EQ(call(accept, "friend-b").status(), FRIEND_ADDED);
    for (auto owner : {1, 2}) {
        for (auto op : {LIST_REQUESTS, LIST_FRIENDS}) {
            const auto list = call(request(op, owner), "friend-b");
            ASSERT_EQ(list.status(), OK);
            EXPECT_EQ(list.entries_size(), 0);
        }
    }
}

TEST_F(FriendJourneyTest, ChecksRealmIdentityOwnershipAndMutationBinding) {
    auto req = request(APPLY, 1, 2);
    EXPECT_EQ(call(req, "friend-b", "other").status(), UNAVAILABLE);
    EXPECT_EQ(call(req, "friend-a", "realm2").status(), FORBIDDEN);
    req.set_account_id(2);
    EXPECT_EQ(call(req).status(), FORBIDDEN);
    req.set_account_id(1);
    req.set_issued_at_ms(req.issued_at_ms() - 86400000);
    EXPECT_EQ(call(req).status(), EXPIRED);
    req = request(APPLY, 1, 2);
    req.set_issued_at_ms(req.issued_at_ms() + 60000);
    EXPECT_EQ(call(req).status(), EXPIRED);
    req = request(APPLY, 1, 2);
    ASSERT_EQ(call(req).status(), REQUEST_PENDING);
    req.set_operation(REMOVE);
    EXPECT_EQ(call(req, "friend-b").status(), ID_CONFLICT);
    EXPECT_EQ(call(request(APPLY, 1, 1)).status(), INVALID);
    EXPECT_EQ(call(request(APPLY, 1, 9)).status(), CHARACTER_NOT_FOUND);
    EXPECT_EQ(call(request(REJECT, 2, 1)).status(), OK);
    EXPECT_EQ(call(request(ACCEPT, 2, 1)).status(), REQUEST_NOT_FOUND);
    EXPECT_EQ(call(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    EXPECT_EQ(call(request(APPLY, 2, 1)).status(), FRIEND_ADDED);
}

TEST_F(FriendJourneyTest, ConcurrentAcceptsCannotExceedEitherOwnersCapacity) {
    ASSERT_EQ(call(request(APPLY, 2, 1)).status(), REQUEST_PENDING);
    ASSERT_EQ(call(request(APPLY, 3, 1)).status(), REQUEST_PENDING);
    auto one = std::async(std::launch::async, [&] {
        return call(request(ACCEPT, 1, 2)).status();
    });
    auto two = call(request(ACCEPT, 1, 3), "friend-b").status();
    auto first_status = one.get();
    EXPECT_TRUE(
        (first_status == FRIEND_ADDED && two == LIST_FULL) ||
        (two == FRIEND_ADDED && first_status == LIST_FULL));
    const auto list = call(request(LIST_FRIENDS, 1));
    ASSERT_EQ(list.entries_size(), 1);
    int peer = list.entries(0).character().character_id() - 10;
    EXPECT_EQ(call(request(LIST_FRIENDS, peer)).entries_size(), 1);
    EXPECT_EQ(call(request(LIST_FRIENDS, 5 - peer)).entries_size(), 0);
}
TEST_F(FriendJourneyTest, PendingRequestSurvivesRestartWithoutRefreshingTime) {
    const auto original = request(APPLY, 1, 2);
    ASSERT_EQ(call(original).status(), REQUEST_PENDING);
    const auto before = call(request(LIST_REQUESTS, 2));
    ASSERT_EQ(before.entries_size(), 1);
    a.reset();
    b.reset();
    a.emplace(first.path());
    b.emplace(second.path());
    discover_instances();
    ASSERT_EQ(call(original, "friend-b").status(), REQUEST_PENDING);
    ASSERT_EQ(call(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    const auto after = call(request(LIST_REQUESTS, 2), "friend-b");
    ASSERT_EQ(after.status(), OK);
    ASSERT_EQ(after.entries_size(), 1);
    EXPECT_EQ(after.entries(0).SerializeAsString(), before.entries(0).SerializeAsString());
}

TEST_F(FriendJourneyTest, TwoInstancesCompeteForLastRequestSlotAndExpiredSlotReopens) {
    ASSERT_EQ(call(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    auto first_call = std::async(std::launch::async, [&] {
        return call(request(APPLY, 3, 2)).status();
    });
    const auto second_status = call(request(APPLY, 4, 2), "friend-b").status();
    const auto first_status = first_call.get();
    ASSERT_TRUE((first_status == REQUEST_PENDING && second_status == LIST_FULL) ||
                (second_status == REQUEST_PENDING && first_status == LIST_FULL));
    const auto full = call(request(LIST_REQUESTS, 2));
    ASSERT_EQ(full.entries_size(), 2);
    const auto winner_id = first_status == REQUEST_PENDING ? 13u : 14u;
    const auto loser = first_status == REQUEST_PENDING ? 4 : 3;
    const auto& db = test_support::MongodProcess::shared();
    ASSERT_EQ(db.eval(database, R"(print(db.friend_lists.updateOne(
        {"_id.id": NumberLong('12'), "requests.id": NumberLong('11')},
        {$set: {"requests.$.since": NumberLong('1')}}).modifiedCount))"), "1");
    const auto remaining = call(request(LIST_REQUESTS, 2));
    ASSERT_EQ(remaining.entries_size(), 1);
    EXPECT_EQ(remaining.entries(0).character().character_id(), winner_id);
    ASSERT_EQ(call(request(APPLY, loser, 2)).status(), REQUEST_PENDING);
    EXPECT_EQ(call(request(LIST_REQUESTS, 2)).entries_size(), 2);
}

TEST_F(FriendJourneyTest, InboxUsesCurrentProfilesAndStableOrdering) {
    ASSERT_EQ(call(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    ASSERT_EQ(call(request(APPLY, 3, 2)).status(), REQUEST_PENDING);
    const auto& db = test_support::MongodProcess::shared();
    ASSERT_EQ(db.eval(database, R"(print(db.friend_lists.updateOne(
        {"_id.id": NumberLong('12')}, {$set: {"requests.$[].since": NumberLong(String(Date.now()))}}).modifiedCount))"), "1");
    ASSERT_EQ(db.eval(database, R"(print(db.characters.updateOne(
        {_id: NumberLong('11')}, {$set: {name: "改名"}}).modifiedCount))"), "1");
    const auto list = call(request(LIST_REQUESTS, 2));
    ASSERT_EQ(list.entries_size(), 2);
    EXPECT_EQ(list.entries(0).character().character_id(), 11u);
    EXPECT_EQ(list.entries(0).name(), "改名");
    EXPECT_EQ(list.entries(1).character().character_id(), 13u);
    ASSERT_EQ(db.eval(database, "print(db.characters.deleteOne({_id: NumberLong('11')}).deletedCount)"), "1");
    const auto incomplete = call(request(LIST_REQUESTS, 2));
    EXPECT_EQ(incomplete.status(), UNAVAILABLE);
    EXPECT_TRUE(incomplete.entries().empty());
}

}
}
