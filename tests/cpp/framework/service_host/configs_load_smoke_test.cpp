#include "realmmesh/scripting/lua_runtime.hpp"
#include "realmmesh/game/common/admission_grant.hpp"
#include "realmmesh/game/gateway/gateway_module.hpp"
#include "realmmesh/game/login_verify/login_verify_module.hpp"
#include "realmmesh/game/queue/queue_module.hpp"
#include "realmmesh/game/chat/chat_config.hpp"
#include "realmmesh/game/friend/friend_config.hpp"
#include "realmmesh/test_support/temporary_directory.hpp"
#include "realmmesh/game/realm/realm_module.hpp"
#include "realmmesh/service_host/layered_config_loader.hpp"
#include "realmmesh/service_host/startup_topology.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace realm::service_host {
namespace {

class ScopedTlsEnvironment final {
public:
    ScopedTlsEnvironment() {
        ::setenv("REALMMESH_FRIEND_CERTIFICATE_FILE", REALMMESH_TEST_TLS_CERTIFICATE, 1);
        ::setenv("REALMMESH_CHAT_CERTIFICATE_FILE", REALMMESH_TEST_TLS_CERTIFICATE, 1);
        ::setenv("REALMMESH_FRIEND_PRIVATE_KEY_FILE", REALMMESH_TEST_TLS_PRIVATE_KEY, 1);
        ::setenv("REALMMESH_CHAT_PRIVATE_KEY_FILE", REALMMESH_TEST_TLS_PRIVATE_KEY, 1);
        ::setenv(
            "REALMMESH_SCENE_CERTIFICATE_FILE",
            REALMMESH_TEST_TLS_CERTIFICATE,
            1);
        ::setenv(
            "REALMMESH_SCENE_PRIVATE_KEY_FILE",
            REALMMESH_TEST_TLS_PRIVATE_KEY,
            1);
        ::setenv(
            "REALMMESH_SERVICE_CA_FILE", REALMMESH_TEST_TLS_CERTIFICATE, 1);
        EXPECT_EQ(
            ::setenv(
                "REALMMESH_TLS_CERTIFICATE_FILE",
                REALMMESH_TEST_TLS_CERTIFICATE,
                1),
            0);
        EXPECT_EQ(
            ::setenv(
                "REALMMESH_TLS_PRIVATE_KEY_FILE",
                REALMMESH_TEST_TLS_PRIVATE_KEY,
                1),
            0);
    }
    ~ScopedTlsEnvironment() {
        ::unsetenv("REALMMESH_FRIEND_CERTIFICATE_FILE");
        ::unsetenv("REALMMESH_CHAT_CERTIFICATE_FILE");
        ::unsetenv("REALMMESH_FRIEND_PRIVATE_KEY_FILE");
        ::unsetenv("REALMMESH_CHAT_PRIVATE_KEY_FILE");
        ::unsetenv("REALMMESH_SCENE_CERTIFICATE_FILE");
        ::unsetenv("REALMMESH_SCENE_PRIVATE_KEY_FILE");
        ::unsetenv("REALMMESH_SERVICE_CA_FILE");
        static_cast<void>(::unsetenv("REALMMESH_TLS_CERTIFICATE_FILE"));
        static_cast<void>(::unsetenv("REALMMESH_TLS_PRIVATE_KEY_FILE"));
    }
};

class ConfigsLoadSmokeTest : public ::testing::Test {
protected:
    ScopedTlsEnvironment tls_;

    static std::filesystem::path configs_root() {
        return std::filesystem::path(REALMMESH_SOURCE_DIR) / "configs";
    }

    static std::vector<std::string> service_names() {
        std::vector<std::string> names;
        for (const auto& entry :
             std::filesystem::directory_iterator(configs_root() / "services")) {
            if (entry.is_regular_file() && entry.path().extension() == ".lua") {
                names.push_back(entry.path().stem().string());
            }
        }
        return names;
    }

