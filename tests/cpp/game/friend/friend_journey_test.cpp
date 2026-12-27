#include "realmmesh/cluster/etcd_service_registry.hpp"
#include "realmmesh/common/v1/envelope.pb.h"
#include "realmmesh/game/common/friend_client.hpp"
#include "realmmesh/game/common/friend_rpc.hpp"
#include "realmmesh/game/common/player_data_store.hpp"
#include "realmmesh/game/realm/realm_sessions.hpp"
#include "realmmesh/game/realm/training_rule.hpp"
#include "realmmesh/network/client/edge_client_connection.hpp"
#include "realmmesh/network/client/tls_client_stream.hpp"
#include "realmmesh/network/tls/tls_tcp_transport.hpp"
#include "realmmesh/test_support/mesh_process.hpp"
#include "realmmesh/test_support/mongod_process.hpp"
#include "realmmesh/test_support/registration_wait.hpp"
#include "realmmesh/test_support/temporary_directory.hpp"

#include <gtest/gtest.h>
#include <httplib.h>
#include <atomic>
#include <barrier>
#include <functional>
#include <future>
#include <map>
#include <span>
#include <stdexcept>
#include <thread>
#include <vector>

namespace realm::game::friends {
namespace {
using namespace std::chrono;
using namespace common::friend_wire;
using test_support::rewrite;

class FriendJourneyTest : public ::testing::Test {
protected:
    virtual const test_support::MongodProcess& player_data() const {
        return test_support::MongodProcess::shared();
    }

