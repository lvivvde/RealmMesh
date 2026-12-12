#include "realmmesh/game/gateway/gateway_login_config.hpp"

#include "realmmesh/game/common/admission_grant.hpp"
#include "realmmesh/game/gateway/gateway_config_lua.hpp"
#include "realmmesh/scripting/lua_runtime.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <stdexcept>
#include <string>
#include <string_view>

namespace realm::game::gateway {
namespace {

using namespace std::chrono_literals;

[[nodiscard]] GatewayConfig parse_lua(
    std::string_view admission_block, std::string_view root_fields = "") {
    const std::string source =
        "return { " + std::string{root_fields} + " admission = {" +
        std::string{admission_block} + "} }";
    scripting::LuaRuntime runtime;
    std::string error;
    if (!runtime.load_module_source("gateway_config", source, &error)) {
        throw std::runtime_error("lua load failed: " + error);
    }
    GatewayConfig config = parse_gateway_config(runtime.module("gateway_config"));
    config.login.conn_capacity = 16;
    return config;
}

[[nodiscard]] GatewayLoginConfig valid_config() {
    GatewayLoginConfig config;
    config.conn_capacity = 20;
    config.fetch_capacity = 10;
    config.fetch_workers = 4;
    config.fetch_timeout = 3s;
    config.fetch_retry_base = 2s;
    config.fetch_retry_max = 3;
    config.handoff_grace = 5s;
    config.static_realm = RealmEndpoint{"127.0.0.1", 7100};
    return config;
}

TEST(GatewayLoginConfigTest, AcceptsCompleteConfiguration) {
    GatewayLoginConfig config = valid_config();
    config.admission_grant_keys = {
        {.kid = "admission-grant-v2",
         .public_key_environment = "REALMMESH_ADMISSION_GRANT_PUBLIC_KEY_V2"}};
    config.admission_grant_window = 300s;
    EXPECT_NO_THROW(config.validate());
}

TEST(GatewayLoginConfigTest, RejectsInvalidCapacityRetryAndEndpoint) {
    GatewayLoginConfig config = valid_config();
    config.conn_capacity = 0;
    EXPECT_THROW(config.validate(), std::invalid_argument);

    config.conn_capacity = 1;
    config.fetch_retry_max = 11;
    EXPECT_THROW(config.validate(), std::invalid_argument);

    config.fetch_retry_max = 3;
    config.static_realm = RealmEndpoint{"", 7100};
    EXPECT_THROW(config.validate(), std::invalid_argument);
}

TEST(GatewayLoginConfigTest, RejectsZeroFetchWorkersOrTimeout) {
    GatewayLoginConfig config = valid_config();
    config.fetch_workers = 0;
    EXPECT_THROW(config.validate(), std::invalid_argument);

    config.fetch_workers = 4;
    config.fetch_timeout = 0ms;
    EXPECT_THROW(config.validate(), std::invalid_argument);
}

TEST(GatewayLoginConfigTest, LoaderParsesFetchWorkersAndTimeout) {
    const auto config =
        parse_lua("", "fetch_workers = 8, fetch_timeout_ms = 1500,");
    EXPECT_EQ(config.login.fetch_workers, 8U);
    EXPECT_EQ(config.login.fetch_timeout, 1500ms);
}

TEST(GatewayLoginConfigTest, RejectsIncompleteAdmissionConfiguration) {
    GatewayLoginConfig config = valid_config();
    config.admission_grant_issuer.clear();
    EXPECT_THROW(config.validate(), std::invalid_argument);

    config.admission_grant_issuer = "realmmesh/queue";
    config.deployment_id.clear();
    EXPECT_THROW(config.validate(), std::invalid_argument);

    config.deployment_id = "development";
    config.admission_consumption_prefix.clear();
    EXPECT_THROW(config.validate(), std::invalid_argument);

    config.admission_consumption_prefix = "/realmmesh/admission/consumption";
    config.admission_reservation_ttl = 0s;
    EXPECT_THROW(config.validate(), std::invalid_argument);
}

TEST(GatewayLoginConfigTest, RejectsMalformedAdmissionKeyRing) {
    GatewayLoginConfig config = valid_config();
    ASSERT_EQ(config.admission_grant_keys.size(), 1U);

    config.admission_grant_keys.clear();
    EXPECT_THROW(config.validate(), std::invalid_argument);

    config.admission_grant_keys = {
        {.kid = "admission-grant-v1", .public_key_environment = ""}};
    EXPECT_THROW(config.validate(), std::invalid_argument);

    config.admission_grant_keys = {
        {.kid = "", .public_key_environment = "REALMMESH_ADMISSION_GRANT_PUBLIC_KEY"}};
    EXPECT_THROW(config.validate(), std::invalid_argument);

    config.admission_grant_keys = {
        {.kid = "admission-grant-v1",
         .public_key_environment = "REALMMESH_ADMISSION_GRANT_PUBLIC_KEY"},
        {.kid = "admission-grant-v1",
         .public_key_environment = "REALMMESH_ADMISSION_GRANT_PUBLIC_KEY_OLD"}};
    EXPECT_THROW(config.validate(), std::invalid_argument);

    config.admission_grant_keys = {
        {.kid = "admission-grant-v1",
         .public_key_environment = "REALMMESH_ADMISSION_GRANT_PUBLIC_KEY"},
        {.kid = "admission-grant-v0",
         .public_key_environment = "REALMMESH_ADMISSION_GRANT_PUBLIC_KEY_OLD"}};
    EXPECT_NO_THROW(config.validate());
}

TEST(GatewayLoginConfigTest, RejectsGrantWindowOutsideProtocolLimits) {
    GatewayLoginConfig config = valid_config();
    config.admission_grant_window = 0s;
    EXPECT_THROW(config.validate(), std::invalid_argument);

    config.admission_grant_window = common::admission_grant_max_window + 1s;
    EXPECT_THROW(config.validate(), std::invalid_argument);

    config.admission_grant_window = common::admission_grant_max_window;
    EXPECT_NO_THROW(config.validate());
}

TEST(GatewayLoginConfigTest, LoaderRejectsRetiredSingleKidKeyName) {
    EXPECT_THROW(
        static_cast<void>(parse_lua(
            "admission_grant_kid = \"admission-grant-v1\"")),
        std::invalid_argument);
}

TEST(GatewayLoginConfigTest, LoaderParsesKeyRingForRotationOverlap) {
    const auto config = parse_lua(
        "grant_keys = { { kid = \"admission-grant-v2\", "
        "public_key_environment = \"REALMMESH_ADMISSION_GRANT_PUBLIC_KEY\" }, "
        "{ kid = \"admission-grant-v1\", public_key_environment = "
        "\"REALMMESH_ADMISSION_GRANT_PUBLIC_KEY_OLD\" } }, "
        "grant_window_seconds = 600");
    ASSERT_EQ(config.login.admission_grant_keys.size(), 2U);
    EXPECT_EQ(config.login.admission_grant_keys.at(0).kid, "admission-grant-v2");
    EXPECT_EQ(
        config.login.admission_grant_keys.at(0).public_key_environment,
        "REALMMESH_ADMISSION_GRANT_PUBLIC_KEY");
    EXPECT_EQ(config.login.admission_grant_keys.at(1).kid, "admission-grant-v1");
    EXPECT_EQ(config.login.admission_grant_window, 600s);
    EXPECT_NO_THROW(config.login.validate());
}

}
}