    static void load_service_sections(const std::string& name) {
        const auto layered = LayeredConfigLoader::load(configs_root(), name);
        if (name == "gateway") {
            static_cast<void>(game::gateway::load_gateway_config(layered));
        } else if (name == "realm") {
            static_cast<void>(game::realm::load_realm_config(layered));
        } else if (name == "login_verify") {
            static_cast<void>(
                game::login_verify::load_login_verify_config(layered));
        } else if (name == "queue") {
            static_cast<void>(game::queue::load_queue_config(layered));
        } else if (name == "friend") {
            const auto config = game::friends::load_friend_config(layered);
            EXPECT_EQ(config.max_requests, 100u);
            EXPECT_EQ(config.max_friends, 200u);
            EXPECT_EQ(config.max_blocklist, 200u);
            EXPECT_EQ(config.realm_ids.at("realm-dev-01.realm.service"), 1u);
            EXPECT_EQ(config.requests_per_round, 64u);
            EXPECT_EQ(config.request_lifetime, std::chrono::days{7});
            EXPECT_EQ(config.idempotency_lifetime, std::chrono::days{1});
            EXPECT_EQ(config.future_tolerance, std::chrono::seconds{30});
        } else if (name == "chat") {
            const auto config = game::chat::load_chat_config(layered);
            EXPECT_EQ(config.channels, (std::vector<std::uint64_t>{0, 1, 2}));
        } else if (name == "scene") {
            ASSERT_EQ(layered.edge().transports.size(), 1);
            EXPECT_FALSE(
                layered.edge().transports[0].tls->client_ca_file.empty());
            EXPECT_EQ(
                layered.edge().transports[0].tls->allowed_client_identities,
                std::vector<std::string>{"realm-dev-01.realm.service"});
        } else {
            ADD_FAILURE() << "service without module loader: " << name;
        }
    }

    static void expect_invalid_config(
        const std::filesystem::path& root, const std::string& service,
        const std::vector<std::pair<std::string, std::string>>& invalid,
        auto loader) {
        const auto file = root / "services" / (service + ".lua");
        const auto original = read_file(file);
        for (const auto& [from, to] : invalid) {
            SCOPED_TRACE(to);
            auto text = original;
            const auto at = text.find(from);
            ASSERT_NE(at, std::string::npos);
            text.replace(at, from.size(), to);
            std::ofstream(file) << text;
            EXPECT_THROW(
                static_cast<void>(loader(LayeredConfigLoader::load(root, service))),
                std::invalid_argument);
        }
    }

    static void expect_invalid_realm_names(const std::vector<std::string>& names) {
        test_support::TemporaryDirectory root("realmmesh-friend-identity-");
        std::filesystem::copy(
            configs_root(), root.path(), std::filesystem::copy_options::recursive);
        const auto file = root.path() / "services/friend.lua";
        const auto original = read_file(file);
        constexpr std::string_view identity = "realm-dev-01.realm.service";
        for (const auto& invalid : names) {
            SCOPED_TRACE(invalid);
            auto contents = original;
            std::size_t replaced = 0;
            for (auto at = contents.find(identity); at != std::string::npos;
                 at = contents.find(identity, at + invalid.size())) {
                contents.replace(at, identity.size(), invalid);
                ++replaced;
            }
            ASSERT_EQ(replaced, 2u);
            std::ofstream(file) << contents;
            EXPECT_THROW(
                static_cast<void>(game::friends::load_friend_config(
                    LayeredConfigLoader::load(root.path(), "friend"))),
                std::invalid_argument);
        }
    }

