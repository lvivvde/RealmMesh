#include "realmmesh/cluster/etcd_service_registry.hpp"
#include "realmmesh/cluster/service_resolver.hpp"
#include "realmmesh/test_support/registration_wait.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <deque>
#include <future>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace realm::cluster {
namespace {

using Json = nlohmann::json;

class ScriptedEtcdHttpClient final : public IEtcdHttpClient {
public:
    struct Step {
        std::string path;
        std::optional<std::string> response;
        std::string error;
    };

    explicit ScriptedEtcdHttpClient(std::vector<Step> steps)
        : steps_(steps.begin(), steps.end()) {}

    std::optional<std::string> post(
        std::string_view path,
        std::string_view json_body,
        std::string* error) override {
        const std::scoped_lock lock(mutex_);
        if (steps_.empty()) {
            ADD_FAILURE() << "unexpected etcd request: " << path;
            return std::nullopt;
        }
        auto step = std::move(steps_.front());
        steps_.pop_front();
        EXPECT_EQ(path, step.path);
        requests_.push_back(Json::parse(json_body));
        if (!step.response.has_value() && error != nullptr) *error = step.error;
        return step.response;
    }

    [[nodiscard]] std::vector<Json> requests() const {
        const std::scoped_lock lock(mutex_);
        return requests_;
    }

