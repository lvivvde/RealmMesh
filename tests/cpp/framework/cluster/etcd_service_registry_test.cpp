#include "realmmesh/cluster/etcd_service_registry.hpp"
#include "realmmesh/cluster/service_resolver.hpp"
#include "realmmesh/test_support/registration_wait.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <deque>
#include <future>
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
        std::promise<void> replacing, resume, revoking, release;
        std::vector<std::string> revoked;
        int grants{};

        std::optional<std::string> post(
            std::string_view path, std::string_view body, std::string*) override {
            if (path == "/v3/kv/range") return gateway_snapshot();
            if (path == "/v3/lease/grant")
                return Json{{"ID", std::to_string(++grants)}}.dump();
            if (path == "/v3/kv/txn") {
                if (grants == 2) {
                    replacing.set_value();
                    EXPECT_EQ(resume.get_future().wait_for(3s), std::future_status::ready);
                }
                return R"({"succeeded":true})";
            }
            EXPECT_EQ(path, "/v3/lease/revoke");
            const auto id = Json::parse(body).at("ID").get<std::string>();
            revoked.push_back(id);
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
    ASSERT_EQ(http->replacing.get_future().wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(registry.unregister_instance(registration.id));
    http->resume.set_value();
    ASSERT_EQ(http->revoking.get_future().wait_for(3s), std::future_status::ready);
    auto read = std::async(std::launch::async, [&] { return resolver.endpoints(); });
    EXPECT_EQ(read.wait_for(250ms), std::future_status::ready);
    http->release.set_value();
    EXPECT_EQ(read.get(), before);
    EXPECT_FALSE(refresh.get());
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

TEST(EtcdServiceRegistryTest, PutLeasedWritesKeyUnderRegistrationLease) {
    using Step = ScriptedEtcdHttpClient::Step;
    const std::string budget_key =
        "/realmmesh/budgets/service/gateway/gateway-01/budget";
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/lease/grant", R"({"ID":"31","TTL":"9"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/kv/put", R"({})", {}},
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
    EXPECT_EQ(requests[2].at("key"), base64(budget_key));
    EXPECT_EQ(requests[2].at("value"), base64(R"({"conn_free":99})"));
    EXPECT_EQ(requests[2].at("lease"), "31");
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
        {"/v3/kv/put", R"({})", {}},
        {"/v3/lease/grant", R"({"ID":"42","TTL":"9"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/kv/put", R"({})", {}},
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
    ASSERT_EQ(requests.size(), 8U);
    const auto& instance = requests[4].at("success").at(0).at("requestPut");
    EXPECT_EQ(instance.at("key"), base64("/realmmesh/services/gateway/gateway-01"));
    EXPECT_EQ(instance.at("lease"), "42");
    EXPECT_EQ(requests[5].at("key"), base64(budget_key));
    EXPECT_EQ(requests[5].at("value"), base64(budget_value));
    EXPECT_EQ(requests[5].at("lease"), "42");
    EXPECT_EQ(requests[6].at("ID"), "41");
    EXPECT_EQ(requests[7].at("ID"), "42");
}

TEST(EtcdServiceRegistryTest, PutLeasedFailureOfNewKeyIsNotTracked) {
    using Step = ScriptedEtcdHttpClient::Step;
    const std::string budget_key =
        "/realmmesh/budgets/service/gateway/gateway-01/budget";
    auto http = std::make_shared<ScriptedEtcdHttpClient>(std::vector<Step>{
        {"/v3/lease/grant", R"({"ID":"51","TTL":"9"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/kv/put", std::nullopt, "etcd down"},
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
    const auto& writes = requests[4].at("success");
    ASSERT_EQ(writes.size(), 1U);
    EXPECT_EQ(writes.at(0).at("requestPut").at("key"),
              base64("/realmmesh/services/gateway/gateway-01"));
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
        {"/v3/kv/put", R"({})", {}},
        {"/v3/kv/put", std::nullopt, "etcd down"},
        {"/v3/lease/grant", R"({"ID":"62","TTL":"9"})", {}},
        {"/v3/kv/txn", R"({"succeeded":true})", {}},
        {"/v3/kv/put", R"({})", {}},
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
    ASSERT_EQ(requests.size(), 9U);
    EXPECT_EQ(requests[6].at("value"), base64(R"({"conn_free":98})"));
    EXPECT_EQ(requests[6].at("lease"), "62");
}

}
}