    static std::string read_file(const std::filesystem::path& path) {
        std::ifstream input(path);
        return std::string(
            std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>());
    }
};

TEST_F(ConfigsLoadSmokeTest, LoginServiceConfigIsGone) {
    EXPECT_FALSE(
        std::filesystem::exists(configs_root() / "services" / "login.lua"));
    EXPECT_THROW(
        static_cast<void>(LayeredConfigLoader::load(configs_root(), "login")),
        std::runtime_error);
    const auto topology = read_file(configs_root() / "main.config");
    EXPECT_EQ(topology.find("\"login\""), std::string::npos);
    EXPECT_NE(topology.find("\"login_verify\""), std::string::npos);
}

TEST_F(ConfigsLoadSmokeTest, MainConfigTopologyLoadsInDeclarationOrder) {
    const auto specs = load_topology(configs_root());

    ASSERT_EQ(specs.size(), std::size_t{4});
    EXPECT_EQ(specs[0].name, "login_verify");
    EXPECT_EQ(specs[1].name, "queue");
    EXPECT_EQ(specs[2].name, "realm");
    EXPECT_TRUE(specs[2].depends_on.empty());
    EXPECT_FALSE(specs[2].entry);
    EXPECT_EQ(specs[3].name, "gateway");
    EXPECT_EQ(specs[3].depends_on, std::vector<std::string>{"realm"});
    EXPECT_TRUE(specs[3].entry);
}

TEST_F(ConfigsLoadSmokeTest, EveryServiceConfigLoadsThroughLayeredLoader) {
    const auto names = service_names();
    ASSERT_FALSE(names.empty());
    for (const auto& name : names) {
        EXPECT_NO_THROW(load_service_sections(name)) << name;
    }
}

TEST_F(ConfigsLoadSmokeTest, FriendConfigBoundsOneCompleteReplyAndPerRoundWork) {
    test_support::TemporaryDirectory root("realmmesh-friend-config-");
    std::filesystem::copy(
        configs_root(), root.path(), std::filesystem::copy_options::recursive);
    const std::vector<std::pair<std::string, std::string>> invalid{
        {"requests_per_round = 64", "requests_per_round = 0"},
        {"requests_per_round = 64", "requests_per_round = 65"},
        {"requests_per_round = 64", "requests_per_round = '32'"},
        {"request_lifetime_seconds = 604800", "request_lifetime_seconds = 0"},
        {"request_lifetime_seconds = 604800", "request_lifetime_seconds = 604801"},
        {"idempotency_lifetime_seconds = 86400", "idempotency_lifetime_seconds = 86399"},
        {"future_tolerance_seconds = 30", "future_tolerance_seconds = 31"},
        {"friend_internal", "wrong_endpoint"},
        {"max_payload_size = 32768", "max_payload_size = 32767"},
        {"max_payload_size = 32768", "max_payload_size = 32769"},
        {"max_pending_output_bytes = 131072", "max_pending_output_bytes = 1048577"}};
    expect_invalid_config(root.path(), "friend", invalid, game::friends::load_friend_config);
}

TEST_F(ConfigsLoadSmokeTest, FriendOutputBudgetIncludesTheLengthHeader) {
    test_support::TemporaryDirectory root("realmmesh-friend-output-");
    std::filesystem::copy(
        configs_root(), root.path(), std::filesystem::copy_options::recursive);
    const auto file = root.path() / "services/friend.lua";
    const auto original = read_file(file);
    const auto offset = original.find("131072");
    ASSERT_NE(offset, std::string::npos);
    const auto load = [&](int bytes) {
        auto contents = original;
        contents.replace(offset, 6, std::to_string(bytes));
        std::ofstream(file) << contents;
        return game::friends::load_friend_config(
            LayeredConfigLoader::load(root.path(), "friend"));
    };
    for (int bytes : {1, 4096, 32768, 32771}) {
        SCOPED_TRACE(bytes);
        try {
            static_cast<void>(load(bytes));
            ADD_FAILURE() << "accepted an incomplete frame budget";
        } catch (const std::invalid_argument& error) {
            const std::string message = error.what();
            EXPECT_NE(message.find("max_pending_output_bytes"), std::string::npos);
            EXPECT_NE(message.find("32772"), std::string::npos);
        }
    }
    EXPECT_NO_THROW(static_cast<void>(load(32772)));
    EXPECT_NO_THROW(static_cast<void>(load(1048576)));
}

TEST_F(ConfigsLoadSmokeTest, FriendCapacityErrorsIdentifyTheSettingAndRange) {
    test_support::TemporaryDirectory root("realmmesh-friend-capacity-");
    std::filesystem::copy(
        configs_root(), root.path(), std::filesystem::copy_options::recursive);
    const auto file = root.path() / "services/friend.lua";
    const auto original = read_file(file);
    for (const std::string key : {"max_friends", "max_requests", "max_blocklist"}) {
        const auto start = original.find(key);
        ASSERT_NE(start, std::string::npos);
        const auto comma = original.find(',', start);
        ASSERT_NE(comma, std::string::npos);
        for (const auto value : {"0", "257", "1.5", "3.5", "'200'", "false"}) {
            const std::string setting = key + " = " + value;
            SCOPED_TRACE(setting);
            auto contents = original;
            contents.replace(start, comma - start, setting);
            std::ofstream(file) << contents;
            try {
                static_cast<void>(game::friends::load_friend_config(
                    LayeredConfigLoader::load(root.path(), "friend")));
                FAIL() << "accepted invalid capacity";
            } catch (const std::invalid_argument& error) {
                const std::string message = error.what();
                EXPECT_NE(message.find("friend." + key), std::string::npos);
                EXPECT_NE(message.find("1..256"), std::string::npos);
            }
        }
    }
}

TEST_F(ConfigsLoadSmokeTest, FriendDefaultsPreserveExistingDeployments) {
    test_support::TemporaryDirectory root("realmmesh-friend-defaults-");
    std::filesystem::copy(
        configs_root(), root.path(), std::filesystem::copy_options::recursive);
    const auto file = root.path() / "services/friend.lua";
    auto contents = read_file(file);
    for (const auto key : {"max_friends", "max_requests", "max_blocklist",
                           "requests_per_round",
                           "request_lifetime_seconds", "idempotency_lifetime_seconds",
                           "future_tolerance_seconds"}) {
        const auto start = contents.find(key);
        ASSERT_NE(start, std::string::npos);
        const auto comma = contents.find(',', start);
        ASSERT_NE(comma, std::string::npos);
        contents.erase(start, comma - start + 1);
    }
    std::ofstream(file) << contents;
    const auto loaded = game::friends::load_friend_config(
        LayeredConfigLoader::load(root.path(), "friend"));
    EXPECT_EQ(loaded.max_friends, 200u);
    EXPECT_EQ(loaded.max_requests, 100u);
    EXPECT_EQ(loaded.max_blocklist, 200u);
    EXPECT_EQ(loaded.requests_per_round, 64u);
    EXPECT_EQ(loaded.request_lifetime, std::chrono::days{7});
    EXPECT_EQ(loaded.idempotency_lifetime, std::chrono::days{1});
    EXPECT_EQ(loaded.future_tolerance, std::chrono::seconds{30});
}

TEST_F(ConfigsLoadSmokeTest, RealmFriendsRequireDiscoveryExactIdentityAndRoomForFullLists) {
    test_support::TemporaryDirectory root("realmmesh-realm-friends-");
    std::filesystem::copy(configs_root(), root.path(), std::filesystem::copy_options::recursive);
    const auto file = root.path() / "services/realm.lua";
    const auto load = [&] {
        return game::realm::load_realm_config(LayeredConfigLoader::load(root.path(), "realm"));
    };
    EXPECT_FALSE(load().friends.enabled);
    auto source = read_file(file);
    const auto replace = [&](std::string_view key, std::string_view value) {
        const auto pos = source.find(key);
        ASSERT_NE(pos, std::string::npos);
        source.replace(pos, key.size(), value);
    };
    replace("enable_friends = false", "enable_friends = true");
    replace("friends = {", "friends = { certificate_file = 'realm.pem', private_key_file = 'realm.key',");
    std::ofstream(file) << source;
    EXPECT_THROW(static_cast<void>(load()), std::invalid_argument);
    std::ofstream(root.path() / "common/discovery.lua")
        << "return { service_discovery = { enabled = true } }";
    const auto enabled = load();
    ASSERT_TRUE(enabled.friends.enabled);
    EXPECT_EQ(enabled.friends.server_identities.at("friend-dev-01"), "friend-dev-01.friend.service");
    EXPECT_EQ(enabled.friends.certificate_file, (root.path() / "realm.pem").string());
    expect_invalid_config(root.path(), "realm", {
        {"enable_friends = true", "enable_friends = 1"},
        {"friend-dev-01.friend.service", "*.friend.service"},
        {"friend-dev-01.friend.service", ".friend.service"},
        {"friend-dev-01.friend.service", "other.realm.service"},
        {"[\"friend-dev-01\"] = \"friend-dev-01.friend.service\"", ""},
        {"enabled = enable_friends,\n            ca_file_environment = \"REALMMESH_SERVICE_CA_FILE\"",
         "enabled = enable_friends, ca_file_environment = \"\""},
        {"32768", "32767"},
        {"1048576", "32771"},
    }, game::realm::load_realm_config);
}

TEST_F(ConfigsLoadSmokeTest, RealmDataDeadlineAppliesToTheWholeQueue) {
    test_support::TemporaryDirectory root("realmmesh-data-config-");
    std::filesystem::copy(configs_root(), root.path(), std::filesystem::copy_options::recursive);
    const auto file = root.path() / "services/realm.lua";
    const auto load = [&](const std::string& budgets) {
        {
            std::ofstream output(file);
            output << "return {realm={training_rule_file='services/realm/training.lua',"
                   << budgets << "}}";
        }
        return game::realm::load_realm_config(LayeredConfigLoader::load(root.path(), "realm"));
    };
    const auto defaults = game::realm::load_realm_config(LayeredConfigLoader::load(root.path(), "realm"));
    EXPECT_EQ(defaults.data_request_timeout, std::chrono::milliseconds(6000));
    EXPECT_EQ(defaults.data_cleanup_reserve, std::chrono::milliseconds(1000));
    const auto custom = load("data_request_timeout_ms=850,data_cleanup_reserve_ms=75");
    EXPECT_EQ(custom.data_request_timeout, std::chrono::milliseconds(850));
    EXPECT_EQ(custom.data_cleanup_reserve, std::chrono::milliseconds(75));
    const auto legacy = load("create_timeout_ms=900,create_cleanup_reserve_ms=125");
    EXPECT_EQ(legacy.data_request_timeout, std::chrono::milliseconds(900));
    EXPECT_EQ(legacy.data_cleanup_reserve, std::chrono::milliseconds(125));
    for (const auto* invalid : {
            "create_timeout_ms=0",
            "create_timeout_ms=60001",
            "create_timeout_ms='invalid'",
            "create_cleanup_reserve_ms=-1",
            "create_cleanup_reserve_ms=6000",
            "data_request_timeout_ms=0",
            "data_request_timeout_ms=60001",
            "data_request_timeout_ms='6000'",
            "data_request_timeout_ms=6000.5",
            "data_cleanup_reserve_ms=0",
            "data_cleanup_reserve_ms=-1",
            "data_cleanup_reserve_ms=6000",
            "data_request_timeout_ms=5000,create_timeout_ms=2000",
            "data_cleanup_reserve_ms=100,create_cleanup_reserve_ms=200"}) {
        EXPECT_THROW(static_cast<void>(load(invalid)), std::invalid_argument) << invalid;
    }
}

TEST_F(ConfigsLoadSmokeTest, ChatConfigRejectsSparseDuplicateTypedAndOutOfRangeValues) {
    test_support::TemporaryDirectory root("realmmesh-chat-config-");
    std::filesystem::copy(configs_root(), root.path(), std::filesystem::copy_options::recursive);
    const std::vector<std::pair<std::string, std::string>> invalid{
        {"channels = { 0, 1, 2 }", "channels = {[1]=0, [3]=1}"},
        {"channels = { 0, 1, 2 }", "channels = {1, 1}"},
        {"channels = { 0, 1, 2 }", "channels = 'invalid'"},
        {"realm_id = 1", "realm_id = -1"},
        {"pending_requests = 64", "pending_requests = 65"},
        {"operation_timeout_ms = 1000", "operation_timeout_ms = 1001"},
        {"queued_per_link = 8", "queued_per_link = 'eight'"}};
    expect_invalid_config(root.path(), "chat", invalid, game::chat::load_chat_config);
}

TEST_F(ConfigsLoadSmokeTest, FriendRequiresExactRealmCertificateNames) {
    expect_invalid_realm_names(
        {".realm.service", "*.realm.service", "realm\\000dev.realm.service"});
}

TEST_F(ConfigsLoadSmokeTest, FriendScopeRequiresAnExactRealmIdentity) {
    expect_invalid_realm_names(
        {".dev.realm.service", "invalid\\000name.realm.service",
         "realm*dev.realm.service", "chat-dev-01.chat.service"});
}

TEST_F(ConfigsLoadSmokeTest, LoginVerifyConfigLoadsThroughDedicatedLoader) {
    const auto config = game::login_verify::load_login_verify_config(
        LayeredConfigLoader::load(configs_root(), "login_verify"));
    EXPECT_FALSE(config.tls.certificate_chain_file.empty());
    EXPECT_FALSE(config.tls.private_key_file.empty());
    EXPECT_TRUE(config.accounts_file.is_absolute());
    EXPECT_TRUE(std::filesystem::exists(config.accounts_file));
    EXPECT_EQ(config.kid, "login-verify-v1");
}

TEST_F(ConfigsLoadSmokeTest, QueueConfigLoadsThroughDedicatedLoader) {
    const auto config = game::queue::load_queue_config(
        LayeredConfigLoader::load(configs_root(), "queue"));
    EXPECT_FALSE(config.tls.certificate_chain_file.empty());
    EXPECT_FALSE(config.tls.private_key_file.empty());
    EXPECT_EQ(config.queue_number_kid, "queue-number-v2");
    EXPECT_EQ(config.admission_grant_kid, "admission-grant-v1");
    EXPECT_NE(config.queue_number_kid, config.admission_grant_kid);
    EXPECT_EQ(config.identity_kid, "login-verify-v1");
    EXPECT_EQ(config.identity_issuer, "realmmesh/login-verify");
    EXPECT_TRUE(config.release_step > 0);
    EXPECT_GE(config.release_interval, std::chrono::seconds{2});
    EXPECT_GE(config.budget_interval, std::chrono::seconds{1});
    EXPECT_EQ(config.budget_prefix, "/realmmesh/budgets/service");
    EXPECT_EQ(config.snapshot_key, "/realmmesh/queue/snapshot");
    EXPECT_EQ(config.issuance_prefix, "/realmmesh/queue/issuance");
}

TEST_F(ConfigsLoadSmokeTest, GatewayAdmissionConfigLoadsAndValidates) {
    const auto config = game::gateway::load_gateway_config(
        LayeredConfigLoader::load(configs_root(), "gateway"));
    ASSERT_FALSE(config.login.admission_grant_keys.empty());
    EXPECT_EQ(
        config.login.admission_grant_keys.front().kid, "admission-grant-v1");
    EXPECT_EQ(
        config.login.admission_grant_keys.front().public_key_environment,
        "REALMMESH_ADMISSION_GRANT_PUBLIC_KEY");
    EXPECT_EQ(config.login.admission_grant_issuer, "realmmesh/queue");
    EXPECT_EQ(config.login.deployment_id, "development");
    EXPECT_GT(config.login.admission_grant_window, std::chrono::seconds{0});
    EXPECT_LE(
        config.login.admission_grant_window,
        game::common::admission_grant_max_window);
    EXPECT_NO_THROW(config.login.validate());

    const auto queue = game::queue::load_queue_config(
        LayeredConfigLoader::load(configs_root(), "queue"));
    EXPECT_EQ(config.login.admission_grant_window, queue.admit_grace);
    EXPECT_EQ(config.login.admission_grant_issuer, queue.admission_grant_issuer);
    EXPECT_EQ(config.login.deployment_id, queue.deployment_id);
}

TEST_F(ConfigsLoadSmokeTest, EveryConfigFileCompilesInLuaRuntime) {
    const std::vector<std::filesystem::path> layers = {
        configs_root() / "common",
        configs_root() / "services",
    };
    for (const auto& layer : layers) {
        for (const auto& entry : std::filesystem::directory_iterator(layer)) {
            if (!entry.is_regular_file() || entry.path().extension() != ".lua") {
                continue;
            }
            scripting::LuaRuntime runtime;
            std::string error;
            EXPECT_TRUE(runtime.load_module(
                "configs_smoke_" + entry.path().stem().string(),
                entry.path(),
                &error))
                << entry.path() << ": " << error;
        }
    }
}

}
}