    [[nodiscard]] bool complete() const {
        const std::scoped_lock lock(mutex_);
        return steps_.empty();
    }

private:
    mutable std::mutex mutex_;
    std::deque<Step> steps_;
    std::vector<Json> requests_;
};

std::string base64(std::string_view input) {
    static constexpr std::string_view alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string output;
    for (std::size_t offset = 0; offset < input.size(); offset += 3U) {
        const auto first = static_cast<unsigned char>(input[offset]);
        const auto second = offset + 1U < input.size()
                                ? static_cast<unsigned char>(input[offset + 1U])
                                : 0U;
        const auto third = offset + 2U < input.size()
                               ? static_cast<unsigned char>(input[offset + 2U])
                               : 0U;
        const auto value = (static_cast<std::uint32_t>(first) << 16U) |
                           (static_cast<std::uint32_t>(second) << 8U) |
                           static_cast<std::uint32_t>(third);
        output.push_back(alphabet[(value >> 18U) & 0x3FU]);
        output.push_back(alphabet[(value >> 12U) & 0x3FU]);
        output.push_back(
            offset + 1U < input.size() ? alphabet[(value >> 6U) & 0x3FU] : '=');
        output.push_back(
            offset + 2U < input.size() ? alphabet[value & 0x3FU] : '=');
    }
    return output;
}

EtcdRegistryOptions test_options() {
    return {
        .endpoint = "http://unused",
        .key_prefix = "/realmmesh/services",
        .request_timeout = std::chrono::milliseconds(50),
        .watch_interval = std::chrono::milliseconds(50),
        .background_maintenance = false,
    };
}

ServiceInstance gateway_instance() {
    return {
        .type = "gateway",
        .instance_id = "gateway-01",
        .node_id = "node-01",
        .zone = "development",
        .endpoints =
            {
                {
                    .name = "client_quic",
                    .protocol = network::TransportProtocol::Quic,
                    .address = "127.0.0.1",
                    .port = 8000,
                },
                {
                    .name = "client_tls_tcp",
                    .protocol = network::TransportProtocol::TlsTcp,
                    .address = "127.0.0.1",
                    .port = 8000,
                },
            },
        .weight = 100,
        .version = "0.1.0",
    };
}

std::string encoded_gateway_value() {
    return base64(Json({
                           {"type", "gateway"},
                           {"instance_id", "gateway-01"},
                           {"node_id", "node-01"},
                           {"zone", "development"},
                           {"endpoints",
                            Json::array({
                                {
                                    {"name", "client_quic"},
                                    {"protocol", "quic"},
                                    {"address", "127.0.0.1"},
                                    {"port", 8000},
                                },
                                {
                                    {"name", "client_tls_tcp"},
                                    {"protocol", "tls_tcp"},
                                    {"address", "127.0.0.1"},
                                    {"port", 8000},
                                },
                            })},
                           {"weight", 100},
                           {"version", "0.1.0"},
                       })
                      .dump());
}

std::string gateway_snapshot() {
    return Json{
        {"header", {{"revision", "1"}}},
        {"count", "1"},
        {"kvs", Json::array({{
            {"key", base64("/realmmesh/services/gateway/gateway-01")},
            {"value", encoded_gateway_value()}}})}
    }.dump();
}

TEST(EtcdServiceRegistryTest, RegistersRefreshesAndRevokesLeasedInstance) {
    using Step = ScriptedEtcdHttpClient::Step;
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/lease/grant", R"({"ID":"11","TTL":"9"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/grant", R"({"ID":"12","TTL":"9"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/revoke", R"({})", {}},
        {"/v3/lease/revoke", R"({})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);

    const auto registration =
        registry.register_instance(gateway_instance(), std::chrono::seconds(9));
    ASSERT_EQ(registration.status, RegistryStatus::Success);
    ASSERT_NE(registration.id, invalid_registration_id);
    EXPECT_TRUE(registry.refresh_registration(registration.id));
    EXPECT_TRUE(registry.unregister_instance(registration.id));
    EXPECT_TRUE(http->complete());

    const auto requests = http->requests();
    ASSERT_EQ(requests.size(), 6U);
    EXPECT_EQ(requests[0].at("TTL"), "9");
    EXPECT_EQ(
        requests[1].at("success").at(0).at("requestPut").at("lease"), "11");
    const auto& previous = requests[3].at("compare").at(0);
    EXPECT_EQ(previous.at("key"), base64("/realmmesh/services/gateway/gateway-01"));
    EXPECT_EQ(previous.at("target"), "LEASE");
    EXPECT_EQ(previous.at("result"), "EQUAL");
    EXPECT_EQ(previous.at("lease"), "11");
    EXPECT_EQ(
        requests[3].at("success").at(0).at("requestPut").at("lease"), "12");
    EXPECT_EQ(requests[4].at("ID"), "11");
    EXPECT_EQ(requests[5].at("ID"), "12");
}

TEST(EtcdServiceRegistryTest, RevokingAConcurrentRenewalDoesNotBlockSnapshotReads) {
    using namespace std::chrono_literals;
    struct DelayedRenewal final : IEtcdHttpClient {
        std::promise<void> granting, resume, revoking, release;
        std::vector<std::string> revoked;
        std::mutex mutex;
        int grants{};
        int transactions{};

        std::optional<std::string> post(
            std::string_view path, std::string_view body, std::string*) override {
            if (path == "/v3/kv/range") return gateway_snapshot();
            if (path == "/v3/lease/grant") {
                const int lease = ++grants;
                if (lease == 2) {
                    granting.set_value();
                    EXPECT_EQ(resume.get_future().wait_for(3s), std::future_status::ready);
                }
                return Json{{"ID", std::to_string(lease)}}.dump();
            }
            if (path == "/v3/kv/txn") {
                ++transactions;
                return R"({"succeeded":true})";
            }
            EXPECT_EQ(path, "/v3/lease/revoke");
            const auto id = Json::parse(body).at("ID").get<std::string>();
            {
                const std::scoped_lock lock(mutex);
                revoked.push_back(id);
            }
            if (id == "2") {
                revoking.set_value();
                EXPECT_EQ(release.get_future().wait_for(3s), std::future_status::ready);
            }
            return "{}";
        }
    };
    auto http = std::make_shared<DelayedRenewal>();
    EtcdServiceRegistry registry(test_options(), http);
    const auto registration = registry.register_instance(gateway_instance(), 9s);
    ASSERT_EQ(registration.status, RegistryStatus::Success);
    ServiceResolver resolver(
        registry, "gateway", network::TransportProtocol::TlsTcp);
    const auto before = resolver.endpoints();
    ASSERT_TRUE(before);
    ASSERT_EQ(before->size(), 1u);
    auto refresh = std::async(std::launch::async, [&] {
        return registry.refresh_registration(registration.id);
    });
    ASSERT_EQ(http->granting.get_future().wait_for(3s), std::future_status::ready);
    auto unregister = std::async(std::launch::async, [&] {
        return registry.unregister_instance(registration.id);
    });
    EXPECT_EQ(unregister.wait_for(500ms), std::future_status::ready);
    http->resume.set_value();
    ASSERT_EQ(http->revoking.get_future().wait_for(3s), std::future_status::ready);
    auto read = std::async(std::launch::async, [&] { return resolver.endpoints(); });
    EXPECT_EQ(read.wait_for(250ms), std::future_status::ready);
    http->release.set_value();
    EXPECT_EQ(read.get(), before);
    EXPECT_TRUE(unregister.get());
    EXPECT_FALSE(refresh.get());
    EXPECT_EQ(http->transactions, 1);
    EXPECT_EQ(http->revoked, (std::vector<std::string>{"1", "2"}));
}

TEST(EtcdServiceRegistryTest, RejectsDuplicateInstanceAtomically) {
    using Step = ScriptedEtcdHttpClient::Step;
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/lease/grant", R"({"ID":"21","TTL":"10"})", {}},
        {"/v3/kv/txn", R"({"succeeded":false})", {}},
        {"/v3/lease/revoke", R"({})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);

    const auto result = registry.register_instance(
        gateway_instance(), std::chrono::seconds(10));

    EXPECT_EQ(result.status, RegistryStatus::AlreadyExists);
    EXPECT_EQ(result.id, invalid_registration_id);
    EXPECT_TRUE(http->complete());
}

TEST(EtcdServiceRegistryTest, DiscoversAndDecodesMultiProtocolEndpoints) {
    using Step = ScriptedEtcdHttpClient::Step;
    const auto response = gateway_snapshot();
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/kv/range", response, {}},
    });
    EtcdServiceRegistry registry(test_options(), http);

    EXPECT_EQ(
        registry.discover("gateway"),
        std::vector<ServiceInstance>{gateway_instance()});
    EXPECT_TRUE(http->complete());
}

TEST(EtcdServiceRegistryTest, InvalidPortsCannotBecomeCandidatesThroughNumericConversion) {
    using Step = ScriptedEtcdHttpClient::Step;
    Json entries = Json::array();
    const auto add = [&](std::string id, Json port) {
        const Json value{
            {"type", "friend"}, {"instance_id", id}, {"node_id", "node-01"},
            {"zone", "development"},
            {"endpoints", Json::array({{
                {"name", "friend_rpc"}, {"protocol", "tls_tcp"},
                {"address", "127.0.0.1"}, {"port", port}}})}};
        entries.push_back({
            {"key", base64("/realmmesh/services/friend/" + id)},
            {"value", base64(value.dump())}});
    };
    const auto snapshot = [&] {
        return Json{{"header", {{"revision", "1"}}},
                    {"count", std::to_string(entries.size())}, {"kvs", entries}}.dump();
    };
    for (const auto& port : Json::array({-58136, 72936, 7400.5, 7400.0, 0, 65536, "7400", true, nullptr}))
        add("friend-" + std::to_string(entries.size()), port);
    const auto invalid = snapshot();
    add("friend-low", 1);
    add("friend-high", 65535);
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/kv/range", snapshot(), {}},
        {"/v3/kv/range", invalid, {}},
    });
    EtcdServiceRegistry registry(test_options(), http);
    ServiceResolver resolver(registry, "friend", network::TransportProtocol::TlsTcp);
    const auto mixed = resolver.endpoints();
    ASSERT_TRUE(mixed);
    EXPECT_EQ(mixed->size(), 2U);
    EXPECT_EQ(mixed->at("friend-low").port, 1);
    EXPECT_EQ(mixed->at("friend-high").port, 65535);
    registry.poll_once();
    const auto empty = resolver.endpoints();
    ASSERT_TRUE(empty);
    EXPECT_TRUE(empty->empty());
    EXPECT_TRUE(http->complete());
}

TEST(EtcdServiceRegistryTest, FailedReadDoesNotHideTheNextEmptySnapshot) {
    using Step = ScriptedEtcdHttpClient::Step;
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/kv/range", std::nullopt, "read timeout"},
        {"/v3/kv/range", R"({"header":{"revision":"42"}})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);

    EXPECT_FALSE(registry.try_discover("gateway"));
    const auto recovered = registry.try_discover("gateway");
    ASSERT_TRUE(recovered);
    EXPECT_TRUE(recovered->empty());
}

TEST(EtcdServiceRegistryTest, CorruptRangeCannotPublishAnEmptySnapshot) {
    using Step = ScriptedEtcdHttpClient::Step;
    for (const auto* response : {
             R"({})",
             R"({"error":"unavailable"})",
             R"({"count":"1"})",
             R"({"header":{"revision":"0"}})",
             R"({"header":{"revision":"2"},"error":"unavailable"})",
             R"({"header":{"revision":"2"},"count":"1"})",
             R"({"header":{"revision":"2"},"count":"1","kvs":[]})",
             R"({"header":{"revision":"2"},"count":"bad"})",
             R"({"header":{"revision":"2"},"more":true})",
             R"({"header":{"revision":"2"},"kvs":{}})",
             R"({"header":{"revision":"2"},"count":"1","kvs":[{}]})",
             R"({"header":{"revision":"2"},"count":"1","kvs":[{"value":"e30="}]})",
             R"({"header":{"revision":"2"},"count":"1","kvs":[{"key":"!!!","value":"e30="}]})"}) {
        SCOPED_TRACE(response);
        auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
            {"/v3/kv/range", response, {}},
            {"/v3/kv/range", gateway_snapshot(), {}},
            {"/v3/kv/range", response, {}},
            {"/v3/kv/range", R"({"header":{"revision":"3"}})", {}},
        });
        EtcdServiceRegistry registry(test_options(), http);
        ServiceResolver resolver(
            registry, "gateway", network::TransportProtocol::TlsTcp);
        EXPECT_FALSE(resolver.endpoints());
        registry.poll_once();
        const auto original = resolver.endpoints();
        ASSERT_TRUE(original);
        ASSERT_EQ(original->size(), 1u);
        registry.poll_once();
        EXPECT_EQ(resolver.endpoints(), original);
        registry.poll_once();
        const auto empty = resolver.endpoints();
        ASSERT_TRUE(empty);
        EXPECT_TRUE(empty->empty());
        EXPECT_TRUE(http->complete());
    }
}

TEST(RegistrationWaitTest, FailedReadCannotAuthorizeSameNameRestart) {
    using Step = ScriptedEtcdHttpClient::Step;
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/kv/range", std::nullopt, {}},
    });
    EtcdServiceRegistry registry(test_options(), http);