    static void provision_offline(
        common::MongoPlayerDataStore& players, std::uint64_t id) {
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

    void SetUp() override {
        const auto& backend = player_data();
        common::MongoPlayerDataStore players(backend.uri(), database);
        for (std::uint64_t id = 1; id <= 4; ++id)
            provision_offline(players, id);
        configure(first.path(), "friend-a");
        configure(second.path(), "friend-b");
        etcd.wait_ready();
        a.emplace(first.path());
        b.emplace(second.path());
        discover_instances();
    }

    void TearDown() override {
        a.reset();
        b.reset();
        if (player_data().is_shared()) player_data().drop_database(database);
    }

    void discover_instances(std::size_t count = 2) {
        cluster::EtcdServiceRegistry registry({.endpoint = etcd.endpoint()});
        const auto deadline = steady_clock::now() + seconds{10};
        while (steady_clock::now() < deadline) {
            ports.clear();
            for (const auto& instance : registry.discover("friend")) {
                ASSERT_EQ(instance.endpoints.size(), 1u);
                const auto& endpoint = instance.endpoints.front();
                ASSERT_EQ(endpoint.name, "friend_internal");
                ASSERT_EQ(
                    endpoint.protocol, network::TransportProtocol::TlsTcp);
                ports[instance.instance_id] = endpoint.port;
            }
            if (ports.size() == count) break;
            std::this_thread::sleep_for(milliseconds{25});
        }
        ASSERT_EQ(ports.size(), count);
        ASSERT_TRUE(ports.contains("friend-a") && ports.contains("friend-b"));
    }

    void stop_first_instance() {
        a.reset();
        cluster::EtcdServiceRegistry registry(
            {.endpoint = etcd.endpoint(), .background_maintenance = false});
        test_support::wait_for_registration_expiry(
            registry, "friend", "friend-a", 10s, 25ms);
    }

    void restart_instances(const auto& adjust, const char* tick_rate = nullptr) {
        a.reset();
        b.reset();
        cluster::EtcdServiceRegistry registry(
            {.endpoint = etcd.endpoint(), .background_maintenance = false});
        test_support::wait_for_registration_expiry(
            registry, "friend", {}, 10s, 25ms);
        for (const auto& root : {first.path(), second.path()})
            adjust(root / "services/friend.lua");
        a.emplace(first.path(), tick_rate);
        b.emplace(second.path(), tick_rate);
        discover_instances();
    }

    void configure(
        const std::filesystem::path& root,
        const std::string& instance,
        bool restrict_limits = true) {
        test_support::copy_configs(
            root,
            test_support::read_file(
                std::filesystem::path(REALMMESH_TEST_SOURCE_DIR) /
                "deploy/friend/main.config"));
        test_support::point_player_data_at(root, player_data(), database);
        const auto config = root / "services/friend.lua";
        const std::string identity =
            instance == "friend-b" ? "friend2" : "friend";
        rewrite(config, "listen_port = 7400", "listen_port = 0");
        rewrite(config, "metrics_port = 9108", "metrics_port = 0");
        if (restrict_limits) {
            rewrite(config, "max_requests = 100", "max_requests = 2");
            rewrite(config, "max_friends = 200", "max_friends = 1");
        }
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
            "certificate_chain_file = \"" +
                (tls / (identity + ".pem")).string() + "\"");
        rewrite(
            config,
            "private_key_file_environment = \"REALMMESH_FRIEND_PRIVATE_KEY_FILE\"",
            "private_key_file = \"" + (tls / (identity + ".key")).string() +
                "\"");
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

    static FriendRequest presence(int actor, char session, bool watch = true) {
        auto req = request(SYNC_PRESENCE, actor);
        auto* update = req.add_presence_updates();
        update->set_account_id(req.account_id());
        update->set_character_id(req.actor().character_id());
        update->set_session_id(std::string(common::friend_presence_id_size, session));
        update->set_watch_updates(watch);
        req.clear_account_id();
        req.mutable_actor()->clear_character_id();
        return req;
    }

    common::FriendClientOptions caller(std::string role = "realm") const {
        return {
            .ca_file = (tls / "ca.pem").string(),
            .certificate_chain_file = (tls / (role + ".pem")).string(),
            .private_key_file = (tls / (role + ".key")).string(),
            .server_identities = {
                {"friend-a", "friend-dev-01.friend.service"},
                {"friend-b", "friend-dev-02.friend.service"}}};
    }

    network::client::TlsClientOptions credentials(
        const std::string& instance, const std::string& role) const {
        return {
            .alpn = common::friend_alpn,
            .ca_file = (tls / "ca.pem").string(),
            .certificate_chain_file = (tls / (role + ".pem")).string(),
            .private_key_file = (tls / (role + ".key")).string(),
            .server_identity = caller().server_identities.at(instance)};
    }

    static std::string frame(const FriendRequest& command) {
        ::realmmesh::protocol::common::v1::Envelope envelope;
        envelope.set_protocol_version(1);
        envelope.set_request_id(41);
        envelope.set_message_id(FRIEND_REQUEST);
        envelope.set_payload(command.SerializeAsString());
        return envelope.SerializeAsString();
    }

    FriendReply call(
        const FriendRequest& req,
        std::string instance = "friend-a",
        std::string role = {}) const {
        if (role.empty())
            role = req.actor().realm_id() == 2 ? "realm2" : "realm";
        return common::call_friend(
            "127.0.0.1",
            ports.at(instance),
            credentials(instance, role),
            req,
            steady_clock::now() + seconds{4});
    }

    common::FriendClientOptions caller_at(
        const std::string& role, const std::string& instance) const {
        auto options = caller(role);
        options.server_identities = {
            {instance, options.server_identities.at(instance)}};
        return options;
    }

    class LostReplies {
    public:
        LostReplies(const FriendJourneyTest& journey,
                    cluster::EtcdServiceRegistry& registry)
            : journey_(journey),
              listener_({
                  .name = "friend_internal",
                  .listen_address = "127.0.0.1",
                  .max_payload_size = common::friend_frame_max,
                  .tls = network::TransportConfig::TlsServerIdentity{
                      .certificate_chain_file = (journey.tls / "friend.pem").string(),
                      .private_key_file = (journey.tls / "friend.key").string(),
                      .alpn = common::friend_alpn,
                      .client_ca_file = (journey.tls / "ca.pem").string(),
                      .allowed_client_identities = {
                          "realm-dev-01.realm.service", "realm-dev-02.realm.service"}}}) {
            const auto registration = registry.register_instance(
                {.type = "friend", .instance_id = "friend-a-loss",
                 .node_id = "proxy", .zone = "test",
                 .endpoints = {listener_.local_endpoint()}, .version = "test"},
                30s);
            EXPECT_EQ(registration.status, cluster::RegistryStatus::Success);
            worker_ = std::jthread([this](std::stop_token stop) {
                while (!stop.stop_requested()) {
                    for (const auto& event : listener_.poll_once(2ms)) {
                        if (event.kind != network::TransportEventKind::MessageReceived)
                            continue;
                        receive_upstream_reply(event);
                        EXPECT_TRUE(listener_.close(event.session_id));
                    }
                }
            });
        }

        common::FriendClientOptions caller(std::string role = "realm") const {
            auto options = journey_.caller(std::move(role));
            auto first = options.server_identities.extract("friend-a");
            first.key() = "friend-a-loss";
            options.server_identities.insert(std::move(first));
            return options;
        }

        std::vector<Status> finish() {
            worker_.request_stop();
            worker_.join();
            return std::move(dropped_);
        }

    private:
        void receive_upstream_reply(const network::TransportEvent& event) {
            const auto role = event.verified_client_identity ==
                "realm-dev-02.realm.service" ? "realm2" : "realm";
            const auto deadline = steady_clock::now() + 2s;
            auto dial = network::client::TlsClientStream::dial(
                "127.0.0.1", journey_.ports.at("friend-a"),
                journey_.credentials("friend-a", role), deadline);
            ASSERT_TRUE(dial.ok());
            network::client::EdgeClientConnection upstream(
                dial.stream, common::friend_frame_max);
            ASSERT_TRUE(upstream.send_frame(event.payload, deadline));
            const auto bytes = upstream.receive_frame(deadline);
            ASSERT_TRUE(bytes);
            ::realmmesh::protocol::common::v1::Envelope envelope;
            ASSERT_TRUE(envelope.ParseFromArray(
                bytes->data(), static_cast<int>(bytes->size())));
            ASSERT_EQ(envelope.message_id(), FRIEND_REPLY);
            FriendReply reply;
            ASSERT_TRUE(reply.ParseFromString(envelope.payload()));
            dropped_.push_back(reply.status());
        }

        const FriendJourneyTest& journey_;
        network::TlsTcpTransport listener_;
        std::vector<Status> dropped_;
        std::jthread worker_;
    };

    struct RealmClients {
        explicit RealmClients(const FriendJourneyTest& journey)
            : registry({.endpoint = journey.etcd.endpoint(),
                        .background_maintenance = false}),
              realm(registry, journey.caller_at("realm", "friend-a")),
              realm2(registry, journey.caller_at("realm2", "friend-b")) {}

        common::FriendCallResult send(const FriendRequest& command) {
            auto& client = command.actor().realm_id() == 2 ? realm2 : realm;
            return client.call(command, steady_clock::now() + 4s);
        }

        FriendReply operator()(const FriendRequest& command) {
            auto result = send(command);
            EXPECT_EQ(result.state, common::FriendCallState::Replied);
            EXPECT_FALSE(result.outcome_unknown);
            return std::move(result.reply);
        }

        void expect_empty(Operation operation, int owner) {
            SCOPED_TRACE(::testing::Message() << operation << " owner " << owner);
            const auto list = (*this)(request(operation, owner));
            ASSERT_EQ(list.status(), OK);
            EXPECT_TRUE(list.entries().empty());
        }

        cluster::EtcdServiceRegistry registry;
        common::FriendClient realm;
        common::FriendClient realm2;
    };

    static std::pair<common::FriendCallResult, common::FriendCallResult>
    concurrent_calls(
        common::FriendClient& first_client, const FriendRequest& left,
        common::FriendClient& second_client, const FriendRequest& right) {
        std::barrier start(2);
        auto pending = std::async(std::launch::async, [&] {
            start.arrive_and_wait();
            return first_client.call(left, steady_clock::now() + 4s);
        });
        start.arrive_and_wait();
        auto second_result = second_client.call(right, steady_clock::now() + 4s);
        auto first_result = pending.get();
        EXPECT_NE(first_result.instance_id, second_result.instance_id);
        EXPECT_EQ(first_result.attempts, 1u);
        EXPECT_EQ(second_result.attempts, 1u);
        return {std::move(first_result), std::move(second_result)};
    }

    std::pair<common::FriendCallResult, common::FriendCallResult>
    concurrent_calls(const FriendRequest& left, const FriendRequest& right) {
        cluster::EtcdServiceRegistry registry(
            {.endpoint = etcd.endpoint(), .background_maintenance = false});
        common::FriendClient client(registry, caller());
        return concurrent_calls(client, left, client, right);
    }

    test_support::EtcdProcess etcd;
    test_support::TemporaryDirectory first{"friend-a-"}, second{"friend-b-"};
    std::optional<test_support::MeshProcess> a, b;
    std::map<std::string, std::uint16_t> ports;
    std::filesystem::path tls{REALMMESH_TEST_SERVICE_TLS_DIRECTORY};
    std::string database = test_support::MongodProcess::fresh_database();
};

TEST_F(FriendJourneyTest, RealmSessionBindsOnlyItsSelectedCharacterUntilDisplaced) {
    struct Outbox final : realm::RealmOutbox {
        void send(edge::EdgeConnectionId, std::vector<std::byte> message) override {
            selected = common::decode_character_selected(message);
        }
        void close(edge::EdgeConnectionId) override {}
        std::optional<common::CharacterSelected> selected;
    } outbox;
    common::MongoPlayerDataStore players(player_data().uri(), database);
    realm::TrainingRule rule(std::filesystem::path(REALMMESH_TEST_SOURCE_DIR) /
                             "configs/services/realm/training.lua");
    realm::RealmSessions sessions(players, rule, outbox, {});
    constexpr edge::EdgeConnectionId connection{47};
    sessions.enter(connection, 3);
    common::SelectCharacter select;
    select.set_character_id(13);
    ASSERT_TRUE(sessions.handle(connection, common::encode(select, 1)));
    const auto until = steady_clock::now() + 5s;
    while (!outbox.selected && steady_clock::now() < until) {
        sessions.complete(1);
        if (!outbox.selected) std::this_thread::sleep_for(1ms);
    }
    ASSERT_TRUE(outbox.selected);
    ASSERT_EQ(outbox.selected->character().character_id(), 13u);
    const auto wire = frame(request(BLOCK, 1, 2));
    EXPECT_FALSE(sessions.handle(connection, std::as_bytes(std::span{wire})));

    RealmClients rpc(*this);
    const auto prepare = [&](FriendRequest command, steady_clock::time_point deadline) {
        command.clear_account_id();
        command.clear_actor();
        return sessions.prepare_friend_call(connection, std::move(command), deadline);
    };
    const auto run = [&](realm::RealmSessions::FriendCall call) {
        return std::async(std::launch::async, std::move(call), std::ref(rpc.realm)).get();
    };
    EXPECT_FALSE(prepare(presence(3, 'a'), steady_clock::now() + 4s));
    EXPECT_FALSE(prepare(request(WATCH_UPDATES, 3), steady_clock::now() + 4s));
    auto mixed = presence(3, 'a');
    mixed.set_operation(LIST_FRIENDS);
    EXPECT_FALSE(prepare(mixed, steady_clock::now() + 4s));
    auto original = request(APPLY, 3, 2);
    auto expired = prepare(original, steady_clock::now());
    ASSERT_TRUE(expired);
    const auto late = run(expired);
    EXPECT_EQ(late.state, common::FriendCallState::TimedOut);
    EXPECT_EQ(late.attempts, 0u);
    auto apply = prepare(original, steady_clock::now() + 4s);
    ASSERT_TRUE(apply);
    ASSERT_EQ(run(apply).reply.status(), REQUEST_PENDING);
    EXPECT_EQ(rpc(original).status(), REQUEST_PENDING);
    original.set_operation(BLOCK);
    EXPECT_EQ(rpc(original).status(), ID_CONFLICT);

    auto block = prepare(request(BLOCK, 3, 2), steady_clock::now() + 4s);
    ASSERT_TRUE(block);
    sessions.enter({48}, 3);
    const auto stale = run(block);
    EXPECT_EQ(stale.state, common::FriendCallState::IdentityRejected);
    EXPECT_EQ(stale.reply.status(), FORBIDDEN);
    EXPECT_TRUE(stale.instance_id.empty());
    EXPECT_FALSE(stale.outcome_unknown);
    EXPECT_EQ(stale.attempts, 0u);
    const auto inbox = rpc(request(LIST_REQUESTS, 2));
    ASSERT_EQ(inbox.entries_size(), 1);
    EXPECT_EQ(inbox.entries(0).character().realm_id(), 1u);
    EXPECT_EQ(inbox.entries(0).character().character_id(), 13u);
}

TEST_F(FriendJourneyTest, PresenceBatchChecksEveryOwnerAndCannotCarryMutations) {
    auto batch = presence(1, 'a');
    EXPECT_EQ(call(batch, "friend-b", "realm2").status(), FORBIDDEN);
    EXPECT_EQ(call(request(WATCH_UPDATES, 1)).status(), INVALID);
    auto mixed = request(APPLY, 1, 2);
    *mixed.add_presence_updates() = batch.presence_updates(0);
    EXPECT_EQ(call(mixed).status(), INVALID);
    auto invalid = batch;
    invalid.clear_presence_updates();
    EXPECT_EQ(call(invalid).status(), INVALID);
    invalid = batch;
    invalid.mutable_presence_updates(0)->set_session_id("short");
    EXPECT_EQ(call(invalid).status(), INVALID);
    invalid = batch;
    invalid.mutable_presence_updates(0)->set_leaving(true);
    EXPECT_EQ(call(invalid).status(), INVALID);
    invalid = batch;
    *invalid.add_presence_updates() = batch.presence_updates(0);
    EXPECT_EQ(call(invalid).status(), INVALID);
    invalid = batch;
    invalid.mutable_target()->set_realm_id(1);
    EXPECT_EQ(call(invalid).status(), INVALID);
    *batch.add_presence_updates() = presence(3, 'b').presence_updates(0);
    batch.mutable_presence_updates(1)->set_account_id(1);
    EXPECT_EQ(call(batch).status(), FORBIDDEN);
    *batch.mutable_presence_updates(1) = presence(2, 'b').presence_updates(0);
    EXPECT_EQ(call(batch).status(), FORBIDDEN);
    EXPECT_EQ(player_data().eval(database,
        "print(db.friend_presence.countDocuments({}) + db.friend_mutations.countDocuments({}))"), "0");
    *batch.mutable_presence_updates(1) = presence(3, 'b', false).presence_updates(0);
    const auto reply = call(batch, "friend-b");
    ASSERT_EQ(reply.status(), OK);
    ASSERT_EQ(reply.presence_states_size(), 1);
    EXPECT_EQ(reply.presence_states(0).session_id(), batch.presence_updates(0).session_id());
    EXPECT_EQ(reply.presence_states(0).pending_count(), 0u);
    EXPECT_EQ(reply.presence_states(0).requests_stamp().size(), common::friend_stamp_size);
    EXPECT_EQ(reply.presence_states(0).friends_stamp().size(), common::friend_stamp_size);
    for (int i = 2; i < common::friend_presence_batch; ++i)
        *batch.add_presence_updates() = presence(1, static_cast<char>(i)).presence_updates(0);
    EXPECT_EQ(call(batch).presence_states_size(), common::friend_presence_batch - 1);
    *batch.add_presence_updates() = presence(4, 'z').presence_updates(0);
    EXPECT_EQ(call(batch).status(), INVALID);
}

TEST_F(FriendJourneyTest, PresenceBatchIsolatesDamagedListsWithoutLosingLeases) {
    ASSERT_EQ(call(request(APPLY, 2, 1)).status(), REQUEST_PENDING);
    ASSERT_EQ(call(request(APPLY, 2, 3)).status(), REQUEST_PENDING);
    auto batch = presence(1, 'a');
    *batch.add_presence_updates() = presence(3, 'b').presence_updates(0);
    *batch.add_presence_updates() = presence(1, 'c').presence_updates(0);
    *batch.add_presence_updates() = presence(4, 'd').presence_updates(0);
    const auto set_realm = [&](const std::string& value) {
        return player_data().eval(database,
            "print(db.friend_lists.updateOne({'_id.id': NumberLong('11')}, "
            "{$set: {'requests.0.realm': " + value + "}}).modifiedCount)");
    };
    for (const auto* invalid : {"NumberLong('-1')", "'invalid'"}) {
        ASSERT_EQ(set_realm(invalid), "1");
        const auto reply = call(batch);
        ASSERT_EQ(reply.status(), OK);
        ASSERT_EQ(reply.presence_states_size(), batch.presence_updates_size());
        for (int i = 0; i < batch.presence_updates_size(); ++i) {
            const auto& state = reply.presence_states(i);
            EXPECT_EQ(state.session_id(), batch.presence_updates(i).session_id());
            const bool damaged = i == 0 || i == 2;
            EXPECT_EQ(state.snapshot_unavailable(), damaged);
            EXPECT_EQ(state.pending_count(), i == 1 ? 1u : 0u);
            EXPECT_EQ(state.requests_stamp().size(), damaged ? 0u : common::friend_stamp_size);
            EXPECT_EQ(state.friends_stamp().size(), damaged ? 0u : common::friend_stamp_size);
        }
        EXPECT_EQ(player_data().eval(database,
            "print(db.friend_presence.countDocuments({closed:false,expires_at:{$gt:new Date()}}))"), "4");
        EXPECT_EQ(call(request(LIST_REQUESTS, 1), "friend-b").status(), UNAVAILABLE);
    }
    ASSERT_EQ(set_realm("NumberLong('2')"), "1");
    const auto restored = call(batch, "friend-b");
    ASSERT_EQ(restored.status(), OK);
    ASSERT_EQ(restored.presence_states_size(), 4);
    for (int i : {0, 2}) {
        EXPECT_FALSE(restored.presence_states(i).snapshot_unavailable());
        EXPECT_EQ(restored.presence_states(i).pending_count(), 1u);
        EXPECT_EQ(restored.presence_states(i).requests_stamp().size(), common::friend_stamp_size);
        EXPECT_EQ(restored.presence_states(i).friends_stamp().size(), common::friend_stamp_size);
    }
}

TEST_F(FriendJourneyTest, OnlyFriendsSeeLiveLeasesAcrossInstancesAndLateCloses) {
    const auto observer = presence(2, 'c');
    const auto first_session = presence(1, 'a', false);
    auto leave = first_session;
    leave.mutable_presence_updates(0)->set_leaving(true);
    const auto friend_status = [&](Presence expected) {
        const auto reply = call(request(LIST_FRIENDS, 2), "friend-b");
        ASSERT_EQ(reply.status(), OK);
        ASSERT_EQ(reply.entries_size(), 1);
        EXPECT_EQ(reply.entries(0).presence(), expected);
        EXPECT_TRUE(reply.presence_states().empty());
    };
    const auto baseline = call(observer);
    ASSERT_EQ(baseline.presence_states_size(), 1);
    const auto empty = baseline.presence_states(0);
    ASSERT_EQ(call(first_session).status(), OK);
    const auto apply = request(APPLY, 1, 2);
    ASSERT_EQ(call(apply).status(), REQUEST_PENDING);
    const auto inbox = call(request(LIST_REQUESTS, 2), "friend-b");
    ASSERT_EQ(inbox.entries_size(), 1);
    EXPECT_EQ(inbox.entries(0).presence(), PRESENCE_UNSPECIFIED);
    const auto pending = call(observer, "friend-b");
    ASSERT_EQ(pending.presence_states_size(), 1);
    EXPECT_EQ(pending.presence_states(0).pending_count(), 1u);
    EXPECT_NE(pending.presence_states(0).requests_stamp(), empty.requests_stamp());
    EXPECT_EQ(pending.presence_states(0).friends_stamp(), empty.friends_stamp());
    ASSERT_EQ(call(apply, "friend-b").status(), REQUEST_PENDING);
    EXPECT_EQ(call(observer).SerializeAsString(), pending.SerializeAsString());
    ASSERT_EQ(call(request(ACCEPT, 2, 1)).status(), FRIEND_ADDED);
    const auto joined = call(observer);
    ASSERT_EQ(joined.presence_states_size(), 1);
    EXPECT_EQ(joined.presence_states(0).pending_count(), 0u);
    EXPECT_EQ(joined.presence_states(0).requests_stamp(), empty.requests_stamp());
    EXPECT_NE(joined.presence_states(0).friends_stamp(), empty.friends_stamp());
    friend_status(ONLINE);
    ASSERT_EQ(call(leave, "friend-b").status(), OK);
    friend_status(OFFLINE);
    ASSERT_EQ(call(first_session).status(), OK);
    friend_status(OFFLINE);
    const auto offline = call(observer);
    ASSERT_EQ(offline.presence_states_size(), 1);
    EXPECT_NE(offline.presence_states(0).friends_stamp(), joined.presence_states(0).friends_stamp());
    ASSERT_EQ(call(presence(1, 'b', false)).status(), OK);
    ASSERT_EQ(call(leave).status(), OK);
    friend_status(ONLINE);
    EXPECT_EQ(call(observer, "friend-b").SerializeAsString(), joined.SerializeAsString());
    ASSERT_EQ(player_data().eval(database, R"(print(db.friend_presence.updateMany(
        {closed:false}, {$set:{expires_at:new Date(0)}}).modifiedCount))"), "2");
    friend_status(OFFLINE);
    ASSERT_EQ(call(presence(1, 'b', false)).status(), OK);
    friend_status(ONLINE);
    ASSERT_EQ(call(request(BLOCK, 2, 1)).status(), OK);
    const auto blocked = call(request(LIST_BLOCKLIST, 2), "friend-b");
    ASSERT_EQ(blocked.entries_size(), 1);
    EXPECT_EQ(blocked.entries(0).presence(), PRESENCE_UNSPECIFIED);
    EXPECT_EQ(call(observer).SerializeAsString(), baseline.SerializeAsString());
}

TEST_F(FriendJourneyTest, RequestStampsNoticeReplacementAndExpiryEvenAtEqualCount) {
    const auto observer = presence(1, 'a');
    ASSERT_EQ(call(request(APPLY, 2, 1)).status(), REQUEST_PENDING);
    const auto previous = call(observer);
    ASSERT_EQ(previous.presence_states_size(), 1);
    ASSERT_EQ(call(request(REJECT, 1, 2)).status(), OK);
    ASSERT_EQ(call(request(APPLY, 3, 1)).status(), REQUEST_PENDING);
    const auto next = call(observer, "friend-b");
    ASSERT_EQ(next.presence_states_size(), 1);
    EXPECT_EQ(previous.presence_states(0).pending_count(), 1u);
    EXPECT_EQ(next.presence_states(0).pending_count(), 1u);
    EXPECT_NE(previous.presence_states(0).requests_stamp(), next.presence_states(0).requests_stamp());
    EXPECT_EQ(previous.presence_states(0).friends_stamp(), next.presence_states(0).friends_stamp());
    ASSERT_EQ(player_data().eval(database, R"(print(db.friend_lists.updateOne(
        {"_id.id":NumberLong('11')}, {$set:{"requests.0.since":NumberLong('1')}}).modifiedCount))"), "1");
    const auto expired = call(observer);
    ASSERT_EQ(expired.presence_states_size(), 1);
    EXPECT_EQ(expired.presence_states(0).pending_count(), 0u);
    EXPECT_NE(next.presence_states(0).requests_stamp(), expired.presence_states(0).requests_stamp());
}

TEST_F(FriendJourneyTest, ClientTracksJoinsAndRemovalWithoutCharacterAffinity) {
    cluster::EtcdServiceRegistry registry(
        {.endpoint = etcd.endpoint(), .background_maintenance = false});
    common::FriendClient client(registry, caller());
    const auto read = [&] {
        return client.call(request(LIST_FRIENDS, 1), steady_clock::now() + 3s);
    };
    const auto one = read();
    const auto two = read();
    ASSERT_EQ(one.reply.status(), OK);
    ASSERT_EQ(two.reply.status(), OK);
    EXPECT_NE(one.instance_id, two.instance_id);

    stop_first_instance();
    registry.poll_once();
    const auto remaining = read();
    EXPECT_EQ(remaining.instance_id, "friend-b");
    EXPECT_EQ(remaining.attempts, 1u);
    EXPECT_EQ(remaining.reply.status(), OK);

    a.emplace(first.path());
    discover_instances();
    registry.poll_once();
    const auto joined = read();
    const auto next = read();
    ASSERT_EQ(joined.reply.status(), OK);
    ASSERT_EQ(next.reply.status(), OK);
    EXPECT_NE(joined.instance_id, next.instance_id);
}

TEST_F(FriendJourneyTest, ClientSwitchesOnCrashAndRejoinsAfterLeaseExpiry) {
    cluster::EtcdServiceRegistry registry(
        {.endpoint = etcd.endpoint(), .background_maintenance = false});
    common::FriendClient sender(registry, caller());
    auto owner = caller("realm2");
    owner.server_identities.erase("friend-b");
    common::FriendClient receiver(registry, owner);
    const auto apply = request(APPLY, 1, 2);
    a->crash();
    const auto sent = sender.call(apply, steady_clock::now() + 3s);
    ASSERT_EQ(sent.reply.status(), REQUEST_PENDING);
    EXPECT_EQ(sent.attempts, 2u);
    EXPECT_EQ(sent.instance_id, "friend-b");
    const auto list = request(LIST_REQUESTS, 2);
    const auto before = call(list, "friend-b");
    ASSERT_EQ(before.entries_size(), 1);

    test_support::wait_for_registration_expiry(
        registry, "friend", "friend-a", 12s, 20ms);
    registry.poll_once();
    const auto missing = receiver.call(list, steady_clock::now() + 2s);
    EXPECT_EQ(missing.reply.status(), UNAVAILABLE);
    EXPECT_EQ(missing.state, common::FriendCallState::NoInstance);
    EXPECT_EQ(missing.attempts, 0u);
    a.emplace(first.path());
    discover_instances();
    registry.poll_once();
    b->crash();
    const auto recovered = receiver.call(list, steady_clock::now() + 3s);
    ASSERT_EQ(recovered.reply.status(), OK);
    EXPECT_EQ(recovered.instance_id, "friend-a");
    EXPECT_EQ(recovered.reply.SerializeAsString(), before.SerializeAsString());
}

TEST_F(
    FriendJourneyTest, DelayedRenewalCannotReplaceOrRemoveTheNewFriendInstance) {
    cluster::EtcdServiceRegistry registry(
        {.endpoint = etcd.endpoint(), .background_maintenance = false});
    auto options = caller();
    options.server_identities.erase("friend-b");
    common::FriendClient sender(registry, options);
    const auto before = registry.discover("friend");
    ASSERT_EQ(before.size(), 2u);
    ASSERT_EQ(before.front().instance_id, "friend-a");
    stop_first_instance();
    const auto old = registry.register_instance(before.front(), 1s);
    ASSERT_EQ(old.status, cluster::RegistryStatus::Success);
    ASSERT_TRUE(registry.refresh_registration(old.id));
    const auto wait_for_expiry = [&] {
        test_support::wait_for_registration_expiry(
            registry, "friend", "friend-a", 6s, 20ms);
    };
    wait_for_expiry();
    ASSERT_TRUE(registry.refresh_registration(old.id));
    EXPECT_EQ(test_support::registration_state(registry, "friend", "friend-a"),
              test_support::RegistrationState::Present);
    wait_for_expiry();
    registry.poll_once();
    const auto apply = request(APPLY, 1, 2);
    EXPECT_EQ(sender.call(apply, steady_clock::now() + 2s).state,
              common::FriendCallState::NoInstance);

    a.emplace(first.path());
    discover_instances();
    EXPECT_EQ(registry.register_instance(before.front(), 5s).status,
              cluster::RegistryStatus::AlreadyExists);
    EXPECT_FALSE(registry.refresh_registration(old.id));
    registry.poll_once();
    const auto sent = sender.call(apply, steady_clock::now() + 2s);
    EXPECT_EQ(sent.reply.status(), REQUEST_PENDING);
    EXPECT_EQ(sent.instance_id, "friend-a");

    static_cast<void>(registry.unregister_instance(old.id));
    registry.poll_once();
    const auto confirmed = sender.call(apply, steady_clock::now() + 2s);
    ASSERT_EQ(confirmed.reply.status(), REQUEST_PENDING);
    EXPECT_EQ(confirmed.attempts, 1u);
    const auto inbox = call(request(LIST_REQUESTS, 2), "friend-b");
    ASSERT_EQ(inbox.status(), OK);
    ASSERT_EQ(inbox.entries_size(), 1);
    EXPECT_EQ(inbox.entries(0).character().character_id(), 11u);
}

TEST_F(FriendJourneyTest, ClientStopsAtIdentityAndBusinessRejections) {
    cluster::EtcdServiceRegistry registry(
        {.endpoint = etcd.endpoint(), .background_maintenance = false});
    auto wrong = caller();
    wrong.server_identities.at("friend-a") = "friend-dev-02.friend.service";
    common::FriendClient mismatched(registry, wrong);
    const auto apply = request(APPLY, 1, 2);
    const auto failed = mismatched.call(apply, steady_clock::now() + 3s);
    EXPECT_EQ(failed.reply.status(), UNAVAILABLE);
    EXPECT_EQ(failed.state, common::FriendCallState::IdentityRejected);
    EXPECT_FALSE(failed.outcome_unknown);
    EXPECT_EQ(failed.attempts, 1u);
    EXPECT_EQ(failed.instance_id, "friend-a");
    common::FriendClient unauthorized(registry, caller("other"));
    const auto denied = unauthorized.call(apply, steady_clock::now() + 3s);
    EXPECT_EQ(denied.state, common::FriendCallState::IdentityRejected);
    EXPECT_EQ(denied.attempts, 1u);
    EXPECT_FALSE(denied.outcome_unknown);
    for (const auto& name :
         {std::string(".friend.service"),
          caller().server_identities.at("friend-a") + '\0' + "extra"}) {
        auto options = caller();
        options.server_identities.at("friend-a") = name;
        common::FriendClient malformed(registry, options);
        const auto result =
            malformed.call(request(LIST_FRIENDS, 1), steady_clock::now() + 2s);
        EXPECT_EQ(result.state, common::FriendCallState::IdentityRejected);
        EXPECT_EQ(result.attempts, 1u);
    }
    const auto inbox = call(request(LIST_REQUESTS, 2), "friend-b");
    ASSERT_EQ(inbox.status(), OK);
    EXPECT_TRUE(inbox.entries().empty());

    common::FriendClient client(registry, caller());
    const auto check = [&](const FriendRequest& command, Status expected) {
        const auto result = client.call(command, steady_clock::now() + 3s);
        EXPECT_EQ(result.state, common::FriendCallState::Replied);
        EXPECT_FALSE(result.outcome_unknown);
        EXPECT_EQ(result.attempts, 1u);
        EXPECT_EQ(result.reply.status(), expected);
        EXPECT_TRUE(result.reply.entries().empty());
    };
    check(request(APPLY, 2, 1), FORBIDDEN);
    check(request(APPLY, 1, 1), INVALID);
    check(request(APPLY, 1, 9), CHARACTER_NOT_FOUND);
    auto invalid = apply;
    invalid.mutable_target()->set_realm_id(0);
    check(invalid, INVALID);
    invalid = apply;
    invalid.clear_mutation_id();
    check(invalid, INVALID);
    check(apply, REQUEST_PENDING);

    auto query = request(LIST_REQUESTS, 2);
    check(query, FORBIDDEN);
    query.mutable_actor()->set_realm_id(1);
    check(query, FORBIDDEN);
    query = request(LIST_REQUESTS, 1);
    query.set_account_id(3);
    check(query, FORBIDDEN);
    query = request(LIST_REQUESTS, 1);
    *query.mutable_target() = apply.target();
    check(query, INVALID);
    query.clear_target();
    query.set_mutation_id(apply.mutation_id());
    check(query, INVALID);
    query.clear_mutation_id();
    query.set_issued_at_ms(apply.issued_at_ms());
    check(query, INVALID);
    common::FriendClient receiver(registry, caller("realm2"));
    const auto owner = receiver.call(
        request(LIST_REQUESTS, 2), steady_clock::now() + 3s);
    ASSERT_EQ(owner.reply.status(), OK);
    ASSERT_EQ(owner.reply.entries_size(), 1);
    EXPECT_EQ(owner.reply.entries(0).character().realm_id(), 1u);
    EXPECT_EQ(owner.reply.entries(0).character().character_id(), 11u);

    auto changed = apply;
    changed.set_account_id(3);
    changed.mutable_actor()->set_character_id(13);
    check(changed, ID_CONFLICT);
    changed = apply;
    *changed.mutable_target() = request(APPLY, 1, 3).target();
    check(changed, ID_CONFLICT);
    changed = apply;
    changed.set_issued_at_ms(apply.issued_at_ms() - 1);
    check(changed, ID_CONFLICT);
    changed.set_issued_at_ms(apply.issued_at_ms() - 86400000);
    check(changed, EXPIRED);
}

TEST_F(
    FriendJourneyTest, LostCommittedReplyKeepsOriginalIdentityAcrossInstances) {
    cluster::EtcdServiceRegistry registry(
        {.endpoint = etcd.endpoint(), .background_maintenance = false});
    LostReplies proxy(*this, registry);
    auto only_a = proxy.caller();
    only_a.server_identities.erase("friend-b");
    common::FriendClient isolated(registry, only_a);
    const auto apply = request(APPLY, 1, 2);
    const auto lost = isolated.call(apply, steady_clock::now() + 2s);
    ASSERT_EQ(lost.reply.status(), UNAVAILABLE);
    EXPECT_TRUE(lost.outcome_unknown);
    EXPECT_EQ(lost.attempts, 1u);
    const auto inbox = call(request(LIST_REQUESTS, 2), "friend-b");
    ASSERT_EQ(inbox.status(), OK);
    ASSERT_EQ(inbox.entries_size(), 1);
    EXPECT_EQ(inbox.entries(0).character().character_id(), 11u);

    auto wrong_b = proxy.caller();
    wrong_b.server_identities.at("friend-b") = "friend-dev-01.friend.service";
    common::FriendClient unresolved(registry, wrong_b);
    const auto mixed = unresolved.call(apply, steady_clock::now() + 3s);
    EXPECT_EQ(mixed.state, common::FriendCallState::IdentityRejected);
    EXPECT_TRUE(mixed.outcome_unknown);
    EXPECT_EQ(mixed.attempts, 2u);

    common::FriendClient receiver(registry, proxy.caller("realm2"));
    const auto accept = request(ACCEPT, 2, 1);
    const auto recovered = receiver.call(accept, steady_clock::now() + 4s);
    ASSERT_EQ(recovered.reply.status(), FRIEND_ADDED);
    EXPECT_FALSE(recovered.outcome_unknown);
    EXPECT_EQ(recovered.attempts, 2u);
    EXPECT_EQ(recovered.instance_id, "friend-b");
    EXPECT_EQ(proxy.finish(), (std::vector<Status>{
        REQUEST_PENDING, REQUEST_PENDING, FRIEND_ADDED}));
    ASSERT_EQ(call(request(REMOVE, 1, 2), "friend-b").status(), OK);
    EXPECT_EQ(call(accept, "friend-b").status(), FRIEND_ADDED);
    EXPECT_EQ(call(apply, "friend-b").status(), REQUEST_PENDING);
    for (auto op : {LIST_REQUESTS, LIST_FRIENDS}) {
        const auto after = call(request(op, 2), "friend-b");
        ASSERT_EQ(after.status(), OK);
        EXPECT_TRUE(after.entries().empty());
    }
}

class FriendFaultJourneyTest : public FriendJourneyTest {
protected:
    const test_support::MongodProcess& player_data() const override {
        return isolated;
    }