    EXPECT_EQ(
        test_support::registration_state(registry, "gateway", "gateway-01"),
        test_support::RegistrationState::Unknown);
}

TEST(RegistrationWaitTest, InvalidInstanceValueCannotHideAnOccupiedKey) {
    using Step = ScriptedEtcdHttpClient::Step;
    const auto old_key = base64("/realmmesh/services/gateway/gateway-01");
    const auto broken = Json({
        {"header", {{"revision", "42"}}},
        {"count", "1"},
        {"kvs", Json::array({{{"key", old_key}, {"value", base64("{}")}}})}
    }).dump();
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/kv/range", broken, {}},
        {"/v3/kv/range", R"({"header":{"revision":"42"},"count":"1"})", {}},
        {"/v3/kv/range", R"({"header":{"revision":"44"}})", {}},
        {"/v3/kv/range", R"({})", {}},
        {"/v3/kv/range", R"({"header":{"revision":"44"},"count":"invalid"})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);
    EXPECT_TRUE(registry.discover("gateway").empty());
    const auto state = [&] {
        return test_support::registration_state(registry, "gateway", "gateway-01");
    };
    EXPECT_EQ(state(), test_support::RegistrationState::Present);
    EXPECT_EQ(state(), test_support::RegistrationState::Absent);
    EXPECT_EQ(state(), test_support::RegistrationState::Unknown);
    EXPECT_EQ(state(), test_support::RegistrationState::Unknown);
    ASSERT_TRUE(http->complete());
    const auto requests = http->requests();
    EXPECT_EQ(requests.at(1).at("key"), old_key);
    EXPECT_FALSE(requests.at(1).contains("range_end"));
    EXPECT_TRUE(requests.at(1).value("count_only", false));
}

TEST(RegistrationWaitTest, OnlyTheTargetInstanceMustLeave) {
    using Step = ScriptedEtcdHttpClient::Step;
    const auto response = R"({"header":{"revision":"90"},"count":"1"})";
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/kv/range", R"({"header":{"revision":"90"},"count":"0"})", {}},
        {"/v3/kv/range", response, {}},
        {"/v3/kv/range", response, {}},
    });
    EtcdServiceRegistry registry(test_options(), http);

    EXPECT_EQ(
        test_support::registration_state(registry, "gateway", "gateway-02"),
        test_support::RegistrationState::Absent);
    EXPECT_EQ(
        test_support::registration_state(registry, "gateway", "gateway-01"),
        test_support::RegistrationState::Present);
    EXPECT_EQ(
        test_support::registration_state(registry, "gateway"),
        test_support::RegistrationState::Present);
    const auto requests = http->requests();
    ASSERT_EQ(requests.size(), 3u);
    EXPECT_EQ(requests[0].at("key"), base64("/realmmesh/services/gateway/gateway-02"));
    EXPECT_EQ(requests[1].at("key"), base64("/realmmesh/services/gateway/gateway-01"));
    EXPECT_EQ(requests[2].at("key"), base64("/realmmesh/services/gateway/"));
    EXPECT_EQ(requests[2].at("range_end"), base64("/realmmesh/services/gateway0"));
}

TEST(RegistrationWaitTest, RecoversFromTransientReadWhileOldInstanceIsAlive) {
    using namespace std::chrono_literals;
    using Step = ScriptedEtcdHttpClient::Step;
    const auto response = R"({"header":{"revision":"90"},"count":"1"})";
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/kv/range", std::nullopt, "timeout"},
        {"/v3/kv/range", response, {}},
        {"/v3/kv/range", R"({"header":{"revision":"91"}})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);

    EXPECT_NO_THROW(test_support::wait_for_registration_expiry(
        registry, "gateway", "gateway-01", 1s, 1ms));
    EXPECT_TRUE(http->complete());
}

TEST(RegistrationWaitTest, TimeoutDistinguishesUnknownFromStillRegistered) {
    using namespace std::chrono_literals;
    using Step = ScriptedEtcdHttpClient::Step;
    const auto response = R"({"header":{"revision":"90"},"count":"1"})";
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/kv/range", std::nullopt, "read timeout"},
        {"/v3/kv/range", response, {}},
    });
    EtcdServiceRegistry registry(test_options(), http);

    for (const auto* reason : {"registration lookup failed: gateway/gateway-01",
                               "old registration did not expire: gateway/gateway-01"}) {
        try {
            test_support::wait_for_registration_expiry(
                registry, "gateway", "gateway-01", 1ms, 1ms);
            FAIL() << "restart without a confirmed expiry";
        } catch (const std::runtime_error& error) {
            EXPECT_TRUE(std::string_view(error.what()).starts_with(reason));
        }
    }
    EXPECT_TRUE(http->complete());
}

TEST(EtcdServiceRegistryTest, RejectsInvalidServiceTypeWithoutEtcdRequest) {
    auto http = std::make_shared<ScriptedEtcdHttpClient>(
        std::vector<ScriptedEtcdHttpClient::Step>{});
    EtcdServiceRegistry registry(test_options(), http);
    auto instance = gateway_instance();
    instance.type = "Gateway";

    const auto result =
        registry.register_instance(instance, std::chrono::seconds(9));

    EXPECT_EQ(result.status, RegistryStatus::InvalidArgument);
    EXPECT_TRUE(http->requests().empty());
}

TEST(EtcdServiceRegistryTest, DiscoverDropsRecordsWithInvalidServiceType) {
    using Step = ScriptedEtcdHttpClient::Step;
    const auto invalid_value = base64(Json({
                                               {"type", "Gateway!"},
                                               {"instance_id", "gateway-02"},
                                               {"node_id", "node-01"},
                                               {"zone", "development"},
                                               {"endpoints",
                                                Json::array({{
                                                    {"name", "client_tls_tcp"},
                                                    {"protocol", "tls_tcp"},
                                                    {"address", "127.0.0.1"},
                                                    {"port", 8001},
                                                }})},
                                           })
                                          .dump());
    const auto response =
        Json({
                 {"header", {{"revision", "5"}}},
                 {"count", "2"},
                 {"kvs",
                  Json::array({
                      {{"key", base64("/realmmesh/services/gateway/gateway-02")},
                       {"value", invalid_value}},
                      {{"key", base64("/realmmesh/services/gateway/gateway-01")},
                       {"value", encoded_gateway_value()}},
                  })},
             })
            .dump();
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/kv/range", response, {}},
    });
    EtcdServiceRegistry registry(test_options(), http);

    EXPECT_EQ(
        registry.discover("gateway"),
        std::vector<ServiceInstance>{gateway_instance()});
    EXPECT_TRUE(http->complete());
}