    void block_next_read() {
        static_cast<void>(isolated.eval("admin", R"js(
const result = db.runCommand({configureFailPoint: 'failCommand', mode: {times: 1},
    data: {failCommands: ['find'], blockConnection: true, blockTimeMS: 3000}});
if (!result.ok) throw new Error(JSON.stringify(result));
)js"));
    }

    void wait_for_blocked_read() {
        static_cast<void>(isolated.eval("admin", R"js(
const result = db.runCommand({waitForFailPoint: 'failCommand',
    timesEntered: 1, maxTimeMS: 3000});
if (!result.ok) throw new Error(JSON.stringify(result));
)js"));
    }

    void fail_commit(std::string_view mode) {
        static_cast<void>(isolated.eval(
            "admin",
            R"js(
const result = db.runCommand({configureFailPoint: 'failCommand', mode: )js" +
                std::string(mode) + R"js(, data: {
    failCommands: ['commitTransaction'],
    writeConcernError: {code: 64, codeName: 'WriteConcernFailed',
                        errmsg: 'injected commit acknowledgement failure'},
    errorLabels: ['UnknownTransactionCommitResult']
}});
if (!result.ok) throw new Error(JSON.stringify(result));
)js"));
    }

    test_support::MongodProcess isolated{
        test_support::MongodProcess::TestCommands::Enabled};
};

TEST_F(FriendFaultJourneyTest, ConsentCannotUseARequestExpiredBeforeSnapshot) {
    stop_first_instance();
    rewrite(
        first.path() / "services/friend.lua",
        "request_lifetime_seconds = 604800",
        "request_lifetime_seconds = 2");
    rewrite(
        first.path() / "common/player_data.lua",
        "socket_timeout_ms = 2000",
        "socket_timeout_ms = 5000");
    a.emplace(first.path());
    discover_instances();
    cluster::EtcdServiceRegistry registry(
        {.endpoint = etcd.endpoint(), .background_maintenance = false});
    common::FriendClient sender(registry, caller());
    auto only_a = caller("realm2");
    only_a.server_identities.erase("friend-b");
    common::FriendClient receiver(registry, only_a);
    const auto apply =
        sender.call(request(APPLY, 1, 2), steady_clock::now() + 4s);
    ASSERT_EQ(apply.instance_id, "friend-a");
    ASSERT_EQ(apply.reply.status(), REQUEST_PENDING);
    const auto inbox =
        receiver.call(request(LIST_REQUESTS, 2), steady_clock::now() + 4s);
    ASSERT_EQ(inbox.reply.status(), OK);
    ASSERT_EQ(inbox.reply.entries_size(), 1);
    const auto expires = inbox.reply.entries(0).expires_at_ms();

    block_next_read();
    const auto accept = request(ACCEPT, 2, 1);
    ASSERT_LT(accept.issued_at_ms(), expires);
    const auto outcome = receiver.call(accept, steady_clock::now() + 5s);
    EXPECT_GE(system_clock::now().time_since_epoch(), milliseconds{expires});
    ASSERT_EQ(outcome.reply.status(), REQUEST_NOT_FOUND);
    EXPECT_FALSE(outcome.outcome_unknown);
    const auto list =
        sender.call(request(LIST_FRIENDS, 1), steady_clock::now() + 4s);
    ASSERT_EQ(list.instance_id, "friend-b");
    ASSERT_EQ(list.reply.status(), OK);
    EXPECT_TRUE(list.reply.entries().empty());
}

TEST_F(FriendFaultJourneyTest, UnknownCommitCanBeResolvedOnAnotherInstance) {
    cluster::EtcdServiceRegistry registry(
        {.endpoint = etcd.endpoint(), .background_maintenance = false});
    common::FriendClient client(registry, caller());
    const auto apply = request(APPLY, 1, 2);
    fail_commit("'alwaysOn'");
    const auto uncertain = client.call(apply, steady_clock::now() + 4s);
    fail_commit("'off'");
    EXPECT_EQ(uncertain.reply.status(), UNAVAILABLE);
    EXPECT_TRUE(uncertain.outcome_unknown);
    EXPECT_EQ(uncertain.attempts, 2u);
    const auto inbox = call(request(LIST_REQUESTS, 2), "friend-b");
    ASSERT_EQ(inbox.status(), OK);
    ASSERT_EQ(inbox.entries_size(), 1);

    common::FriendClient receiver(registry, caller("realm2"));
    const auto accept = request(ACCEPT, 2, 1);
    fail_commit("{times: 1}");
    const auto resolved = receiver.call(accept, steady_clock::now() + 4s);
    ASSERT_EQ(resolved.reply.status(), FRIEND_ADDED);
    EXPECT_EQ(resolved.attempts, 2u);
    EXPECT_EQ(resolved.instance_id, "friend-b");
    EXPECT_FALSE(resolved.outcome_unknown);
    const auto confirmed = client.call(apply, steady_clock::now() + 3s);
    EXPECT_EQ(confirmed.reply.status(), REQUEST_PENDING);
    EXPECT_FALSE(confirmed.outcome_unknown);
    EXPECT_EQ(confirmed.instance_id, "friend-b");
    EXPECT_EQ(call(request(LIST_FRIENDS, 2)).entries_size(), 1);
    EXPECT_TRUE(call(request(LIST_REQUESTS, 2)).entries().empty());
}

TEST_F(FriendFaultJourneyTest, SingleDeadlineCoversBlockedAttemptsAndRecovery) {
    cluster::EtcdServiceRegistry registry(
        {.endpoint = etcd.endpoint(), .background_maintenance = false});
    common::FriendClient client(registry, caller());
    const auto apply = request(APPLY, 1, 2);
    const auto stale = client.call(apply, steady_clock::now() - 1ms);
    EXPECT_EQ(stale.state, common::FriendCallState::TimedOut);
    EXPECT_EQ(stale.attempts, 0u);
    EXPECT_FALSE(stale.outcome_unknown);

    isolated.pause();
    const auto start = steady_clock::now();
    const auto result = client.call(apply, start + 500ms);
    const auto elapsed = steady_clock::now() - start;
    isolated.resume();
    EXPECT_LT(elapsed, 900ms);
    EXPECT_EQ(result.state, common::FriendCallState::TimedOut);
    EXPECT_EQ(result.attempts, 2u);
    EXPECT_TRUE(result.outcome_unknown);
    const auto retry = client.call(apply, steady_clock::now() + 4s);
    ASSERT_EQ(retry.reply.status(), REQUEST_PENDING);
    EXPECT_FALSE(retry.outcome_unknown);
    const auto read = call(request(LIST_REQUESTS, 2));
    ASSERT_EQ(read.status(), OK);
    EXPECT_EQ(read.entries_size(), 1);
}

TEST_F(FriendFaultJourneyTest, BusyCallerRefusesQueuedWorkAndRestoresCapacity) {
    cluster::EtcdServiceRegistry registry(
        {.endpoint = etcd.endpoint(), .background_maintenance = false});
    auto options = caller();
    for (const auto invalid : {0u, 65u}) {
        options.max_in_flight = invalid;
        EXPECT_THROW(
            common::FriendClient(registry, options), std::invalid_argument);
    }
    options.max_in_flight = 1;
    common::FriendClient client(registry, options);
    block_next_read();
    auto stalled = std::async(std::launch::async, [&] {
        return client.call(request(LIST_FRIENDS, 1), steady_clock::now() + 4s);
    });
    wait_for_blocked_read();
    const auto overloaded =
        client.call(request(APPLY, 1, 2), steady_clock::now() + 500ms);
    EXPECT_EQ(overloaded.reply.status(), BUSY);
    EXPECT_EQ(overloaded.state, common::FriendCallState::Busy);
    EXPECT_EQ(overloaded.attempts, 0u);
    EXPECT_FALSE(overloaded.outcome_unknown);
    const auto recovered = stalled.get();
    EXPECT_EQ(recovered.reply.status(), OK);
    EXPECT_EQ(recovered.attempts, 2u);
    EXPECT_EQ(recovered.instance_id, "friend-b");
    const auto next =
        client.call(request(LIST_FRIENDS, 1), steady_clock::now() + 2s);
    EXPECT_EQ(next.reply.status(), OK);
    const auto inbox = call(request(LIST_REQUESTS, 2));
    ASSERT_EQ(inbox.status(), OK);
    EXPECT_TRUE(inbox.entries().empty());
}

TEST_F(
    FriendFaultJourneyTest, StopInterruptsOutstandingReadAndClosesAdmission) {
    cluster::EtcdServiceRegistry registry(
        {.endpoint = etcd.endpoint(), .watch_interval = 20ms});
    common::FriendClient client(registry, caller());
    block_next_read();
    auto pending = std::async(std::launch::async, [&] {
        return client.call(request(APPLY, 1, 2), steady_clock::now() + 5s);
    });
    wait_for_blocked_read();
    const auto before = steady_clock::now();
    client.stop();
    EXPECT_LT(steady_clock::now() - before, 750ms);
    ASSERT_EQ(pending.wait_for(500ms), std::future_status::ready);
    const auto result = pending.get();
    EXPECT_EQ(result.state, common::FriendCallState::Stopped);
    EXPECT_TRUE(result.outcome_unknown);
    EXPECT_EQ(result.attempts, 1u);
    client.stop();
    const auto rejected =
        client.call(request(LIST_FRIENDS, 1), steady_clock::now() + 1s);
    EXPECT_EQ(rejected.state, common::FriendCallState::Stopped);
    EXPECT_FALSE(rejected.outcome_unknown);
    EXPECT_EQ(rejected.attempts, 0u);
}

TEST_F(FriendJourneyTest, MissingSnapshotDiffersFromNoApprovedInstance) {
    cluster::EtcdServiceRegistry registry(
        {.endpoint = etcd.endpoint(),
         .request_timeout = 100ms,
         .background_maintenance = false});
    etcd.pause();
    common::FriendClient client(registry, caller());
    const auto read = request(LIST_FRIENDS, 1);
    const auto unavailable = client.call(read, steady_clock::now() + 1s);
    etcd.resume();
    EXPECT_EQ(unavailable.attempts, 0u);
    EXPECT_EQ(unavailable.state, common::FriendCallState::Unavailable);
    etcd.wait_ready();
    registry.poll_once();
    const auto recovered = client.call(read, steady_clock::now() + 2s);
    EXPECT_EQ(recovered.reply.status(), OK);
    EXPECT_EQ(recovered.attempts, 1u);
    auto excluded = caller();
    excluded.server_identities.clear();
    common::FriendClient restricted(registry, excluded);
    const auto denied = restricted.call(read, steady_clock::now() + 1s);
    EXPECT_EQ(denied.state, common::FriendCallState::NoInstance);
    EXPECT_EQ(denied.attempts, 0u);
}

TEST_F(FriendFaultJourneyTest, BusyInstanceCannotBlockAnotherInstance) {
    stop_first_instance();
    rewrite(
        first.path() / "common/player_data.lua",
        isolated.uri(),
        isolated.uri() + "&maxPoolSize=1");
    rewrite(
        first.path() / "common/player_data.lua",
        "socket_timeout_ms = 2000",
        "socket_timeout_ms = 5000");
    a.emplace(first.path());
    discover_instances();
    cluster::EtcdServiceRegistry registry(
        {.endpoint = etcd.endpoint(), .background_maintenance = false});
    common::FriendClient client(registry, caller());
    block_next_read();
    auto holding = std::async(std::launch::async, [&] {
        return call(request(LIST_FRIENDS, 1), "friend-a");
    });
    wait_for_blocked_read();
    const auto apply = request(APPLY, 1, 2);
    auto only_a = caller();
    only_a.server_identities.erase("friend-b");
    common::FriendClient restricted(registry, only_a);
    const auto busy = restricted.call(apply, steady_clock::now() + 2s);
    ASSERT_EQ(busy.reply.status(), BUSY);
    EXPECT_EQ(busy.state, common::FriendCallState::Busy);
    EXPECT_EQ(busy.attempts, 1u);
    EXPECT_FALSE(busy.outcome_unknown);
    const auto result = client.call(apply, steady_clock::now() + 2s);
    EXPECT_EQ(result.attempts, 2u);
    EXPECT_EQ(result.instance_id, "friend-b");
    EXPECT_EQ(result.reply.status(), REQUEST_PENDING);
    EXPECT_FALSE(result.outcome_unknown);
    EXPECT_EQ(holding.get().status(), OK);
    const auto inbox = call(request(LIST_REQUESTS, 2), "friend-a");
    ASSERT_EQ(inbox.status(), OK);
    EXPECT_EQ(inbox.entries_size(), 1);
}

TEST_F(FriendJourneyTest, ConcurrentReplayResolvesOneMutationAcrossInstances) {
    ASSERT_EQ(call(request(APPLY, 2, 1), "friend-b").status(), REQUEST_PENDING);
    const auto accept = request(ACCEPT, 1, 2);
    const auto [left, right] = concurrent_calls(accept, accept);
    ASSERT_EQ(left.reply.status(), FRIEND_ADDED);
    ASSERT_EQ(right.reply.status(), FRIEND_ADDED);
    EXPECT_FALSE(left.outcome_unknown);
    EXPECT_FALSE(right.outcome_unknown);
    const auto list = call(request(LIST_FRIENDS, 1));
    ASSERT_EQ(list.status(), OK);
    ASSERT_EQ(list.entries_size(), 1);
    EXPECT_EQ(list.entries(0).character().character_id(), 12u);
    ASSERT_EQ(call(request(REMOVE, 1, 2), "friend-b").status(), OK);
    ASSERT_EQ(call(accept).status(), FRIEND_ADDED);
    for (auto owner : {1, 2}) {
        const auto after = call(request(LIST_FRIENDS, owner), "friend-b");
        ASSERT_EQ(after.status(), OK);
        EXPECT_TRUE(after.entries().empty());
    }
}

TEST_F(FriendJourneyTest, RetryBudgetLimitsContactWithStaleRegistrations) {
    test_support::TemporaryDirectory extra1{"friend-a2-"}, extra2{"friend-a3-"};
    configure(extra1.path(), "friend-a2");
    configure(extra2.path(), "friend-a3");
    test_support::MeshProcess a2(extra1.path()), a3(extra2.path());
    discover_instances(4);
    cluster::EtcdServiceRegistry registry(
        {.endpoint = etcd.endpoint(), .background_maintenance = false});
    auto options = caller();
    for (const auto* id : {"friend-a2", "friend-a3"})
        options.server_identities[id] =
            options.server_identities.at("friend-a");
    common::FriendClient client(registry, options);
    a->crash();
    a2.crash();
    a3.crash();
    const auto apply = request(APPLY, 1, 2);
    const auto limited = client.call(apply, steady_clock::now() + 3s);
    EXPECT_EQ(limited.state, common::FriendCallState::Unavailable);
    EXPECT_EQ(limited.attempts, 3u);
    EXPECT_EQ(limited.instance_id, "friend-a3");
    EXPECT_FALSE(limited.outcome_unknown);
    const auto retry = client.call(apply, steady_clock::now() + 3s);
    EXPECT_EQ(retry.reply.status(), REQUEST_PENDING);
    EXPECT_EQ(retry.attempts, 3u);
    EXPECT_EQ(retry.instance_id, "friend-b");
    const auto after = call(request(LIST_REQUESTS, 2), "friend-b");
    ASSERT_EQ(after.status(), OK);
    EXPECT_EQ(after.entries_size(), 1);
}

TEST_F(FriendJourneyTest, StalledHandshakeLeavesTimeForAnotherInstance) {
    cluster::EtcdServiceRegistry registry(
        {.endpoint = etcd.endpoint(), .background_maintenance = false});
    auto only_a = caller();
    only_a.server_identities.erase("friend-b");
    common::FriendClient restricted(registry, only_a);
    common::FriendClient client(registry, caller());
    const auto apply = request(APPLY, 1, 2);
    a->pause();
    const auto blocked = restricted.call(apply, steady_clock::now() + 300ms);
    const auto deadline = steady_clock::now() + 2s;
    const auto recovered = client.call(apply, deadline);
    const auto finished = steady_clock::now();
    a->resume();
    EXPECT_EQ(blocked.state, common::FriendCallState::TimedOut);
    EXPECT_EQ(blocked.attempts, 1u);
    EXPECT_FALSE(blocked.outcome_unknown);
    EXPECT_LT(finished, deadline);
    EXPECT_EQ(recovered.attempts, 2u);
    EXPECT_EQ(recovered.instance_id, "friend-b");
    EXPECT_FALSE(recovered.outcome_unknown);
    ASSERT_EQ(recovered.reply.status(), REQUEST_PENDING);
    const auto inbox = call(request(LIST_REQUESTS, 2), "friend-a");
    ASSERT_EQ(inbox.status(), OK);
    ASSERT_EQ(inbox.entries_size(), 1);
    EXPECT_EQ(inbox.entries(0).character().character_id(), 11u);
}

TEST_F(FriendJourneyTest, BackgroundWatchKeepsLastSnapshotAndFindsReplacement) {
    cluster::EtcdServiceRegistry registry(
        {.endpoint = etcd.endpoint(),
         .request_timeout = 300ms,
         .watch_interval = 30ms});
    auto options = caller();
    options.server_identities.erase("friend-b");
    common::FriendClient client(registry, options);
    const auto query = request(LIST_FRIENDS, 1);
    const auto await_state = [&](common::FriendCallState expected) {
        const auto deadline = steady_clock::now() + 6s;
        auto result = client.call(query, deadline);
        while (result.state != expected && steady_clock::now() < deadline) {
            std::this_thread::sleep_for(25ms);
            result = client.call(query, deadline);
        }
        return result;
    };
    ASSERT_EQ(await_state(common::FriendCallState::Replied).reply.status(), OK);
    ASSERT_TRUE(registry.last_error().empty());
    etcd.pause();
    const auto cutoff = steady_clock::now() + 3s;
    while (registry.last_error().empty() && steady_clock::now() < cutoff)
        std::this_thread::sleep_for(25ms);
    const bool missed_update = !registry.last_error().empty();
    const auto cached = client.call(query, steady_clock::now() + 2s);
    etcd.resume();
    EXPECT_TRUE(missed_update);
    EXPECT_EQ(cached.reply.status(), OK);
    EXPECT_EQ(cached.instance_id, "friend-a");
    etcd.wait_ready();
    stop_first_instance();
    const auto removed = await_state(common::FriendCallState::NoInstance);
    ASSERT_EQ(removed.state, common::FriendCallState::NoInstance);
    EXPECT_EQ(removed.attempts, 0u);
    a.emplace(first.path());
    const auto added = await_state(common::FriendCallState::Replied);
    ASSERT_EQ(added.reply.status(), OK);
    EXPECT_EQ(added.instance_id, "friend-a");
    EXPECT_EQ(added.attempts, 1u);
}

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

TEST_F(FriendJourneyTest, MutualTlsRejectsWrongCallerCaServerIdentityAndAlpn) {
    const auto accepted = [this](const network::client::TlsClientOptions& options) {
        const auto deadline = steady_clock::now() + 2s;
        auto dial = network::client::TlsClientStream::dial(
            "127.0.0.1", ports.at("friend-a"), options, deadline);
        if (!dial.ok()) return false;
        network::client::EdgeClientConnection client(dial.stream, common::friend_frame_max);
        auto query = request(LIST_REQUESTS, 1);
        query.set_deadline_ms(
            duration_cast<milliseconds>(system_clock::now().time_since_epoch() + 2s).count());
        const auto bytes = frame(query);
        return client.send_frame(std::as_bytes(std::span(bytes)), deadline) &&
               client.receive_frame(deadline).has_value();
    };
    const auto valid = credentials("friend-a", "realm");
    ASSERT_TRUE(accepted(valid));
    auto missing = valid;
    missing.certificate_chain_file.clear();
    missing.private_key_file.clear();
    EXPECT_FALSE(accepted(missing));
    EXPECT_FALSE(accepted(credentials("friend-a", "other")));
    auto wrong_ca = valid;
    wrong_ca.ca_file = REALMMESH_TEST_TLS_CERTIFICATE;
    EXPECT_FALSE(accepted(wrong_ca));
    auto wrong_server = valid;
    wrong_server.server_identity = "chat-dev-01.chat.service";
    EXPECT_FALSE(accepted(wrong_server));
    auto wrong_alpn = valid;
    wrong_alpn.alpn = "realmmesh-edge/1";
    EXPECT_FALSE(accepted(wrong_alpn));
    EXPECT_TRUE(accepted(valid));
}

TEST_F(FriendJourneyTest, ExpiredDeadlineGetsTypedReplyAndBadFrameClosesSession) {
    stop_first_instance();
    test_support::LoopbackPortReservations reservation;
    const auto metrics = reservation.reserve();
    rewrite(first.path() / "services/friend.lua", "metrics_port = 0",
            "metrics_port = " + std::to_string(metrics));
    reservation.release();
    a.emplace(first.path());
    discover_instances();
    auto dial = network::client::TlsClientStream::dial(
        "127.0.0.1", ports.at("friend-a"), credentials("friend-a", "realm"),
        steady_clock::now() + 2s);
    ASSERT_TRUE(dial.ok());
    network::client::EdgeClientConnection client(dial.stream, common::friend_frame_max);
    auto expired = request(APPLY, 1, 2);
    expired.set_deadline_ms(expired.issued_at_ms() - 1);
    const auto data = frame(expired);
    const auto deadline = steady_clock::now() + 2s;
    ASSERT_TRUE(client.send_frame(std::as_bytes(std::span(data)), deadline));
    const auto received = client.receive_frame(deadline);
    ASSERT_TRUE(received);
    ::realmmesh::protocol::common::v1::Envelope envelope;
    ASSERT_TRUE(envelope.ParseFromArray(received->data(), static_cast<int>(received->size())));
    EXPECT_EQ(envelope.protocol_version(), 1u);
    EXPECT_EQ(envelope.message_id(), FRIEND_REPLY);
    EXPECT_EQ(envelope.request_id(), 41u);
    FriendReply reply;
    ASSERT_TRUE(reply.ParseFromString(envelope.payload()));
    EXPECT_EQ(reply.status(), UNAVAILABLE);
    const std::byte malformed[]{std::byte{1}, std::byte{2}};
    const auto closed_by = steady_clock::now() + 2s;
    ASSERT_TRUE(client.send_frame(malformed, closed_by));
    EXPECT_FALSE(client.receive_frame(closed_by));
    EXPECT_LT(steady_clock::now(), closed_by);
    const auto inbox = call(request(LIST_REQUESTS, 2), "friend-b");
    ASSERT_EQ(inbox.status(), OK);
    EXPECT_EQ(inbox.entries_size(), 0);
    httplib::Client http("127.0.0.1", metrics);
    http.set_connection_timeout(1, 0);
    http.set_read_timeout(1, 0);
    const auto response = http.Get("/metrics");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200);
    EXPECT_NE(response->body.find("friend_requests_total 1"), std::string::npos);
    EXPECT_NE(response->body.find("friend_ingress_rejected_total 1"), std::string::npos);
}

TEST_F(FriendJourneyTest, ConcurrentDistinctMutationsKeepOnePendingRequest) {
    const auto [left, right] =
        concurrent_calls(request(APPLY, 1, 2), request(APPLY, 1, 2));
    ASSERT_EQ(left.reply.status(), REQUEST_PENDING);
    ASSERT_EQ(right.reply.status(), REQUEST_PENDING);
    const auto inbox = call(request(LIST_REQUESTS, 2), "friend-b");
    ASSERT_EQ(inbox.status(), OK);
    ASSERT_EQ(inbox.entries_size(), 1);
    EXPECT_EQ(inbox.entries(0).character().character_id(), 11u);
}

TEST_F(FriendJourneyTest, RequestLifetimeTravelsWithTheOriginalApplication) {
    stop_first_instance();
    const auto config = first.path() / "services/friend.lua";
    rewrite(config, "request_lifetime_seconds = 604800", "request_lifetime_seconds = 60");
    rewrite(config, "future_tolerance_seconds = 30", "future_tolerance_seconds = 1");
    rewrite(config, "idempotency_lifetime_seconds = 86400", "idempotency_lifetime_seconds = 172800");
    a.emplace(first.path());
    discover_instances();
    auto future = request(APPLY, 1, 2);
    future.set_issued_at_ms(future.issued_at_ms() + 20000);
    EXPECT_EQ(call(future).status(), EXPIRED);
    auto old = request(APPLY, 1, 2);
    old.set_issued_at_ms(old.issued_at_ms() - 86400000);
    EXPECT_EQ(call(old).status(), EXPIRED);
    ASSERT_EQ(call(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    ASSERT_EQ(call(request(APPLY, 1, 2), "friend-b").status(), REQUEST_PENDING);
    const auto inbox = call(request(LIST_REQUESTS, 2), "friend-b");
    ASSERT_EQ(inbox.status(), OK);
    ASSERT_EQ(inbox.entries_size(), 1);
    const auto& item = inbox.entries(0);
    EXPECT_EQ(item.expires_at_ms() - item.since_ms(), 60000);
    const auto& db = player_data();
    EXPECT_EQ(db.eval(database, R"(print(db.friend_mutations.countDocuments(
        {expires_at: {$gt: new Date(Date.now() + 129600000)}})))"), "1");
    ASSERT_EQ(db.eval(database, R"(print(db.friend_lists.updateOne(
        {"_id.id": NumberLong('12'), "requests.id": NumberLong('11')},
        {$set: {"requests.$.since": NumberLong(String(Date.now() - 61000))}}).modifiedCount))"), "1");
    const auto expired = call(request(LIST_REQUESTS, 2), "friend-b");
    ASSERT_EQ(expired.status(), OK);
    EXPECT_EQ(expired.entries_size(), 0);
    EXPECT_EQ(call(request(ACCEPT, 2, 1), "friend-b").status(), REQUEST_NOT_FOUND);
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

TEST_F(FriendJourneyTest, SimultaneousCrossRealmApplicationsFormOneFriendship) {
    RealmClients rpc(*this);
    const auto forward = request(APPLY, 1, 2);
    const auto reverse = request(APPLY, 2, 1);
    const auto [left, right] =
        concurrent_calls(rpc.realm, forward, rpc.realm2, reverse);
    ASSERT_TRUE((left.reply.status() == REQUEST_PENDING &&
                 right.reply.status() == FRIEND_ADDED) ||
                (right.reply.status() == REQUEST_PENDING &&
                 left.reply.status() == FRIEND_ADDED));
    EXPECT_FALSE(left.outcome_unknown);
    EXPECT_FALSE(right.outcome_unknown);
    const auto one = rpc(request(LIST_FRIENDS, 1));
    const auto two = rpc(request(LIST_FRIENDS, 2));
    ASSERT_EQ(one.status(), OK);
    ASSERT_EQ(two.status(), OK);
    ASSERT_EQ(one.entries_size(), 1);
    ASSERT_EQ(two.entries_size(), 1);
    EXPECT_EQ(one.entries(0).character().realm_id(), 2u);
    EXPECT_EQ(one.entries(0).character().character_id(), 12u);
    EXPECT_EQ(one.entries(0).name(), "角色2");
    EXPECT_EQ(two.entries(0).character().realm_id(), 1u);
    EXPECT_EQ(two.entries(0).character().character_id(), 11u);
    EXPECT_EQ(two.entries(0).name(), "角色1");
    EXPECT_GT(one.entries(0).since_ms(), 0);
    EXPECT_EQ(one.entries(0).since_ms(), two.entries(0).since_ms());
    EXPECT_EQ(one.entries(0).expires_at_ms(), 0);
    EXPECT_EQ(two.entries(0).expires_at_ms(), 0);
    EXPECT_EQ(rpc(request(APPLY, 2, 1)).status(), ALREADY_FRIENDS);
    for (auto owner : {1, 2}) rpc.expect_empty(LIST_REQUESTS, owner);

    ASSERT_EQ(rpc(request(REMOVE, 2, 1)).status(), OK);
    EXPECT_EQ(rpc(forward).status(), left.reply.status());
    EXPECT_EQ(rpc(reverse).status(), right.reply.status());
    for (auto owner : {1, 2}) {
        rpc.expect_empty(LIST_REQUESTS, owner);
        rpc.expect_empty(LIST_FRIENDS, owner);
    }
    EXPECT_EQ(rpc(request(REMOVE, 1, 2)).status(), OK);
}

TEST_F(FriendJourneyTest, ReapplicationCanCrossAFullInboxAfterRejection) {
    RealmClients rpc(*this);
    ASSERT_EQ(rpc(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    const auto reject = request(REJECT, 2, 1);
    ASSERT_EQ(rpc(reject).status(), OK);
    rpc.expect_empty(LIST_REQUESTS, 2);
    EXPECT_EQ(rpc(request(REJECT, 2, 1)).status(), OK);
    const auto missing = request(ACCEPT, 2, 1);
    ASSERT_EQ(rpc(missing).status(), REQUEST_NOT_FOUND);
    ASSERT_EQ(rpc(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    EXPECT_EQ(rpc(reject).status(), OK);
    EXPECT_EQ(rpc(missing).status(), REQUEST_NOT_FOUND);
    auto conflict = reject;
    conflict.set_operation(ACCEPT);
    EXPECT_EQ(rpc(conflict).status(), ID_CONFLICT);
    const auto renewed = rpc(request(LIST_REQUESTS, 2));
    ASSERT_EQ(renewed.status(), OK);
    ASSERT_EQ(renewed.entries_size(), 1);
    EXPECT_EQ(renewed.entries(0).character().character_id(), 11u);

    ASSERT_EQ(rpc(request(APPLY, 3, 1)).status(), REQUEST_PENDING);
    ASSERT_EQ(rpc(request(APPLY, 4, 1)).status(), REQUEST_PENDING);
    const auto full = rpc(request(LIST_REQUESTS, 1));
    ASSERT_EQ(full.status(), OK);
    ASSERT_EQ(full.entries_size(), 2);
    ASSERT_EQ(rpc(request(APPLY, 2, 1)).status(), FRIEND_ADDED);
    rpc.expect_empty(LIST_REQUESTS, 2);
    EXPECT_EQ(rpc(request(LIST_REQUESTS, 1)).SerializeAsString(),
              full.SerializeAsString());
    EXPECT_EQ(rpc(request(APPLY, 1, 2)).status(), ALREADY_FRIENDS);
    EXPECT_EQ(rpc(request(APPLY, 2, 1)).status(), ALREADY_FRIENDS);
}

TEST_F(FriendJourneyTest, ConcurrentRecipientsShareTheApplicantsLastFriendSlot) {
    RealmClients rpc(*this);
    ASSERT_EQ(rpc(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    ASSERT_EQ(rpc(request(APPLY, 1, 3)).status(), REQUEST_PENDING);
    const auto accept_two = request(ACCEPT, 2, 1);
    const auto accept_three = request(ACCEPT, 3, 1);
    const auto [left, right] =
        concurrent_calls(rpc.realm2, accept_two, rpc.realm, accept_three);
    ASSERT_TRUE((left.reply.status() == FRIEND_ADDED &&
                 right.reply.status() == LIST_FULL) ||
                (right.reply.status() == FRIEND_ADDED &&
                 left.reply.status() == LIST_FULL));
    const auto winner = left.reply.status() == FRIEND_ADDED ? 2 : 3;
    const auto waiting = winner == 2 ? 3 : 2;
    const auto& refused = waiting == 2 ? accept_two : accept_three;
    const auto crossed = request(APPLY, waiting, 1);
    EXPECT_EQ(rpc(crossed).status(), LIST_FULL);
    const auto friends = rpc(request(LIST_FRIENDS, 1));
    ASSERT_EQ(friends.status(), OK);
    ASSERT_EQ(friends.entries_size(), 1);
    EXPECT_EQ(friends.entries(0).character().character_id(), winner + 10u);
    const auto other = rpc(request(LIST_FRIENDS, winner));
    ASSERT_EQ(other.status(), OK);
    ASSERT_EQ(other.entries_size(), 1);
    EXPECT_EQ(other.entries(0).character().character_id(), 11u);
    EXPECT_EQ(other.entries(0).since_ms(), friends.entries(0).since_ms());
    rpc.expect_empty(LIST_REQUESTS, winner);
    rpc.expect_empty(LIST_REQUESTS, 1);
    rpc.expect_empty(LIST_FRIENDS, waiting);
    const auto pending = rpc(request(LIST_REQUESTS, waiting));
    ASSERT_EQ(pending.status(), OK);
    ASSERT_EQ(pending.entries_size(), 1);
    EXPECT_EQ(pending.entries(0).character().character_id(), 11u);

    ASSERT_EQ(rpc(request(REMOVE, 1, winner)).status(), OK);
    const auto& accepted = winner == 2 ? accept_two : accept_three;
    EXPECT_EQ(rpc(accepted).status(), FRIEND_ADDED);
    EXPECT_EQ(rpc(refused).status(), LIST_FULL);
    EXPECT_EQ(rpc(crossed).status(), LIST_FULL);
    rpc.expect_empty(LIST_FRIENDS, 1);
    rpc.expect_empty(LIST_FRIENDS, winner);
    rpc.expect_empty(LIST_FRIENDS, waiting);
    EXPECT_EQ(rpc(request(LIST_REQUESTS, waiting)).SerializeAsString(),
              pending.SerializeAsString());
    ASSERT_EQ(rpc(request(ACCEPT, waiting, 1)).status(), FRIEND_ADDED);
    rpc.expect_empty(LIST_REQUESTS, waiting);
}

TEST_F(FriendJourneyTest, ConcurrentAcceptsCannotExceedEitherOwnersCapacity) {
    ASSERT_EQ(call(request(APPLY, 2, 1)).status(), REQUEST_PENDING);
    ASSERT_EQ(call(request(APPLY, 3, 1)).status(), REQUEST_PENDING);
    const auto [left, right] =
        concurrent_calls(request(ACCEPT, 1, 2), request(ACCEPT, 1, 3));
    EXPECT_TRUE(
        (left.reply.status() == FRIEND_ADDED &&
         right.reply.status() == LIST_FULL) ||
        (right.reply.status() == FRIEND_ADDED &&
         left.reply.status() == LIST_FULL));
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
    a->crash();
    restart_instances([](const auto&) {});
    ASSERT_EQ(call(original, "friend-b").status(), REQUEST_PENDING);
    ASSERT_EQ(call(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    const auto after = call(request(LIST_REQUESTS, 2), "friend-b");
    ASSERT_EQ(after.status(), OK);
    ASSERT_EQ(after.entries_size(), 1);
    EXPECT_EQ(after.entries(0).SerializeAsString(), before.entries(0).SerializeAsString());
}

TEST_F(FriendJourneyTest, TwoInstancesCompeteForLastRequestSlotAndExpiredSlotReopens) {
    const auto original = request(APPLY, 1, 2);
    ASSERT_EQ(call(original).status(), REQUEST_PENDING);
    const auto before = call(request(LIST_REQUESTS, 2));
    ASSERT_EQ(before.status(), OK);
    ASSERT_EQ(before.entries_size(), 1);
    const auto third = request(APPLY, 3, 2);
    const auto fourth = request(APPLY, 4, 2);
    const auto [left, right] = concurrent_calls(third, fourth);
    const auto first_status = left.reply.status();
    const auto second_status = right.reply.status();
    ASSERT_TRUE((first_status == REQUEST_PENDING && second_status == LIST_FULL) ||
                (second_status == REQUEST_PENDING && first_status == LIST_FULL));
    ASSERT_EQ(call(request(APPLY, 1, 2), "friend-b").status(), REQUEST_PENDING);
    const auto full = call(request(LIST_REQUESTS, 2));
    ASSERT_EQ(full.status(), OK);
    ASSERT_EQ(full.entries_size(), 2);
    const auto winner_id = first_status == REQUEST_PENDING ? 13u : 14u;
    const auto& refused = first_status == LIST_FULL ? third : fourth;
    EXPECT_EQ(full.entries(0).character().character_id(), winner_id);
    EXPECT_GT(full.entries(0).since_ms(), full.entries(1).since_ms());
    EXPECT_EQ(full.entries(1).SerializeAsString(), before.entries(0).SerializeAsString());
    const auto& db = test_support::MongodProcess::shared();
    ASSERT_EQ(db.eval(database, R"(print(db.friend_lists.updateOne(
        {"_id.id": NumberLong('12'), "requests.id": NumberLong('11')},
        {$set: {"requests.$.since": NumberLong('1')}}).modifiedCount))"), "1");
    EXPECT_EQ(call(original, "friend-b").status(), REQUEST_PENDING);
    EXPECT_EQ(call(refused, "friend-b").status(), LIST_FULL);
    const auto remaining = call(request(LIST_REQUESTS, 2));
    ASSERT_EQ(remaining.status(), OK);
    ASSERT_EQ(remaining.entries_size(), 1);
    EXPECT_EQ(remaining.entries(0).SerializeAsString(), full.entries(0).SerializeAsString());
    const auto loser = first_status == LIST_FULL ? 3 : 4;
    ASSERT_EQ(call(request(APPLY, loser, 2)).status(), REQUEST_PENDING);
    const auto reopened = call(request(LIST_REQUESTS, 2), "friend-b");
    ASSERT_EQ(reopened.status(), OK);
    ASSERT_EQ(reopened.entries_size(), 2);
    EXPECT_EQ(reopened.entries(0).character().character_id(), refused.actor().character_id());
    EXPECT_EQ(reopened.entries(1).character().character_id(), winner_id);
}

TEST_F(FriendJourneyTest, DefaultQueueRetainsOneHundredOfflineApplicants) {
    stop_first_instance();
    test_support::TemporaryDirectory defaults("friend-defaults-");
    configure(defaults.path(), "friend-a", false);
    test_support::MeshProcess writer(defaults.path());
    discover_instances();
    cluster::EtcdServiceRegistry registry(
        {.endpoint = etcd.endpoint(), .background_maintenance = false});
    auto producer = caller();
    producer.server_identities.erase("friend-b");
    common::FriendClient sender(registry, producer);
    auto consumer = caller("realm2");
    consumer.server_identities.erase("friend-a");
    common::FriendClient receiver(registry, consumer);
    common::MongoPlayerDataStore players(
        player_data().uri(), database,
        {.credential_hash_cost = common::CredentialHashCost::Minimum});
    for (int id = 100; id <= 200; ++id) {
        SCOPED_TRACE(id);
        provision_offline(players, id);
        const auto result =
            sender.call(request(APPLY, id, 2), steady_clock::now() + 4s);
        ASSERT_EQ(result.reply.status(), id == 200 ? LIST_FULL : REQUEST_PENDING);
    }
    const auto inbox =
        receiver.call(request(LIST_REQUESTS, 2), steady_clock::now() + 4s);
    ASSERT_EQ(inbox.reply.status(), OK);
    ASSERT_EQ(inbox.reply.entries_size(), 100);
    for (int index = 0; index < 100; ++index) {
        const auto& entry = inbox.reply.entries(index);
        EXPECT_EQ(entry.character().realm_id(), 1u);
        EXPECT_EQ(entry.character().character_id(), 209u - index);
        EXPECT_EQ(entry.name(), "角色" + std::to_string(199 - index));
        EXPECT_EQ(entry.expires_at_ms() - entry.since_ms(), 604800000);
    }
}

TEST_F(FriendJourneyTest, LowerCapacityPreservesEveryListUntilSlotsReopen) {
    common::MongoPlayerDataStore players(
        player_data().uri(), database,
        {.credential_hash_cost = common::CredentialHashCost::Minimum});
    for (int id = 5; id <= 8; ++id) provision_offline(players, id);
    restart_instances([](const auto& config) {
        rewrite(config, "max_friends = 1", "max_friends = 2");
        rewrite(config, "max_blocklist = 200", "max_blocklist = 2");
    });
    std::map<Operation, std::string> original;
    {
        RealmClients rpc(*this);
        for (int peer : {2, 3}) {
            ASSERT_EQ(rpc(request(APPLY, peer, 1)).status(), REQUEST_PENDING);
            ASSERT_EQ(rpc(request(ACCEPT, 1, peer)).status(), FRIEND_ADDED);
        }
        for (int peer : {4, 5})
            ASSERT_EQ(rpc(request(APPLY, peer, 1)).status(), REQUEST_PENDING);
        for (int peer : {6, 7})
            ASSERT_EQ(rpc(request(BLOCK, 1, peer)).status(), OK);
        for (auto op : {LIST_FRIENDS, LIST_REQUESTS, LIST_BLOCKLIST}) {
            const auto list = rpc(request(op, 1));
            ASSERT_EQ(list.status(), OK);
            ASSERT_EQ(list.entries_size(), 2);
            original.emplace(op, list.SerializeAsString());
        }
    }

    restart_instances([](const auto& config) {
        rewrite(config, "max_friends = 2", "max_friends = 1");
        rewrite(config, "max_requests = 2", "max_requests = 1");
        rewrite(config, "max_blocklist = 2", "max_blocklist = 1");
        rewrite(config, "max_pending_output_bytes = 131072",
                "max_pending_output_bytes = 32772");
    });
    RealmClients rpc(*this);
    const auto expect_unchanged = [&] {
        for (const auto& [op, contents] : original) {
            SCOPED_TRACE(op);
            EXPECT_EQ(rpc(request(op, 1)).SerializeAsString(), contents);
        }
    };
    expect_unchanged();
    EXPECT_EQ(rpc(request(APPLY, 4, 1)).status(), REQUEST_PENDING);
    EXPECT_EQ(rpc(request(BLOCK, 1, 7)).status(), OK);
    EXPECT_EQ(rpc(request(APPLY, 8, 1)).status(), LIST_FULL);
    EXPECT_EQ(rpc(request(ACCEPT, 1, 4)).status(), LIST_FULL);
    EXPECT_EQ(rpc(request(APPLY, 1, 5)).status(), LIST_FULL);
    EXPECT_EQ(rpc(request(BLOCK, 1, 2)).status(), LIST_FULL);
    expect_unchanged();
    rpc.expect_empty(LIST_FRIENDS, 4);
    rpc.expect_empty(LIST_FRIENDS, 5);
    ASSERT_EQ(rpc(request(REMOVE, 1, 2)).status(), OK);
    rpc.expect_empty(LIST_FRIENDS, 2);
    ASSERT_EQ(rpc(request(REJECT, 1, 5)).status(), OK);
    ASSERT_EQ(rpc(request(UNBLOCK, 1, 6)).status(), OK);
    EXPECT_EQ(rpc(request(APPLY, 8, 1)).status(), LIST_FULL);
    EXPECT_EQ(rpc(request(ACCEPT, 1, 4)).status(), LIST_FULL);
    EXPECT_EQ(rpc(request(BLOCK, 1, 6)).status(), LIST_FULL);

    ASSERT_EQ(rpc(request(REMOVE, 1, 3)).status(), OK);
    ASSERT_EQ(rpc(request(ACCEPT, 1, 4)).status(), FRIEND_ADDED);
    ASSERT_EQ(rpc(request(APPLY, 6, 1)).status(), REQUEST_PENDING);
    ASSERT_EQ(rpc(request(UNBLOCK, 1, 7)).status(), OK);
    ASSERT_EQ(rpc(request(BLOCK, 1, 8)).status(), OK);
    const auto expect_only = [&](Operation op, std::uint64_t character) {
        SCOPED_TRACE(op);
        const auto list = rpc(request(op, 1));
        ASSERT_EQ(list.status(), OK);
        ASSERT_EQ(list.entries_size(), 1);
        EXPECT_EQ(list.entries(0).character().character_id(), character);
    };
    expect_only(LIST_FRIENDS, 14);
    expect_only(LIST_REQUESTS, 16);
    expect_only(LIST_BLOCKLIST, 18);
}

TEST_F(FriendJourneyTest, MaximumCompleteListsRoundTripThroughFriendClient) {
    restart_instances([](const auto& config) {
        rewrite(config, "max_pending_output_bytes = 131072",
                "max_pending_output_bytes = 32772");
        rewrite(config, "max_friends = 1", "max_friends = 256");
        rewrite(config, "max_requests = 2", "max_requests = 256");
        rewrite(config, "max_blocklist = 200", "max_blocklist = 256");
        rewrite(config, "realm-dev-01.realm.service\"] = 1",
                "realm-dev-01.realm.service\"] = 4294967295");
    }, "100");
    RealmClients rpc(*this);
    common::MongoPlayerDataStore players(
        player_data().uri(), database,
        {.credential_hash_cost = common::CredentialHashCost::Minimum});
    const auto name = [](int index) {
        std::string result;
        for (int bit = 0; bit < 16; ++bit)
            result += (index & (1 << bit)) ? "\U00020000" : "\U00020001";
        return result;
    };
    const auto command = [](Operation operation, int index) {
        const int account = 100 + index;
        const bool applying = operation == APPLY;
        auto req = applying ? request(APPLY, account, 2)
                            : request(operation, 2, account);
        auto* peer = applying ? req.mutable_actor() : req.mutable_target();
        peer->set_realm_id(UINT32_MAX);
        peer->set_character_id(UINT64_MAX - index);
        return req;
    };
    const auto expect_complete = [&](Operation operation) {
        SCOPED_TRACE(operation);
        const auto list = rpc(request(operation, 2));
        ASSERT_EQ(list.status(), OK);
        ASSERT_EQ(list.entries_size(), 256);
        for (int i = 0; i < 256; ++i) {
            SCOPED_TRACE(i);
            const auto& entry = list.entries(i);
            const int index = 255 - i;
            EXPECT_EQ(entry.character().realm_id(), UINT32_MAX);
            EXPECT_EQ(entry.character().character_id(), UINT64_MAX - index);
            EXPECT_EQ(entry.name(), name(index));
            EXPECT_GT(entry.since_ms(), 0);
            if (i) EXPECT_GE(list.entries(i - 1).since_ms(), entry.since_ms());
            EXPECT_EQ(entry.expires_at_ms(),
                      operation == LIST_REQUESTS ? entry.since_ms() + 604800000 : 0);
            EXPECT_EQ(entry.presence(),
                      operation == LIST_FRIENDS ? OFFLINE : PRESENCE_UNSPECIFIED);
        }
    };

    for (int i = 0; i <= 256; ++i) {
        SCOPED_TRACE(i);
        const std::uint64_t account = 100 + i;
        players.provision_account(
            {.account_id = account,
             .account_name = "owner" + std::to_string(account),
             .credential = "secret"});
        players.provision_character(
            {.character_id = UINT64_MAX - i,
             .account_id = account,
             .realm_id = UINT32_MAX,
             .name = name(i)});
        ASSERT_EQ(rpc(command(APPLY, i)).status(),
                  i == 256 ? LIST_FULL : REQUEST_PENDING);
    }
    expect_complete(LIST_REQUESTS);
    for (int i = 0; i < 256; ++i) {
        SCOPED_TRACE(i);
        ASSERT_EQ(rpc(command(ACCEPT, i)).status(), FRIEND_ADDED);
    }
    rpc.expect_empty(LIST_REQUESTS, 2);
    ASSERT_EQ(rpc(command(APPLY, 256)).status(), REQUEST_PENDING);
    EXPECT_EQ(rpc(command(ACCEPT, 256)).status(), LIST_FULL);
    expect_complete(LIST_FRIENDS);
    for (int i = 0; i < 256; ++i) {
        SCOPED_TRACE(i);
        ASSERT_EQ(rpc(command(BLOCK, i)).status(), OK);
    }
    EXPECT_EQ(rpc(command(BLOCK, 256)).status(), LIST_FULL);
    expect_complete(LIST_BLOCKLIST);
    rpc.expect_empty(LIST_FRIENDS, 2);
    const auto pending = rpc(request(LIST_REQUESTS, 2));
    ASSERT_EQ(pending.entries_size(), 1);
    EXPECT_EQ(pending.entries(0).character().character_id(), UINT64_MAX - 256);
}

TEST_F(FriendJourneyTest, InvalidApplicantNameFailsTheWholeInboxUntilRepaired) {
    ASSERT_EQ(call(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    ASSERT_EQ(call(request(APPLY, 3, 2)).status(), REQUEST_PENDING);
    cluster::EtcdServiceRegistry registry(
        {.endpoint = etcd.endpoint(), .background_maintenance = false});
    common::FriendClient receiver(registry, caller("realm2"));
    const auto lookup = [&] {
        return receiver.call(
            request(LIST_REQUESTS, 2), steady_clock::now() + 3s);
    };
    const auto rename = [&](const std::string& name) {
        return player_data().eval(
            database,
            "print(db.characters.updateOne({_id: NumberLong('11')}, "
            "{$set: {name: '" + name + "'}}).modifiedCount)");
    };
    const std::vector<std::string> invalid_names{
        "", "bad\\u0000name", std::string(65, 'x')};
    for (const auto& name : invalid_names) {
        SCOPED_TRACE(name);
        ASSERT_EQ(rename(name), "1");
        const auto result = lookup();
        EXPECT_EQ(result.state, common::FriendCallState::Unavailable);
        EXPECT_EQ(result.reply.status(), UNAVAILABLE);
        EXPECT_TRUE(result.reply.entries().empty());
    }
    ASSERT_EQ(rename("previously-imported"), "1");
    const auto restored = lookup();
    ASSERT_EQ(restored.reply.status(), OK);
    ASSERT_EQ(restored.reply.entries_size(), 2);
    EXPECT_EQ(restored.reply.entries(0).name(), "角色3");
    EXPECT_EQ(restored.reply.entries(1).name(), "previously-imported");
}

TEST_F(FriendJourneyTest, FriendListOrdersCurrentProfilesWithoutPartialResults) {
    stop_first_instance();
    rewrite(
        first.path() / "services/friend.lua",
        "max_friends = 1",
        "max_friends = 3");
    a.emplace(first.path());
    discover_instances();
    RealmClients rpc(*this);
    for (int applicant : {3, 2, 4}) {
        ASSERT_EQ(rpc(request(APPLY, applicant, 1)).status(), REQUEST_PENDING);
        ASSERT_EQ(rpc(request(ACCEPT, 1, applicant)).status(), FRIEND_ADDED);
    }
    const auto ordered = rpc(request(LIST_FRIENDS, 1));
    ASSERT_EQ(ordered.status(), OK);
    ASSERT_EQ(ordered.entries_size(), 3);
    EXPECT_EQ(ordered.entries(0).character().character_id(), 14u);
    EXPECT_EQ(ordered.entries(1).character().character_id(), 12u);
    EXPECT_EQ(ordered.entries(2).character().character_id(), 13u);
    EXPECT_GT(ordered.entries(0).since_ms(), ordered.entries(1).since_ms());
    EXPECT_GT(ordered.entries(1).since_ms(), ordered.entries(2).since_ms());

    const auto& backend = player_data();
    static_cast<void>(backend.eval(database, R"(
        db.friend_lists.updateMany({}, {$set: {"friends.$[].since": NumberLong('1000')}});
        db.characters.updateOne({_id: NumberLong('12')}, {$set: {name: "新名字"}});
    )"));
    const auto tied = rpc(request(LIST_FRIENDS, 1));
    ASSERT_EQ(tied.status(), OK);
    ASSERT_EQ(tied.entries_size(), 3);
    EXPECT_EQ(tied.entries(0).character().character_id(), 13u);
    EXPECT_EQ(tied.entries(1).character().character_id(), 14u);
    EXPECT_EQ(tied.entries(2).character().character_id(), 12u);
    EXPECT_EQ(tied.entries(2).character().realm_id(), 2u);
    EXPECT_EQ(tied.entries(2).name(), "新名字");
    for (const auto& entry : tied.entries()) EXPECT_EQ(entry.since_ms(), 1000);

    const auto rename = [&](const std::string& name) {
        static_cast<void>(backend.eval(
            database,
            "db.characters.updateOne({_id: NumberLong('14')}, "
            "{$set: {name: '" + name + "'}})"));
    };
    rename("");
    const auto unavailable = rpc.send(request(LIST_FRIENDS, 1));
    EXPECT_EQ(unavailable.state, common::FriendCallState::Unavailable);
    EXPECT_EQ(unavailable.reply.status(), UNAVAILABLE);
    EXPECT_TRUE(unavailable.reply.entries().empty());
    rename("角色4");
    EXPECT_EQ(rpc(request(LIST_FRIENDS, 1)).SerializeAsString(),
              tied.SerializeAsString());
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

    cluster::EtcdServiceRegistry registry(
        {.endpoint = etcd.endpoint(), .background_maintenance = false});
    common::FriendClient client(registry, caller("realm2"));
    const auto lookup = [&] {
        return client.call(request(LIST_REQUESTS, 2), steady_clock::now() + 3s);
    };
    const auto missing = lookup();
    EXPECT_EQ(missing.state, common::FriendCallState::Unavailable);
    EXPECT_EQ(missing.attempts, 2u);
    EXPECT_FALSE(missing.outcome_unknown);
    EXPECT_EQ(missing.reply.status(), UNAVAILABLE);
    EXPECT_TRUE(missing.reply.entries().empty());
    common::MongoPlayerDataStore players(db.uri(), database);
    players.provision_character(
        {.character_id = 11, .account_id = 1, .realm_id = 1, .name = "改名"});
    const auto restored = lookup();
    EXPECT_EQ(restored.attempts, 1u);
    EXPECT_EQ(restored.reply.SerializeAsString(), list.SerializeAsString());
}

TEST_F(FriendJourneyTest, EitherBlocklistPreventsApplicationsAndConsent) {
    RealmClients rpc(*this);
    ASSERT_EQ(rpc(request(APPLY, 2, 1)).status(), REQUEST_PENDING);
    ASSERT_EQ(rpc(request(BLOCK, 1, 2)).status(), OK);
    rpc.expect_empty(LIST_REQUESTS, 1);
    const auto blocked = request(APPLY, 1, 2);
    const auto expect_blocked = [&](const FriendRequest& command) {
        const auto result = rpc(command);
        EXPECT_EQ(result.status(), BLOCKED);
        EXPECT_TRUE(result.entries().empty());
    };
    expect_blocked(blocked);
    expect_blocked(request(ACCEPT, 1, 2));
    expect_blocked(request(APPLY, 2, 1));
    expect_blocked(request(ACCEPT, 2, 1));
    ASSERT_EQ(rpc(request(BLOCK, 2, 1)).status(), OK);
    ASSERT_EQ(rpc(request(UNBLOCK, 1, 2)).status(), OK);
    rpc.expect_empty(LIST_BLOCKLIST, 1);
    ASSERT_EQ(rpc(request(LIST_BLOCKLIST, 2)).entries_size(), 1);
    expect_blocked(request(APPLY, 1, 2));
    expect_blocked(request(APPLY, 2, 1));
    ASSERT_EQ(rpc(request(UNBLOCK, 2, 1)).status(), OK);
    expect_blocked(blocked);
    EXPECT_EQ(rpc(request(ACCEPT, 1, 2)).status(), REQUEST_NOT_FOUND);
    ASSERT_EQ(rpc(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    ASSERT_EQ(rpc(request(BLOCK, 1, 2)).status(), OK);
    rpc.expect_empty(LIST_REQUESTS, 2);
    ASSERT_EQ(rpc(request(UNBLOCK, 1, 2)).status(), OK);
    EXPECT_EQ(rpc(request(ACCEPT, 2, 1)).status(), REQUEST_NOT_FOUND);
    ASSERT_EQ(rpc(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    EXPECT_EQ(rpc(request(APPLY, 2, 1)).status(), FRIEND_ADDED);
}

TEST_F(FriendJourneyTest, BlocklistDenialResolvesALostReplyOnAnotherInstance) {
    RealmClients rpc(*this);
    ASSERT_EQ(rpc(request(BLOCK, 2, 1)).status(), OK);
    LostReplies proxy(*this, rpc.registry);
    common::FriendClient applicant(rpc.registry, proxy.caller());
    const auto apply = request(APPLY, 1, 2);
    const auto result = applicant.call(apply, steady_clock::now() + 4s);
    ASSERT_EQ(result.state, common::FriendCallState::Replied);
    EXPECT_EQ(result.attempts, 2u);
    EXPECT_EQ(result.instance_id, "friend-b");
    EXPECT_EQ(result.reply.status(), BLOCKED);
    EXPECT_TRUE(result.reply.entries().empty());
    EXPECT_FALSE(result.outcome_unknown);
    ASSERT_EQ(rpc(request(UNBLOCK, 2, 1)).status(), OK);
    const auto replay = applicant.call(apply, steady_clock::now() + 4s);
    EXPECT_EQ(replay.reply.status(), BLOCKED);
    EXPECT_FALSE(replay.outcome_unknown);
    EXPECT_EQ(proxy.finish(), (std::vector<Status>{BLOCKED}));
    rpc.expect_empty(LIST_REQUESTS, 2);
}

TEST_F(FriendJourneyTest, DefaultBlocklistKeepsTwoHundredAndPreservesRelationships) {
    RealmClients rpc(*this);
    ASSERT_EQ(rpc(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    ASSERT_EQ(rpc(request(ACCEPT, 2, 1)).status(), FRIEND_ADDED);
    ASSERT_EQ(rpc(request(APPLY, 3, 1)).status(), REQUEST_PENDING);
    ASSERT_EQ(rpc(request(APPLY, 1, 4)).status(), REQUEST_PENDING);
    const auto friends = rpc(request(LIST_FRIENDS, 1));
    const auto incoming = rpc(request(LIST_REQUESTS, 1));
    const auto outgoing = rpc(request(LIST_REQUESTS, 4));
    ASSERT_EQ(friends.entries_size(), 1);
    ASSERT_EQ(incoming.entries_size(), 1);
    ASSERT_EQ(outgoing.entries_size(), 1);

    common::MongoPlayerDataStore players(
        player_data().uri(), database,
        {.credential_hash_cost = common::CredentialHashCost::Minimum});
    for (int id = 100; id < 300; ++id) {
        SCOPED_TRACE(id);
        provision_offline(players, id);
        ASSERT_EQ(rpc(request(BLOCK, 1, id)).status(), OK);
    }
    const auto full = rpc(request(LIST_BLOCKLIST, 1));
    ASSERT_EQ(full.status(), OK);
    ASSERT_EQ(full.entries_size(), 200);
    for (int i = 0; i < full.entries_size(); ++i) {
        const auto& entry = full.entries(i);
        EXPECT_EQ(entry.character().character_id(), 309u - i);
        EXPECT_EQ(entry.name(), "角色" + std::to_string(299 - i));
    }
    const auto refused = request(BLOCK, 1, 2);
    EXPECT_EQ(rpc(refused).status(), LIST_FULL);
    EXPECT_EQ(rpc(request(BLOCK, 1, 3)).status(), LIST_FULL);
    EXPECT_EQ(rpc(request(BLOCK, 1, 4)).status(), LIST_FULL);
    EXPECT_EQ(rpc(request(BLOCK, 1, 100)).status(), OK);
    EXPECT_EQ(rpc(request(LIST_BLOCKLIST, 1)).SerializeAsString(),
              full.SerializeAsString());
    EXPECT_EQ(rpc(request(LIST_FRIENDS, 1)).SerializeAsString(),
              friends.SerializeAsString());
    EXPECT_EQ(rpc(request(LIST_FRIENDS, 2)).entries_size(), 1);
    EXPECT_EQ(rpc(request(LIST_REQUESTS, 1)).SerializeAsString(),
              incoming.SerializeAsString());
    EXPECT_EQ(rpc(request(LIST_REQUESTS, 4)).SerializeAsString(),
              outgoing.SerializeAsString());
    ASSERT_EQ(rpc(request(UNBLOCK, 1, 100)).status(), OK);
    EXPECT_EQ(rpc(refused).status(), LIST_FULL);
    ASSERT_EQ(rpc(request(BLOCK, 1, 2)).status(), OK);
    rpc.expect_empty(LIST_FRIENDS, 2);
}

TEST_F(FriendJourneyTest, ConcurrentBlocksShareAnOwnersLastBlocklistSlot) {
    restart_instances([](const auto& config) {
        rewrite(config, "max_blocklist = 200", "max_blocklist = 1");
    });
    RealmClients rpc(*this);
    ASSERT_EQ(rpc(request(APPLY, 2, 1)).status(), REQUEST_PENDING);
    ASSERT_EQ(rpc(request(APPLY, 3, 1)).status(), REQUEST_PENDING);
    const auto [left, right] =
        concurrent_calls(request(BLOCK, 1, 2), request(BLOCK, 1, 3));
    const bool blocked_two = left.reply.status() == OK;
    EXPECT_EQ(left.reply.status(), blocked_two ? OK : LIST_FULL);
    EXPECT_EQ(right.reply.status(), blocked_two ? LIST_FULL : OK);
    const auto blocks = rpc(request(LIST_BLOCKLIST, 1));
    ASSERT_EQ(blocks.status(), OK);
    ASSERT_EQ(blocks.entries_size(), 1);
    EXPECT_EQ(blocks.entries(0).character().character_id(), blocked_two ? 12u : 13u);
    const auto inbox = rpc(request(LIST_REQUESTS, 1));
    ASSERT_EQ(inbox.status(), OK);
    ASSERT_EQ(inbox.entries_size(), 1);
    EXPECT_EQ(inbox.entries(0).character().character_id(), blocked_two ? 13u : 12u);
}

TEST_F(FriendJourneyTest, DamagedBlocklistCannotAuthorizeARequest) {
    RealmClients rpc(*this);
    ASSERT_EQ(rpc(request(BLOCK, 1, 2)).status(), OK);
    const auto set_realm = [&](int realm) {
        return player_data().eval(database,
            "print(db.friend_lists.updateOne({'_id.id': NumberLong('11')}, "
            "{$set: {'friends.blocklist.0.realm': NumberLong('" +
            std::to_string(realm) + "')}}).modifiedCount)");
    };
    ASSERT_EQ(set_realm(-1), "1");
    const auto apply = request(APPLY, 2, 1);
    const auto unavailable = rpc.send(apply);
    EXPECT_EQ(unavailable.state, common::FriendCallState::Unavailable);
    EXPECT_EQ(unavailable.reply.status(), UNAVAILABLE);
    ASSERT_EQ(set_realm(2), "1");
    EXPECT_EQ(rpc(apply).status(), BLOCKED);
    rpc.expect_empty(LIST_REQUESTS, 1);
}

TEST_F(FriendJourneyTest, BlocklistRejectsImpersonationSelfAndMissingTargets) {
    RealmClients rpc(*this);
    ASSERT_EQ(rpc(request(BLOCK, 1, 2)).status(), OK);
    const auto before = rpc(request(LIST_BLOCKLIST, 1));
    ASSERT_EQ(before.entries_size(), 1);
    const auto deny = [&](const FriendRequest& command, Status expected) {
        auto result = rpc.realm.call(command, steady_clock::now() + 4s);
        EXPECT_EQ(result.state, common::FriendCallState::Replied);
        EXPECT_EQ(result.reply.status(), expected);
        EXPECT_TRUE(result.reply.entries().empty());
    };
    for (auto op : {BLOCK, UNBLOCK}) {
        deny(request(op, 1, 1), INVALID);
        deny(request(op, 1, 9), CHARACTER_NOT_FOUND);
        deny(request(op, 2, 1), FORBIDDEN);
        auto forged = request(op, 1, op == BLOCK ? 3 : 2);
        forged.set_account_id(3);
        deny(forged, FORBIDDEN);
    }
    deny(request(LIST_BLOCKLIST, 2), FORBIDDEN);
    auto query = request(LIST_BLOCKLIST, 1);
    query.set_account_id(3);
    deny(query, FORBIDDEN);
    query = request(LIST_BLOCKLIST, 3);
    *query.mutable_target() = request(LIST_BLOCKLIST, 1).actor();
    deny(query, INVALID);
    query.clear_target();
    query.set_mutation_id(std::string(16, '1'));
    deny(query, INVALID);
    EXPECT_EQ(rpc(request(LIST_BLOCKLIST, 1)).SerializeAsString(),
              before.SerializeAsString());
    rpc.expect_empty(LIST_BLOCKLIST, 2);
}

TEST_F(FriendJourneyTest, ConcurrentBlocksRequireBothOwnersToUnblock) {
    RealmClients rpc(*this);
    ASSERT_EQ(rpc(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    ASSERT_EQ(rpc(request(ACCEPT, 2, 1)).status(), FRIEND_ADDED);
    const auto [forward, reverse] = concurrent_calls(
        rpc.realm, request(BLOCK, 1, 2), rpc.realm2, request(BLOCK, 2, 1));
    ASSERT_EQ(forward.reply.status(), OK);
    ASSERT_EQ(reverse.reply.status(), OK);
    for (int owner : {1, 2}) {
        rpc.expect_empty(LIST_FRIENDS, owner);
        const auto list = rpc(request(LIST_BLOCKLIST, owner));
        ASSERT_EQ(list.status(), OK);
        ASSERT_EQ(list.entries_size(), 1);
        EXPECT_EQ(list.entries(0).character().character_id(), owner == 1 ? 12u : 11u);
    }

    ASSERT_EQ(rpc(request(UNBLOCK, 1, 2)).status(), OK);
    rpc.expect_empty(LIST_BLOCKLIST, 1);
    EXPECT_EQ(rpc(request(APPLY, 1, 2)).status(), BLOCKED);
    EXPECT_EQ(rpc(request(APPLY, 2, 1)).status(), BLOCKED);
    for (int owner : {1, 2}) {
        rpc.expect_empty(LIST_REQUESTS, owner);
        rpc.expect_empty(LIST_FRIENDS, owner);
    }
    ASSERT_EQ(rpc(request(UNBLOCK, 2, 1)).status(), OK);
    ASSERT_EQ(rpc(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    EXPECT_EQ(rpc(request(ACCEPT, 2, 1)).status(), FRIEND_ADDED);
}

TEST_F(FriendJourneyTest, ConcurrentBlockSerializesWithEveryRelationshipChange) {
    RealmClients rpc(*this);
    const auto race = [&](Operation operation, Status before_block) {
        SCOPED_TRACE(::testing::Message() << operation << " " << before_block);
        const auto [block, change] = concurrent_calls(
            rpc.realm, request(BLOCK, 1, 2),
            rpc.realm2, request(operation, 2, 1));
        ASSERT_EQ(block.reply.status(), OK);
        const auto result = change.reply.status();
        EXPECT_TRUE(result == before_block ||
                    (operation != REMOVE && result == BLOCKED)) << result;
        const auto list = rpc(request(LIST_BLOCKLIST, 1));
        ASSERT_EQ(list.status(), OK);
        ASSERT_EQ(list.entries_size(), 1);
        EXPECT_EQ(list.entries(0).character().character_id(), 12u);
        for (int owner : {1, 2}) {
            rpc.expect_empty(LIST_FRIENDS, owner);
            rpc.expect_empty(LIST_REQUESTS, owner);
        }
        EXPECT_EQ(rpc(request(APPLY, 2, 1)).status(), BLOCKED);
        EXPECT_EQ(rpc(request(UNBLOCK, 1, 2)).status(), OK);
    };
    race(APPLY, REQUEST_PENDING);
    ASSERT_EQ(rpc(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    race(APPLY, FRIEND_ADDED);
    ASSERT_EQ(rpc(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    race(ACCEPT, FRIEND_ADDED);
    ASSERT_EQ(rpc(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    ASSERT_EQ(rpc(request(ACCEPT, 2, 1)).status(), FRIEND_ADDED);
    race(REMOVE, OK);
}

TEST_F(FriendJourneyTest, BlocklistOrdersCurrentProfilesWithoutPartialResults) {
    RealmClients rpc(*this);
    for (int target : {3, 2, 4})
        ASSERT_EQ(rpc(request(BLOCK, 1, target)).status(), OK);
    const auto& db = player_data();
    static_cast<void>(db.eval(database, R"(
        db.friend_lists.updateOne({"_id.id": NumberLong('11')},
            {$set: {"friends.blocklist.$[].since": NumberLong('1000')}});
        db.characters.updateOne({_id: NumberLong('12')}, {$set: {name: ""}});
    )"));
    const auto failed = rpc.send(request(LIST_BLOCKLIST, 1));
    EXPECT_EQ(failed.state, common::FriendCallState::Unavailable);
    EXPECT_EQ(failed.reply.status(), UNAVAILABLE);
    EXPECT_TRUE(failed.reply.entries().empty());
    ASSERT_EQ(db.eval(database, R"(print(db.characters.updateOne(
        {_id: NumberLong('12')}, {$set: {name: "新名字"}}).modifiedCount))"), "1");
    const auto list = rpc(request(LIST_BLOCKLIST, 1));
    ASSERT_EQ(list.status(), OK);
    ASSERT_EQ(list.entries_size(), 3);
    EXPECT_EQ(list.entries(0).character().character_id(), 13u);
    EXPECT_EQ(list.entries(1).character().character_id(), 14u);
    EXPECT_EQ(list.entries(2).character().character_id(), 12u);
    EXPECT_EQ(list.entries(2).character().realm_id(), 2u);
    EXPECT_EQ(list.entries(2).name(), "新名字");
    for (const auto& entry : list.entries()) EXPECT_EQ(entry.since_ms(), 1000);
}

TEST_F(FriendJourneyTest, BlocklistIsPrivateAcrossRealmsAndReplayCannotReblock) {
    RealmClients rpc(*this);
    ASSERT_EQ(rpc(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
    ASSERT_EQ(rpc(request(ACCEPT, 2, 1)).status(), FRIEND_ADDED);
    const auto block = request(BLOCK, 1, 2);
    ASSERT_EQ(rpc(block).status(), OK);
    rpc.expect_empty(LIST_FRIENDS, 1);
    rpc.expect_empty(LIST_FRIENDS, 2);
    rpc.expect_empty(LIST_BLOCKLIST, 2);
    const auto list = rpc(request(LIST_BLOCKLIST, 1));
    ASSERT_EQ(list.status(), OK);
    ASSERT_EQ(list.entries_size(), 1);
    const auto& entry = list.entries(0);
    EXPECT_EQ(entry.character().realm_id(), 2u);
    EXPECT_EQ(entry.character().character_id(), 12u);
    EXPECT_EQ(entry.name(), "角色2");
    EXPECT_GE(entry.since_ms(), block.issued_at_ms());
    EXPECT_EQ(entry.expires_at_ms(), 0);
    ASSERT_EQ(rpc(request(BLOCK, 1, 2)).status(), OK);
    EXPECT_EQ(rpc(request(LIST_BLOCKLIST, 1)).SerializeAsString(),
              list.SerializeAsString());

    auto conflict = block;
    conflict.set_operation(UNBLOCK);
    EXPECT_EQ(rpc(conflict).status(), ID_CONFLICT);
    ASSERT_EQ(rpc(request(UNBLOCK, 1, 2)).status(), OK);
    ASSERT_EQ(rpc(request(UNBLOCK, 1, 2)).status(), OK);
    common::FriendClient other(rpc.registry, caller_at("realm", "friend-b"));
    EXPECT_EQ(other.call(block, steady_clock::now() + 4s).reply.status(), OK);
    rpc.expect_empty(LIST_BLOCKLIST, 1);
    for (int owner : {1, 2}) {
        rpc.expect_empty(LIST_FRIENDS, owner);
        rpc.expect_empty(LIST_REQUESTS, owner);
    }
    EXPECT_EQ(rpc(request(APPLY, 1, 2)).status(), REQUEST_PENDING);
}

}
}