TEST(EtcdServiceRegistryTest, PublishesSnapshotChangesToWatchers) {
    using Step = ScriptedEtcdHttpClient::Step;
    const auto populated = gateway_snapshot();
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/kv/range", R"({"header":{"revision":"2"},"kvs":[]})", {}},
        {"/v3/kv/range", populated, {}},
        {"/v3/kv/range", R"({"header":{"revision":"2"},"kvs":[]})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);
    std::vector<ServiceEvent> events;
    const auto watch = registry.watch(
        "gateway", [&events](const ServiceEvent& event) {
            events.push_back(event);
        });

    registry.poll_once();
    registry.poll_once();

    ASSERT_EQ(events.size(), 2U);
    EXPECT_EQ(
        events[0], (ServiceEvent{ServiceEventKind::Added, gateway_instance()}));
    EXPECT_EQ(
        events[1],
        (ServiceEvent{ServiceEventKind::Removed, gateway_instance()}));
    EXPECT_TRUE(registry.cancel_watch(watch));
    EXPECT_TRUE(http->complete());
}

TEST(
    EtcdServiceRegistryTest,
    ResolverSeparatesUnknownEmptyAndCompleteSnapshots) {
    using Step = ScriptedEtcdHttpClient::Step;
    const auto populated = gateway_snapshot();
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/kv/range", std::nullopt, "unavailable"},
        {"/v3/kv/range", R"({"header":{"revision":"2"},"kvs":[]})", {}},
        {"/v3/kv/range", populated, {}},
    });
    EtcdServiceRegistry registry(test_options(), http);
    ServiceResolver resolver(
        registry, "gateway", network::TransportProtocol::TlsTcp);
    EXPECT_FALSE(resolver.endpoints());
    registry.poll_once();
    const auto empty = resolver.endpoints();
    ASSERT_TRUE(empty);
    EXPECT_TRUE(empty->empty());
    registry.poll_once();
    const auto endpoints = resolver.endpoints();
    ASSERT_TRUE(endpoints);
    ASSERT_EQ(endpoints->size(), 1);
    EXPECT_EQ(endpoints->at("gateway-01"), gateway_instance().endpoints[1]);
    EXPECT_TRUE(http->complete());
}
TEST(EtcdServiceRegistryTest, RemovalCannotOvertakeInitialSnapshot) {
    using Step = ScriptedEtcdHttpClient::Step;
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/kv/range", gateway_snapshot(), {}},
        {"/v3/kv/range", R"({"header":{"revision":"2"},"kvs":[]})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);
    std::vector<ServiceEventKind> events;
    const auto watch = registry.watch("gateway", [&](const ServiceEvent& event) {
        if (event.kind == ServiceEventKind::Added) {
            std::jthread refresh([&] { registry.poll_once(); });
        }
        events.push_back(event.kind);
    });

    ASSERT_EQ(events.size(), 1u);
    registry.poll_once();

    EXPECT_TRUE(registry.watch_ready(watch));
    ASSERT_EQ(events.size(), 2u);
    EXPECT_EQ(events.front(), ServiceEventKind::Added);
    EXPECT_EQ(events.back(), ServiceEventKind::Removed);
    EXPECT_TRUE(registry.cancel_watch(watch));
    EXPECT_TRUE(http->complete());
}

TEST(EtcdServiceRegistryTest, OlderRefreshCannotRestoreARemovedInstance) {
    struct DelayedRange final : IEtcdHttpClient {
        EtcdServiceRegistry* registry{};
        unsigned reads{};

        std::optional<std::string> post(
            std::string_view, std::string_view, std::string*) override {
            const auto read = ++reads;
            if (read == 2) {
                std::jthread refresh([this] { registry->poll_once(); });
            }
            if (read <= 2) return gateway_snapshot();
            return R"({"header":{"revision":"2"},"kvs":[]})";
        }
    };
    auto http = std::make_shared<DelayedRange>();
    EtcdServiceRegistry registry(test_options(), http);
    http->registry = &registry;
    std::vector<ServiceEventKind> events;
    const auto watch = registry.watch("gateway", [&](const ServiceEvent& event) {
        events.push_back(event.kind);
    });

    registry.poll_once();
    registry.poll_once();

    EXPECT_TRUE(registry.watch_ready(watch));
    ASSERT_EQ(events.size(), 2u);
    EXPECT_EQ(events.front(), ServiceEventKind::Added);
    EXPECT_EQ(events.back(), ServiceEventKind::Removed);
    EXPECT_TRUE(registry.cancel_watch(watch));
}

TEST(EtcdServiceRegistryTest, WatchIsNotReadyWhilePublishingChanges) {
    using Step = ScriptedEtcdHttpClient::Step;
    const auto populated = gateway_snapshot();
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/kv/range", R"({"header":{"revision":"2"},"kvs":[]})", {}},
        {"/v3/kv/range", populated, {}},
        {"/v3/kv/range", R"({"header":{"revision":"2"},"kvs":[]})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);
    WatchId watch = invalid_watch_id;
    int delivered = 0;
    watch = registry.watch("gateway", [&](const ServiceEvent&) {
        EXPECT_FALSE(registry.watch_ready(watch));
        ++delivered;
    });
    EXPECT_TRUE(registry.watch_ready(watch));
    registry.poll_once();
    EXPECT_TRUE(registry.watch_ready(watch));
    registry.poll_once();
    EXPECT_EQ(delivered, 2);
    EXPECT_TRUE(registry.watch_ready(watch));
    EXPECT_TRUE(registry.cancel_watch(watch));
    EXPECT_FALSE(registry.watch_ready(watch));
    EXPECT_TRUE(http->complete());
}

constexpr std::string_view gateway_key = "/realmmesh/services/gateway/gateway-01";

void expect_lease_compare(
    const Json& request, std::string_view lease, std::string_view owner = gateway_key) {
    const auto& compare = request.at("compare");
    ASSERT_EQ(compare.size(), 1u);
    const auto& condition = compare.at(0);
    EXPECT_EQ(condition.at("key"), base64(owner));
    EXPECT_EQ(condition.at("result"), "EQUAL");
    if (lease.empty()) {
        EXPECT_EQ(condition.at("target"), "VERSION");
        EXPECT_EQ(condition.at("version"), "0");
    } else {
        EXPECT_EQ(condition.at("target"), "LEASE");
        EXPECT_EQ(condition.at("lease"), std::string(lease));
    }
}

void expect_attached_put(
    const Json& operation, std::string_view lease, std::string_view key, std::string_view value) {
    const auto& put = operation.at("requestPut");
    EXPECT_EQ(put.at("key"), base64(key));
    EXPECT_EQ(put.at("value"), base64(value));
    EXPECT_EQ(put.at("lease"), std::string(lease));
}

void expect_leased_write(
    const Json& request, std::string_view lease, std::string_view key, std::string_view value,
    std::string_view owner = gateway_key) {
    expect_lease_compare(request, lease, owner);
    const auto& writes = request.at("success");
    ASSERT_EQ(writes.size(), 1u);
    expect_attached_put(writes.at(0), lease, key, value);
}

void expect_renewal(
    const Json& request, std::string_view previous, std::string_view lease,
    std::initializer_list<std::pair<std::string_view, std::string_view>> attached) {
    expect_lease_compare(request, previous);
    const auto& writes = request.at("success");
    ASSERT_EQ(writes.size(), attached.size() + 1u);
    const auto& instance = writes.at(0).at("requestPut");
    EXPECT_EQ(instance.at("key"), base64(gateway_key));
    EXPECT_EQ(instance.at("value"), encoded_gateway_value());
    EXPECT_EQ(instance.at("lease"), std::string(lease));
    std::size_t index = 1;
    for (const auto& [key, value] : attached)
        expect_attached_put(writes.at(index++), lease, key, value);
}

TEST(EtcdServiceRegistryTest, PutLeasedWritesKeyUnderRegistrationLease) {
    using Step = ScriptedEtcdHttpClient::Step;
    const std::string budget_key =
        "/realmmesh/budgets/service/gateway/gateway-01/budget";
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/lease/grant", R"({"ID":"31","TTL":"9"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/revoke", R"({})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);

    const auto registration =
        registry.register_instance(gateway_instance(), std::chrono::seconds(9));
    ASSERT_EQ(registration.status, RegistryStatus::Success);
    EXPECT_TRUE(
        registry.put_leased(registration.id, budget_key, R"({"conn_free":99})"));
    EXPECT_TRUE(registry.unregister_instance(registration.id));
    EXPECT_TRUE(http->complete());

    const auto requests = http->requests();
    ASSERT_EQ(requests.size(), 4U);
    expect_leased_write(requests[2], "31", budget_key, R"({"conn_free":99})");
    EXPECT_EQ(requests[3].at("ID"), "31");
}

TEST(EtcdServiceRegistryTest, PutLeasedUnknownRegistrationReturnsFalse) {
    using Step = ScriptedEtcdHttpClient::Step;
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{});
    EtcdServiceRegistry registry(test_options(), http);

    EXPECT_FALSE(registry.put_leased(
        42, "/realmmesh/budgets/service/gateway/x/budget", "{}"));
    EXPECT_TRUE(http->complete());
}

TEST(EtcdServiceRegistryTest, RefreshRewritesLeasedKeysUnderNewLease) {
    using Step = ScriptedEtcdHttpClient::Step;
    const std::string budget_key =
        "/realmmesh/budgets/service/gateway/gateway-01/budget";
    const std::string budget_value = R"({"conn_free":98,"fetch_free":10})";
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/lease/grant", R"({"ID":"41","TTL":"9"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/grant", R"({"ID":"42","TTL":"9"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/revoke", R"({})", {}},
        {"/v3/lease/revoke", R"({})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);

    const auto registration =
        registry.register_instance(gateway_instance(), std::chrono::seconds(9));
    ASSERT_EQ(registration.status, RegistryStatus::Success);
    ASSERT_TRUE(registry.put_leased(registration.id, budget_key, budget_value));
    EXPECT_TRUE(registry.refresh_registration(registration.id));
    EXPECT_TRUE(registry.unregister_instance(registration.id));
    EXPECT_TRUE(http->complete());

    const auto requests = http->requests();
    ASSERT_EQ(requests.size(), 7U);
    expect_leased_write(requests[2], "41", budget_key, budget_value);
    expect_renewal(requests[4], "41", "42", {{budget_key, budget_value}});
    EXPECT_EQ(requests[5].at("ID"), "41");
    EXPECT_EQ(requests[6].at("ID"), "42");
}

class PausedLeaseRenewal final : public IEtcdHttpClient {
public:
    explicit PausedLeaseRenewal(std::string_view pause_path)
        : pause_path_(pause_path) {}

    std::promise<void> paused, resume;
    std::vector<Json> transactions;

    std::optional<std::string> post(
        std::string_view path, std::string_view body, std::string*) override {
        const auto request = Json::parse(body);
        std::unique_lock lock(mutex_);
        if (path == "/v3/lease/grant") {
            const auto lease = ++grants_;
            if (path == pause_path_ && lease == 2) pause(lock);
            return Json{{"ID", std::to_string(lease)}}.dump();
        }
        if (path == "/v3/lease/revoke") return "{}";
        if (path != "/v3/kv/txn") {
            ADD_FAILURE() << "unexpected etcd request: " << path;
            return std::nullopt;
        }
        transactions.push_back(request);
        const auto& put = request.at("success").at(0).at("requestPut");
        if (path == pause_path_ && put.at("lease") == "2") pause(lock);
        return R"({"succeeded":true})";
    }

private:
    void pause(std::unique_lock<std::mutex>& lock) {
        using namespace std::chrono_literals;
        pause_path_ = {};
        lock.unlock();
        paused.set_value();
        EXPECT_EQ(resume.get_future().wait_for(3s), std::future_status::ready);
    }

    std::mutex mutex_;
    std::string_view pause_path_;
    int grants_{};
};

TEST(EtcdServiceRegistryTest, RenewalCopiesUpdatesAcceptedDuringLeaseGrant) {
    using namespace std::chrono_literals;
    auto http = std::make_shared<PausedLeaseRenewal>("/v3/lease/grant");
    EtcdServiceRegistry registry(test_options(), http);
    const auto registration = registry.register_instance(gateway_instance(), 9s);
    ASSERT_EQ(registration.status, RegistryStatus::Success);
    ASSERT_TRUE(registry.put_leased(registration.id, "/budget", "old"));
    auto refresh = std::async(std::launch::async, [&] {
        return registry.refresh_registration(registration.id);
    });
    ASSERT_EQ(http->paused.get_future().wait_for(3s), std::future_status::ready);
    auto update = std::async(std::launch::async, [&] {
        return registry.put_leased(registration.id, "/budget", "new") &&
               registry.put_leased(registration.id, "/load", "first") &&
               registry.put_leased(registration.id, "/active", "17");
    });
    EXPECT_EQ(update.wait_for(500ms), std::future_status::ready);
    http->resume.set_value();
    EXPECT_TRUE(update.get());
    EXPECT_TRUE(refresh.get());

    const auto& transactions = http->transactions;
    ASSERT_EQ(transactions.size(), 6u);
    expect_leased_write(transactions[1], "1", "/budget", "old");
    expect_leased_write(transactions[2], "1", "/budget", "new");
    expect_leased_write(transactions[3], "1", "/load", "first");
    expect_leased_write(transactions[4], "1", "/active", "17");
    expect_renewal(transactions[5], "1", "2",
                   {{"/active", "17"}, {"/budget", "new"}, {"/load", "first"}});
}

TEST(EtcdServiceRegistryTest, RenewalOrdersWritesOnlyForTheMigratingRegistration) {
    using namespace std::chrono_literals;
    auto http = std::make_shared<PausedLeaseRenewal>("/v3/kv/txn");
    EtcdServiceRegistry registry(test_options(), http);
    const auto registration = registry.register_instance(gateway_instance(), 9s);
    ASSERT_EQ(registration.status, RegistryStatus::Success);
    ASSERT_TRUE(registry.put_leased(registration.id, "/budget", "old"));
    auto refresh = std::async(std::launch::async, [&] {
        return registry.refresh_registration(registration.id);
    });
    ASSERT_EQ(http->paused.get_future().wait_for(3s), std::future_status::ready);
    std::promise<void> writing;
    auto update = std::async(std::launch::async, [&] {
        writing.set_value();
        return registry.put_leased(registration.id, "/budget", "new");
    });
    ASSERT_EQ(writing.get_future().wait_for(3s), std::future_status::ready);
    auto independent = std::async(std::launch::async, [&] {
        auto instance = gateway_instance();
        instance.instance_id = "gateway-02";
        const auto other = registry.register_instance(instance, 9s);
        return other.status == RegistryStatus::Success &&
               registry.put_leased(other.id, "/other", "independent");
    });
    EXPECT_EQ(independent.wait_for(500ms), std::future_status::ready);
    EXPECT_EQ(update.wait_for(100ms), std::future_status::timeout);
    http->resume.set_value();
    EXPECT_TRUE(independent.get());
    EXPECT_TRUE(refresh.get());
    EXPECT_TRUE(update.get());

    const auto& transactions = http->transactions;
    ASSERT_EQ(transactions.size(), 6u);
    expect_leased_write(transactions[1], "1", "/budget", "old");
    expect_renewal(transactions[2], "1", "2", {{"/budget", "old"}});
    expect_leased_write(transactions[4], "3", "/other", "independent",
                        "/realmmesh/services/gateway/gateway-02");
    expect_leased_write(transactions[5], "2", "/budget", "new");
}

TEST(EtcdServiceRegistryTest, FailedMigrationRetainsTheLastLeaseAndAcceptsUpdates) {
    using namespace std::chrono_literals;
    using Step = ScriptedEtcdHttpClient::Step;
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/lease/grant", R"({"ID":"71"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/grant", R"({"ID":"72"})", {}},
        {"/v3/kv/txn", R"({"succeeded":false})", {}},
        {"/v3/kv/txn", R"({"succeeded":false})", {}},
        {"/v3/lease/revoke", R"({})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/grant", R"({"ID":"73"})", {}},
        {"/v3/kv/txn", R"({"succeeded":false})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/revoke", R"({})", {}},
        {"/v3/lease/revoke", R"({})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);
    const auto registration = registry.register_instance(gateway_instance(), 9s);
    ASSERT_EQ(registration.status, RegistryStatus::Success);
    ASSERT_TRUE(registry.put_leased(registration.id, "/budget", "old"));
    EXPECT_FALSE(registry.refresh_registration(registration.id));
    ASSERT_TRUE(registry.put_leased(registration.id, "/budget", "new"));
    EXPECT_TRUE(registry.refresh_registration(registration.id));
    EXPECT_TRUE(registry.unregister_instance(registration.id));
    ASSERT_TRUE(http->complete());

    const auto requests = http->requests();
    ASSERT_EQ(requests.size(), 13u);
    expect_leased_write(requests[2], "71", "/budget", "old");
    expect_renewal(requests[4], "71", "72", {{"/budget", "old"}});
    expect_renewal(requests[5], {}, "72", {{"/budget", "old"}});
    EXPECT_EQ(requests[4].at("success"), requests[5].at("success"));
    EXPECT_EQ(requests[6].at("ID"), "72");
    expect_leased_write(requests[7], "71", "/budget", "new");
    expect_renewal(requests[9], "71", "73", {{"/budget", "new"}});
    expect_renewal(requests[10], {}, "73", {{"/budget", "new"}});
    EXPECT_EQ(requests[9].at("success"), requests[10].at("success"));
    EXPECT_EQ(requests[11].at("ID"), "71");
    EXPECT_EQ(requests[12].at("ID"), "73");
}

TEST(EtcdServiceRegistryTest, LostRenewalReplyConfirmsTheLeaseWithoutRepeatingWrites) {
    using namespace std::chrono_literals;
    using Step = ScriptedEtcdHttpClient::Step;
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/lease/grant", R"({"ID":"81"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/grant", R"({"ID":"82"})", {}},
        {"/v3/kv/txn", std::nullopt, "reply lost"},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/revoke", R"({})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/revoke", R"({})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);
    const auto id = registry.register_instance(gateway_instance(), 9s).id;
    ASSERT_TRUE(registry.put_leased(id, "/budget", "old"));
    ASSERT_TRUE(registry.put_leased(id, "/load", "11"));
    ASSERT_TRUE(registry.refresh_registration(id));
    EXPECT_TRUE(registry.put_leased(id, "/budget", "new"));
    EXPECT_TRUE(registry.unregister_instance(id));
    ASSERT_TRUE(http->complete());
    const auto requests = http->requests();
    expect_renewal(requests[5], "81", "82", {{"/budget", "old"}, {"/load", "11"}});
    expect_lease_compare(requests[6], "82");
    EXPECT_TRUE(requests[6].at("success").empty());
    EXPECT_FALSE(requests[6].contains("failure"));
    EXPECT_EQ(requests[7].at("ID"), "81");
    expect_leased_write(requests[8], "82", "/budget", "new");
    EXPECT_EQ(requests[9].at("ID"), "82");
}

TEST(EtcdServiceRegistryTest, UnconfirmedRenewalBlocksWritesUntilTheOwnerIsKnown) {
    using namespace std::chrono_literals;
    using Step = ScriptedEtcdHttpClient::Step;
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/lease/grant", R"({"ID":"91"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/grant", R"({"ID":"92"})", {}},
        {"/v3/kv/txn", R"({"succeeded":"true"})", {}},
        {"/v3/kv/txn", std::nullopt, "comparison unavailable"},
        {"/v3/lease/grant", R"({"ID":"93"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/revoke", R"({})", {}},
        {"/v3/lease/revoke", R"({})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/revoke", R"({})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);
    const auto id = registry.register_instance(gateway_instance(), 9s).id;
    ASSERT_TRUE(registry.put_leased(id, "/budget", "old"));
    EXPECT_FALSE(registry.refresh_registration(id));
    EXPECT_FALSE(registry.put_leased(id, "/budget", "unconfirmed"));
    ASSERT_TRUE(registry.refresh_registration(id));
    EXPECT_TRUE(registry.put_leased(id, "/budget", "new"));
    EXPECT_TRUE(registry.unregister_instance(id));
    ASSERT_TRUE(http->complete());
    const auto requests = http->requests();
    expect_lease_compare(requests[5], "92");
    EXPECT_TRUE(requests[5].at("success").empty());
    EXPECT_EQ(requests[7], requests[5]);
    expect_renewal(requests[8], "92", "93", {{"/budget", "old"}});
    EXPECT_EQ(requests[9].at("ID"), "92");
    EXPECT_EQ(requests[10].at("ID"), "91");
    expect_leased_write(requests[11], "93", "/budget", "new");
    EXPECT_EQ(requests[12].at("ID"), "93");
}

TEST(EtcdServiceRegistryTest, DelayedRenewalsLoseAllLeasesBeforeTheNewOwnerLeaves) {
    using namespace std::chrono_literals;
    using Step = ScriptedEtcdHttpClient::Step;
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/lease/grant", R"({"ID":"11"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/grant", R"({"ID":"12"})", {}},
        {"/v3/kv/txn", R"({"succeeded":false})", {}},
        {"/v3/kv/txn", std::nullopt, "delayed create"},
        {"/v3/kv/txn", R"({"succeeded":false})", {}},
        {"/v3/lease/grant", R"({"ID":"13"})", {}},
        {"/v3/kv/txn", R"({"succeeded":false})", {}},
        {"/v3/lease/timetolive", R"({"ID":"12","TTL":"7"})", {}},
        {"/v3/kv/txn", R"({"succeeded":false})", {}},
        {"/v3/kv/txn", std::nullopt, "delayed create"},
        {"/v3/kv/txn", std::nullopt, "no reply"},
        {"/v3/lease/grant", R"({"ID":"14"})", {}},
        {"/v3/kv/txn", R"({"succeeded":false})", {}},
        {"/v3/lease/timetolive", R"({"ID":"12","TTL":"5"})", {}},
        {"/v3/kv/txn", R"({"succeeded":false})", {}},
        {"/v3/lease/timetolive", R"({"ID":"13","TTL":"8"})", {}},
        {"/v3/kv/txn", R"({"succeeded":false})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/revoke", R"({})", {}},
        {"/v3/lease/revoke", R"({})", {}},
        {"/v3/lease/revoke", R"({})", {}},
        {"/v3/lease/revoke", R"({})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);
    const auto id = registry.register_instance(gateway_instance(), 9s).id;
    ASSERT_TRUE(registry.put_leased(id, "/budget", "old"));
    EXPECT_FALSE(registry.refresh_registration(id));
    EXPECT_FALSE(registry.refresh_registration(id));
    ASSERT_TRUE(registry.refresh_registration(id));
    EXPECT_TRUE(registry.unregister_instance(id));
    ASSERT_TRUE(http->complete());
    const auto requests = http->requests();
    expect_renewal(requests[5], {}, "12", {{"/budget", "old"}});
    expect_renewal(requests[11], {}, "13", {{"/budget", "old"}});
    expect_renewal(requests[19], {}, "14", {{"/budget", "old"}});
    EXPECT_EQ(requests[20].at("ID"), "12");
    EXPECT_EQ(requests[21].at("ID"), "13");
    EXPECT_EQ(requests[22].at("ID"), "11");
    EXPECT_EQ(requests[23].at("ID"), "14");
}

TEST(EtcdServiceRegistryTest, UnregisterRetriesAnUnconfirmedLeaseRevocation) {
    using namespace std::chrono_literals;
    using Step = ScriptedEtcdHttpClient::Step;
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/lease/grant", R"({"ID":"11"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/grant", R"({"ID":"12"})", {}},
        {"/v3/kv/txn", R"({"succeeded":false})", {}},
        {"/v3/kv/txn", std::nullopt, "delayed create"},
        {"/v3/kv/txn", std::nullopt, "no reply"},
        {"/v3/lease/grant", R"({"ID":"13"})", {}},
        {"/v3/kv/txn", R"({"succeeded":false})", {}},
        {"/v3/lease/timetolive", R"({"ID":"12","TTL":"5"})", {}},
        {"/v3/kv/txn", R"({"succeeded":false})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/revoke", std::nullopt, "no reply"},
        {"/v3/lease/revoke", R"({})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/revoke", R"({})", {}},
        {"/v3/lease/revoke", R"({})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);
    const auto id = registry.register_instance(gateway_instance(), 9s).id;
    EXPECT_FALSE(registry.refresh_registration(id));
    EXPECT_TRUE(registry.refresh_registration(id));
    ASSERT_TRUE(registry.put_leased(id, "/budget", "live"));
    EXPECT_TRUE(registry.unregister_instance(id));
    ASSERT_TRUE(http->complete());
    const auto requests = http->requests();
    EXPECT_EQ(requests[11].at("ID"), "12");
    EXPECT_EQ(requests[12].at("ID"), "11");
    expect_leased_write(requests[13], "13", "/budget", "live");
    EXPECT_EQ(requests[14].at("ID"), "12");
    EXPECT_EQ(requests[15].at("ID"), "13");
}

TEST(EtcdServiceRegistryTest, OnlyAnExpiredCandidateCanBeForgottenWithoutRevocation) {
    using namespace std::chrono_literals;
    using Step = ScriptedEtcdHttpClient::Step;
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/lease/grant", R"({"ID":"11"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/grant", R"({"ID":"12"})", {}},
        {"/v3/kv/txn", std::nullopt, "no reply"},
        {"/v3/kv/txn", std::nullopt, "no reply"},
        {"/v3/lease/grant", R"({"ID":"13"})", {}},
        {"/v3/kv/txn", R"({"succeeded":false})", {}},
        {"/v3/lease/timetolive", R"({"ID":"99","TTL":"-1"})", {}},
        {"/v3/lease/revoke", R"({})", {}},
        {"/v3/lease/grant", R"({"ID":"14"})", {}},
        {"/v3/kv/txn", R"({"succeeded":false})", {}},
        {"/v3/lease/timetolive", R"({"ID":"12","TTL":"-1"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/revoke", R"({})", {}},
        {"/v3/lease/revoke", R"({})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);
    const auto id = registry.register_instance(gateway_instance(), 9s).id;
    EXPECT_FALSE(registry.refresh_registration(id));
    EXPECT_FALSE(registry.refresh_registration(id));
    EXPECT_FALSE(registry.put_leased(id, "/budget", "blocked"));
    EXPECT_TRUE(registry.refresh_registration(id));
    EXPECT_TRUE(registry.unregister_instance(id));
    ASSERT_TRUE(http->complete());
    const auto requests = http->requests();
    EXPECT_EQ(requests[7].at("ID"), "12");
    EXPECT_EQ(requests[8].at("ID"), "13");
    EXPECT_EQ(requests[11].at("ID"), "12");
    expect_renewal(requests[12], "11", "14", {});
    EXPECT_EQ(requests[13].at("ID"), "11");
    EXPECT_EQ(requests[14].at("ID"), "14");
}

TEST(EtcdServiceRegistryTest, StaleOrInvalidRepliesCannotAuthorizeAnAttachedWrite) {
    using namespace std::chrono_literals;
    using Step = ScriptedEtcdHttpClient::Step;
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/lease/grant", R"({"ID":"101"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/kv/txn", R"({"header":{"revision":"51"}})", {}},
        {"/v3/kv/txn", R"({"error":"unavailable","succeeded":true})", {}},
        {"/v3/kv/txn", "null", {}},
        {"/v3/kv/txn", R"({"succeeded":1})", {}},
        {"/v3/lease/grant", R"({"ID":"102"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/revoke", R"({})", {}},
        {"/v3/lease/revoke", R"({})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);
    const auto id = registry.register_instance(gateway_instance(), 9s).id;
    EXPECT_FALSE(registry.put_leased(id, gateway_key, "replaced"));
    for (int i = 0; i < 4; ++i)
        EXPECT_FALSE(registry.put_leased(id, "/budget", "stale"));
    EXPECT_TRUE(registry.refresh_registration(id));
    EXPECT_TRUE(registry.unregister_instance(id));
    ASSERT_TRUE(http->complete());
    const auto requests = http->requests();
    for (std::size_t i = 2; i < 6; ++i)
        expect_leased_write(requests[i], "101", "/budget", "stale");
    expect_renewal(requests[7], "101", "102", {});
}

TEST(EtcdServiceRegistryTest, PutLeasedFailureOfNewKeyIsNotTracked) {
    using Step = ScriptedEtcdHttpClient::Step;
    const std::string budget_key =
        "/realmmesh/budgets/service/gateway/gateway-01/budget";
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/lease/grant", R"({"ID":"51","TTL":"9"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/kv/txn", std::nullopt, "etcd down"},
        {"/v3/lease/grant", R"({"ID":"52","TTL":"9"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/revoke", R"({})", {}},
        {"/v3/lease/revoke", R"({})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);

    const auto registration =
        registry.register_instance(gateway_instance(), std::chrono::seconds(9));
    ASSERT_EQ(registration.status, RegistryStatus::Success);
    EXPECT_FALSE(
        registry.put_leased(registration.id, budget_key, R"({"conn_free":1})"));
    EXPECT_TRUE(registry.refresh_registration(registration.id));
    EXPECT_TRUE(registry.unregister_instance(registration.id));
    EXPECT_TRUE(http->complete());

    const auto requests = http->requests();
    ASSERT_EQ(requests.size(), 7U);
    expect_leased_write(requests[2], "51", budget_key, R"({"conn_free":1})");
    expect_renewal(requests[4], "51", "52", {});
    EXPECT_EQ(requests[5].at("ID"), "51");
    EXPECT_EQ(requests[6].at("ID"), "52");
}

TEST(EtcdServiceRegistryTest, PutLeasedFailureKeepsPreviousTrackedValue) {
    using Step = ScriptedEtcdHttpClient::Step;
    const std::string budget_key =
        "/realmmesh/budgets/service/gateway/gateway-01/budget";
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/lease/grant", R"({"ID":"61","TTL":"9"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/kv/txn", std::nullopt, "etcd down"},
        {"/v3/lease/grant", R"({"ID":"62","TTL":"9"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/lease/revoke", R"({})", {}},
        {"/v3/lease/revoke", R"({})", {}},
    });
    EtcdServiceRegistry registry(test_options(), http);

    const auto registration =
        registry.register_instance(gateway_instance(), std::chrono::seconds(9));
    ASSERT_EQ(registration.status, RegistryStatus::Success);
    ASSERT_TRUE(
        registry.put_leased(registration.id, budget_key, R"({"conn_free":98})"));
    EXPECT_FALSE(
        registry.put_leased(registration.id, budget_key, R"({"conn_free":50})"));
    EXPECT_TRUE(registry.refresh_registration(registration.id));
    EXPECT_TRUE(registry.unregister_instance(registration.id));
    EXPECT_TRUE(http->complete());

    const auto requests = http->requests();
    ASSERT_EQ(requests.size(), 8U);
    expect_leased_write(requests[2], "61", budget_key, R"({"conn_free":98})");
    expect_leased_write(requests[3], "61", budget_key, R"({"conn_free":50})");
    expect_renewal(requests[5], "61", "62", {{budget_key, R"({"conn_free":98})"}});
    EXPECT_EQ(requests[6].at("ID"), "61");
    EXPECT_EQ(requests[7].at("ID"), "62");
}

}
}
