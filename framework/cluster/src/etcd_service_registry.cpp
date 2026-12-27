#include "realmmesh/cluster/etcd_service_registry.hpp"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace realm::cluster {

bool is_valid_service_type(std::string_view type) noexcept {
    return !type.empty() &&
           std::ranges::all_of(type, [](unsigned char character) {
               return (character >= 'a' && character <= 'z') ||
                      (character >= '0' && character <= '9') ||
                      character == '_';
           });
}

namespace {

using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

std::string etcd_tls_file(const char* variable) {
    const char* file = std::getenv(variable);
    if (file == nullptr || *file == '\0') {
        throw std::invalid_argument(std::string{"HTTPS etcd requires "} + variable);
    }
    return file;
}

class EtcdHttpClient final : public IEtcdHttpClient {
public:
    EtcdHttpClient(std::string endpoint, std::chrono::milliseconds timeout)
        : endpoint_(std::move(endpoint)),
          timeout_(timeout) {
        if (endpoint_.starts_with("https://")) {
            ca_ = etcd_tls_file("REALMMESH_ETCD_CA_FILE");
            certificate_ = etcd_tls_file("REALMMESH_ETCD_CERTIFICATE_FILE");
            key_ = etcd_tls_file("REALMMESH_ETCD_PRIVATE_KEY_FILE");
        }
    }

    std::optional<std::string> post(
        std::string_view path,
        std::string_view json_body,
        std::string* error) override {
        auto client = acquire();
        if (!client) {
            if (error != nullptr) *error = "invalid etcd endpoint or TLS identity";
            return std::nullopt;
        }
        const auto response = client->Post(
            std::string(path), std::string(json_body), "application/json");
        if (!response) {
            if (error != nullptr) {
                *error = "etcd request failed: " +
                         httplib::to_string(response.error());
            }
            return std::nullopt;
        }
        if (response->status < 200 || response->status >= 300) {
            if (error != nullptr) {
                *error = "etcd returned HTTP " +
                         std::to_string(response->status) + ": " +
                         response->body;
            }
            return std::nullopt;
        }
        if (!ca_.empty()) {
            std::lock_guard lock{mutex_};
            if (idle_.size() < max_idle) idle_.push_back(std::move(client));
        }
        return response->body;
    }

private:
    std::unique_ptr<httplib::Client> acquire() {
        const bool require_tls = !ca_.empty();
        if (require_tls) {
            std::lock_guard lock{mutex_};
            if (!idle_.empty()) {
                auto client = std::move(idle_.back());
                idle_.pop_back();
                return client;
            }
        }
        auto client = std::make_unique<httplib::Client>(endpoint_, certificate_, key_);
        if (!client->is_valid() || (client->tls_context() != nullptr) != require_tls) return {};
        if (require_tls) {
            client->enable_system_ca(false);
            client->set_ca_cert_path(ca_);
            client->enable_server_certificate_verification(true);
            client->enable_server_hostname_verification(true);
            client->set_keep_alive(true);
            client->set_tcp_nodelay(true);
            client->set_default_headers({{"Expect", "100-continue"}});
        }
        client->set_connection_timeout(timeout_);
        client->set_read_timeout(timeout_);
        client->set_write_timeout(timeout_);
        return client;
    }

    static constexpr std::size_t max_idle = 4;
    std::mutex mutex_;
    std::vector<std::unique_ptr<httplib::Client>> idle_;
    std::string endpoint_;
    std::chrono::milliseconds timeout_;
    std::string ca_;
    std::string certificate_;
    std::string key_;
};


std::string base64_encode(std::string_view input) {
    static constexpr std::string_view alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string output;
    output.reserve(((input.size() + 2U) / 3U) * 4U);
    for (std::size_t offset = 0; offset < input.size(); offset += 3U) {
        const auto first = static_cast<unsigned char>(input[offset]);
        const auto second = offset + 1U < input.size()
                                ? static_cast<unsigned char>(input[offset + 1U])
                                : 0U;
        const auto third = offset + 2U < input.size()
                               ? static_cast<unsigned char>(input[offset + 2U])
                               : 0U;
        const std::uint32_t value = (static_cast<std::uint32_t>(first) << 16U) |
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

std::optional<std::string> base64_decode(std::string_view input) {
    auto decode = [](char character) -> int {
        if (character >= 'A' && character <= 'Z') return character - 'A';
        if (character >= 'a' && character <= 'z') return character - 'a' + 26;
        if (character >= '0' && character <= '9') return character - '0' + 52;
        if (character == '+') return 62;
        if (character == '/') return 63;
        return -1;
    };
    if (input.size() % 4U != 0U) return std::nullopt;
    std::string output;
    output.reserve((input.size() / 4U) * 3U);
    for (std::size_t offset = 0; offset < input.size(); offset += 4U) {
        const int first = decode(input[offset]);
        const int second = decode(input[offset + 1U]);
        const int third =
            input[offset + 2U] == '=' ? 0 : decode(input[offset + 2U]);
        const int fourth =
            input[offset + 3U] == '=' ? 0 : decode(input[offset + 3U]);
        if (first < 0 || second < 0 || third < 0 || fourth < 0) {
            return std::nullopt;
        }
        const auto value = (static_cast<std::uint32_t>(first) << 18U) |
                           (static_cast<std::uint32_t>(second) << 12U) |
                           (static_cast<std::uint32_t>(third) << 6U) |
                           static_cast<std::uint32_t>(fourth);
        output.push_back(static_cast<char>((value >> 16U) & 0xFFU));
        if (input[offset + 2U] != '=') {
            output.push_back(static_cast<char>((value >> 8U) & 0xFFU));
        }
        if (input[offset + 3U] != '=') {
            output.push_back(static_cast<char>(value & 0xFFU));
        }
    }
    return output;
}

Json encode_instance(const ServiceInstance& instance) {
    Json endpoints = Json::array();
    for (const auto& endpoint : instance.endpoints) {
        endpoints.push_back({
            {"name", endpoint.name},
            {"protocol", network::to_string(endpoint.protocol)},
            {"address", endpoint.address},
            {"port", endpoint.port},
        });
    }
    return {
        {"type", instance.type},
        {"instance_id", instance.instance_id},
        {"node_id", instance.node_id},
        {"zone", instance.zone},
        {"endpoints", std::move(endpoints)},
        {"weight", instance.weight},
        {"version", instance.version},
    };
}

std::optional<network::TransportProtocol> parse_protocol(
    std::string_view value) {
    if (value == "quic") return network::TransportProtocol::Quic;
    if (value == "tls_tcp") return network::TransportProtocol::TlsTcp;
    return std::nullopt;
}

std::optional<ServiceInstance> decode_instance(const Json& value) {
    try {
        auto type = value.at("type").get<std::string>();
        if (!is_valid_service_type(type)) return std::nullopt;
        ServiceInstance instance{
            .type = std::move(type),
            .instance_id = value.at("instance_id").get<std::string>(),
            .node_id = value.at("node_id").get<std::string>(),
            .zone = value.at("zone").get<std::string>(),
            .endpoints = {},
            .weight = value.value("weight", 100U),
            .version = value.value("version", std::string{}),
        };
        for (const auto& endpoint_value : value.at("endpoints")) {
            const auto protocol = parse_protocol(
                endpoint_value.at("protocol").get<std::string>());
            if (!protocol.has_value()) return std::nullopt;
            const auto& port = endpoint_value.at("port");
            if (!port.is_number_unsigned()) continue;
            const auto number = port.get<std::uint64_t>();
            if (!number || number > std::numeric_limits<std::uint16_t>::max()) continue;
            instance.endpoints.push_back({
                .name = endpoint_value.at("name").get<std::string>(),
                .protocol = *protocol,
                .address = endpoint_value.at("address").get<std::string>(),
                .port = static_cast<std::uint16_t>(number),
            });
        }
        if (instance.instance_id.empty() || instance.node_id.empty() ||
            instance.endpoints.empty()) {
            return std::nullopt;
        }
        return instance;
    } catch (const Json::exception&) {
        return std::nullopt;
    }
}

std::optional<std::int64_t> json_integer(const Json& value) {
    if (value.is_number_integer()) return value.get<std::int64_t>();
    if (!value.is_string()) return std::nullopt;
    const auto text = value.get<std::string>();
    std::int64_t result = 0;
    const auto [end, error] =
        std::from_chars(text.data(), text.data() + text.size(), result);
    if (error != std::errc{} || end != text.data() + text.size()) {
        return std::nullopt;
    }
    return result;
}

bool valid_revision(const Json& response) {
    return response.contains("header") && response.at("header").contains("revision") &&
           json_integer(response.at("header").at("revision")).value_or(0) > 0;
}

std::optional<std::int64_t> range_count(const Json& response) {
    if (!valid_revision(response) ||
        (response.contains("more") && response.at("more") != false))
        return std::nullopt;
    if (!response.contains("count")) return 0;
    const auto count = json_integer(response.at("count"));
    if (!count || *count < 0) return std::nullopt;
    return count;
}

bool valid_instance(const ServiceInstance& instance) {
    if (!is_valid_service_type(instance.type)) return false;
    if (instance.instance_id.empty() || instance.node_id.empty() ||
        instance.zone.empty() || instance.endpoints.empty()) {
        return false;
    }
    if (!std::ranges::all_of(instance.instance_id, [](unsigned char character) {
            return std::isalnum(character) != 0 || character == '-' ||
                   character == '_' || character == '.';
        })) {
        return false;
    }
    return std::ranges::all_of(
        instance.endpoints, [](const network::TransportEndpoint& endpoint) {
            return !endpoint.name.empty() && !endpoint.address.empty() &&
                   endpoint.port != 0;
        });
}

std::string prefix_range_end(std::string prefix) {
    for (auto iterator = prefix.rbegin(); iterator != prefix.rend();
         ++iterator) {
        const auto value = static_cast<unsigned char>(*iterator);
        if (value != 0xFFU) {
            *iterator = static_cast<char>(value + 1U);
            prefix.erase(iterator.base(), prefix.end());
            return prefix;
        }
    }
    return std::string(1, '\0');
}

}

class EtcdServiceRegistry::Impl final {
public:
    Impl(
        EtcdRegistryOptions options,
        std::shared_ptr<IEtcdHttpClient> http_client)
        : options_(std::move(options)),
          http_client_(std::move(http_client)) {
        while (options_.key_prefix.size() > 1U &&
               options_.key_prefix.back() == '/') {
            options_.key_prefix.pop_back();
        }
        if (options_.key_prefix.empty() || options_.key_prefix.front() != '/' ||
            options_.request_timeout <= std::chrono::milliseconds::zero() ||
            options_.watch_interval <= std::chrono::milliseconds::zero() ||
            http_client_ == nullptr) {
            throw std::invalid_argument("invalid etcd registry options");
        }
        if (options_.background_maintenance) {
            worker_ = std::jthread([this](std::stop_token stop) {
                run(stop);
            });
        }
    }

    ~Impl() {
        if (worker_.joinable()) {
            worker_.request_stop();
            wakeup_.notify_all();
            worker_.join();
        }
        std::vector<RegistrationId> registrations;
        {
            const std::scoped_lock lock(mutex_);
            registrations.reserve(registrations_.size());
            for (const auto& [id, registration] : registrations_) {
                static_cast<void>(registration);
                registrations.push_back(id);
            }
        }
        for (const auto id : registrations) {
            static_cast<void>(unregister_instance(id));
        }
    }

    RegistrationResult register_instance(
        const ServiceInstance& instance, std::chrono::seconds lease_ttl) {
        if (!valid_instance(instance) ||
            lease_ttl <= std::chrono::seconds::zero()) {
            return {RegistryStatus::InvalidArgument};
        }
        const auto lease = grant_lease(lease_ttl);
        if (!lease.has_value()) return {RegistryStatus::Unavailable};

        const auto key = instance_key(instance);
        const auto status = transact(
            key, std::nullopt,
            Json::array({leased_put(key, encode_instance(instance).dump(), *lease)}));
        if (status != RegistryStatus::Success) {
            static_cast<void>(revoke_lease(*lease));
            return {status};
        }

        const std::scoped_lock lock(mutex_);
        const auto id = next_registration_id_++;
        registrations_.emplace(
            id,
            Registration{
                instance,
                key,
                *lease,
                lease_ttl,
                Clock::now() + refresh_delay(lease_ttl),
                std::make_shared<LeasedKeys>(),
            });
        return {RegistryStatus::Success, id};
    }

    bool refresh_registration(RegistrationId registration_id) {
        Registration registration;
        {
            const std::scoped_lock lock(mutex_);
            const auto found = registrations_.find(registration_id);
            if (found == registrations_.end()) return false;
            registration = found->second;
        }

        const auto new_lease = grant_lease(registration.lease_ttl);
        if (!new_lease.has_value()) return false;
        const auto result = renew(registration_id, registration, *new_lease);
        if (result.retired) static_cast<void>(revoke_lease(*result.retired));
        return result.confirmed;
    }

    bool put_leased(
        RegistrationId registration_id,
        std::string_view key,
        std::string_view value) {
        const auto keys = leased_keys(registration_id);
        if (!keys) return false;
        const std::scoped_lock write(keys->mutex);
        if (!keys->owner_confirmed || key.empty()) return false;
        std::string owner;
        std::int64_t lease_id = 0;
        {
            const std::scoped_lock lock(mutex_);
            const auto found = registrations_.find(registration_id);
            if (found == registrations_.end()) return false;
            owner = found->second.key;
            lease_id = found->second.lease_id;
        }

        if (key == owner ||
            transact(owner, lease_id, Json::array({leased_put(key, value, lease_id)})) !=
                RegistryStatus::Success)
            return false;
        keys->values.insert_or_assign(std::string(key), std::string(value));
        return true;
    }

    bool unregister_instance(RegistrationId registration_id) {
        const auto keys = leased_keys(registration_id);
        if (!keys) return false;
        std::int64_t lease_id = 0;
        std::vector<std::int64_t> unconfirmed;
        {
            const std::scoped_lock write(keys->mutex);
            const std::scoped_lock lock(mutex_);
            const auto found = registrations_.find(registration_id);
            if (found == registrations_.end()) return false;
            lease_id = found->second.lease_id;
            unconfirmed = std::move(keys->unconfirmed);
            registrations_.erase(found);
        }
        bool cleared = true;
        for (const auto lease : unconfirmed)
            if (!revoke_lease(lease)) cleared = false;
        return revoke_lease(lease_id) && cleared;
    }

    std::optional<bool> registration_exists(
        const ServiceType& type, std::string_view instance_id) const {
        const auto prefix = type_prefix(type);
        Json request{
            {"key", base64_encode(prefix + std::string(instance_id))},
            {"count_only", true},
        };
        if (instance_id.empty())
            request["range_end"] = base64_encode(prefix_range_end(prefix));
        Json response;
        if (!call("/v3/kv/range", request, response)) return std::nullopt;
        const auto count = range_count(response);
        if (!count || response.contains("kvs")) {
            set_error("invalid etcd registration count response");
            return std::nullopt;
        }
        return *count != 0;
    }

    std::optional<std::vector<ServiceInstance>> try_discover(
        const ServiceType& type) const {
        const auto prefix = type_prefix(type);
        Json response;
        if (!call(
                "/v3/kv/range",
                {
                    {"key", base64_encode(prefix)},
                    {"range_end", base64_encode(prefix_range_end(prefix))},
                },
                response)) {
            return std::nullopt;
        }

        const auto count = range_count(response);
        const auto kvs = response.find("kvs");
        const auto size = kvs == response.end() ? 0U : kvs->size();
        if (!count || static_cast<std::size_t>(*count) != size ||
            (kvs != response.end() && !kvs->is_array())) {
            set_error("invalid or incomplete etcd range response");
            return std::nullopt;
        }
        std::vector<ServiceInstance> instances;
        if (size == 0) return instances;
        std::unordered_set<std::string> keys;
        try {
            for (const auto& key_value : *kvs) {
                const auto key =
                    base64_decode(key_value.at("key").get<std::string>());
                const auto decoded =
                    base64_decode(key_value.at("value").get<std::string>());
                if (!key || !key->starts_with(prefix) || !decoded ||
                    !keys.insert(*key).second) {
                    set_error("invalid etcd range entry");
                    return std::nullopt;
                }
                auto instance = decode_instance(Json::parse(*decoded));
                if (instance && instance->type == type &&
                    instance_key(*instance) == *key) {
                    instances.push_back(std::move(*instance));
                }
            }
        } catch (const Json::exception& exception) {
            set_error(
                "invalid etcd range response: " +
                std::string(exception.what()));
            return std::nullopt;
        }
        std::ranges::sort(instances, {}, &ServiceInstance::instance_id);
        return instances;
    }

    WatchId watch(const ServiceType& type, ServiceEventHandler handler) {
        if (!handler) return invalid_watch_id;
        const auto initial = try_discover(type);
        WatchId id = invalid_watch_id;
        {
            const std::scoped_lock lock(mutex_);
            id = next_watch_id_++;
            watches_.emplace(id, Watch{type, std::move(handler), {}});
        }
        publish(id, initial);
        wakeup_.notify_all();
        return id;
    }

    bool cancel_watch(WatchId watch_id) {
        const std::scoped_lock lock(mutex_);
        return watches_.erase(watch_id) == 1U;
    }
    bool watch_ready(WatchId id) const {
        const std::scoped_lock lock(mutex_);
        const auto found = watches_.find(id);
        return found != watches_.end() && found->second.published;
    }

    void poll_once() {
        std::vector<WatchId> watch_ids;
        {
            const std::scoped_lock lock(mutex_);
            watch_ids.reserve(watches_.size());
            for (const auto& [id, watch_value] : watches_) {
                static_cast<void>(watch_value);
                watch_ids.push_back(id);
            }
        }

        for (const auto id : watch_ids) {
            ServiceType type;
            {
                const std::scoped_lock lock(mutex_);
                const auto found = watches_.find(id);
                if (found == watches_.end() || found->second.refreshing)
                    continue;
                found->second.refreshing = true;
                type = found->second.type;
            }
            publish(id, try_discover(type));
        }
    }

    std::string last_error() const {
        const std::scoped_lock lock(error_mutex_);
        return last_error_;
    }

private:
    struct LeasedKeys {
        std::mutex mutex;
        std::map<std::string, std::string> values;
        std::vector<std::int64_t> unconfirmed;
        bool owner_confirmed{true};
    };

    struct Renewal {
        bool confirmed;
        std::optional<std::int64_t> retired;
    };

    struct Registration {
        ServiceInstance instance;
        std::string key;
        std::int64_t lease_id;
        std::chrono::seconds lease_ttl;
        Clock::time_point next_refresh;
        std::shared_ptr<LeasedKeys> leased_keys;
    };

    struct Watch {
        ServiceType type;
        ServiceEventHandler handler;
        std::map<std::string, ServiceInstance> instances;
        bool refreshing{true};
        bool published{false};
    };

    void publish(
        WatchId id,
        const std::optional<std::vector<ServiceInstance>>& discovered) {
        std::map<std::string, ServiceInstance> next;
        if (discovered) {
            for (const auto& instance : *discovered)
                next.emplace(instance.instance_id, instance);
        }

        ServiceEventHandler handler;
        std::vector<ServiceEvent> events;
        {
            const std::scoped_lock lock(mutex_);
            const auto found = watches_.find(id);
            if (found == watches_.end()) return;
            auto& watch = found->second;
            if (!discovered) {
                watch.refreshing = false;
                return;
            }
            if (watch.instances == next) {
                watch.published = true;
                watch.refreshing = false;
                return;
            }
            const auto changes = [&](const auto& from,
                                     const auto& to,
                                     ServiceEventKind kind) {
                for (const auto& [key, instance] : from) {
                    const auto other = to.find(key);
                    if (other == to.end() || other->second != instance)
                        events.push_back({kind, instance});
                }
            };
            changes(watch.instances, next, ServiceEventKind::Removed);
            changes(next, watch.instances, ServiceEventKind::Added);
            watch.instances = std::move(next);
            watch.published = false;
            handler = watch.handler;
        }
        for (const auto& event : events) handler(event);

        const std::scoped_lock lock(mutex_);
        const auto found = watches_.find(id);
        if (found == watches_.end()) return;
        found->second.published = true;
        found->second.refreshing = false;
    }

    static std::chrono::seconds refresh_delay(std::chrono::seconds ttl) {
        return std::max(std::chrono::seconds(1), ttl / 3);
    }

    std::string type_prefix(const ServiceType& type) const {
        return options_.key_prefix + "/" + type + "/";
    }

    std::string instance_key(const ServiceInstance& instance) const {
        return type_prefix(instance.type) + instance.instance_id;
    }

    bool call(
        std::string_view path, const Json& request, Json& response) const {
        std::string error;
        const auto body = http_client_->post(path, request.dump(), &error);
        if (!body.has_value()) {
            set_error(std::move(error));
            return false;
        }
        try {
            response = Json::parse(*body);
            if (!response.is_object() || response.contains("error")) {
                set_error("invalid etcd response");
                return false;
            }
            return true;
        } catch (const Json::exception& exception) {
            set_error(
                "invalid etcd JSON response: " + std::string(exception.what()));
            return false;
        }
    }

    std::shared_ptr<LeasedKeys> leased_keys(RegistrationId id) const {
        const std::scoped_lock lock(mutex_);
        const auto found = registrations_.find(id);
        return found == registrations_.end() ? nullptr : found->second.leased_keys;
    }

    static Json leased_put(
        std::string_view key, std::string_view value, std::int64_t lease) {
        return {{"requestPut",
                 {{"key", base64_encode(key)},
                  {"value", base64_encode(value)},
                  {"lease", std::to_string(lease)}}}};
    }

    RegistryStatus transact(
        std::string_view owner,
        std::optional<std::int64_t> previous,
        const Json& writes) const {
        Json condition = {{"key", base64_encode(owner)}, {"result", "EQUAL"}};
        if (previous) {
            condition["target"] = "LEASE";
            condition["lease"] = std::to_string(*previous);
        } else {
            condition["target"] = "VERSION";
            condition["version"] = "0";
        }
        Json response;
        if (!call("/v3/kv/txn",
                  {{"compare", Json::array({condition})}, {"success", writes}},
                  response))
            return RegistryStatus::Unavailable;
        const auto result = response.find("succeeded");
        if (result != response.end() && result->is_boolean())
            return result->get<bool>() ? RegistryStatus::Success
                                       : RegistryStatus::AlreadyExists;
        if (result == response.end() && valid_revision(response))
            return RegistryStatus::AlreadyExists;
        set_error("invalid etcd transaction response");
        return RegistryStatus::Unavailable;
    }

    std::optional<std::int64_t> current_lease(const Registration& registration) const {
        auto& candidates = registration.leased_keys->unconfirmed;
        auto previous = registration.lease_id;
        for (auto it = candidates.begin(); it != candidates.end();) {
            const auto state = transact(registration.key, *it, Json::array());
            if (state == RegistryStatus::Unavailable) return std::nullopt;
            if (state == RegistryStatus::Success) {
                previous = *it;
                ++it;
                continue;
            }
            const auto live = lease_exists(*it);
            if (!live) return std::nullopt;
            if (*live) ++it;
            else it = candidates.erase(it);
        }
        return previous;
    }

    Renewal renew(
        RegistrationId id, const Registration& registration, std::int64_t lease) {
        auto& keys = *registration.leased_keys;
        const std::scoped_lock write(keys.mutex);
        {
            const std::scoped_lock lock(mutex_);
            const auto found = registrations_.find(id);
            if (found == registrations_.end() ||
                found->second.lease_id != registration.lease_id)
                return {false, lease};
        }
        const auto previous = current_lease(registration);
        if (!previous) return {false, lease};
        const auto& owner = registration.key;
        auto writes = Json::array({leased_put(
            owner, encode_instance(registration.instance).dump(), lease)});
        for (const auto& [key, value] : keys.values)
            writes.push_back(leased_put(key, value, lease));
        auto status = transact(owner, previous, writes);
        if (status == RegistryStatus::AlreadyExists)
            status = transact(owner, std::nullopt, writes);
        if (status == RegistryStatus::AlreadyExists) return {false, lease};
        if (status == RegistryStatus::Unavailable &&
            transact(owner, lease, Json::array()) != RegistryStatus::Success) {
            keys.unconfirmed.push_back(lease);
            keys.owner_confirmed = false;
            return {false, std::nullopt};
        }
        std::erase_if(keys.unconfirmed, [this](auto candidate) {
            return revoke_lease(candidate);
        });
        const std::scoped_lock lock(mutex_);
        auto& live = registrations_.at(id);
        live.lease_id = lease;
        keys.owner_confirmed = true;
        live.next_refresh = Clock::now() + refresh_delay(live.lease_ttl);
        return {true, registration.lease_id};
    }

    std::optional<bool> lease_exists(std::int64_t id) const {
        Json response;
        if (!call("/v3/lease/timetolive", {{"ID", std::to_string(id)}}, response) ||
            !response.contains("ID") || json_integer(response.at("ID")) != id)
            return std::nullopt;
        if (!response.contains("TTL")) return true;
        const auto ttl = json_integer(response.at("TTL"));
        if (!ttl || *ttl < -1) return std::nullopt;
        return *ttl >= 0;
    }

    std::optional<std::int64_t> grant_lease(std::chrono::seconds ttl) const {
        Json response;
        if (!call(
                "/v3/lease/grant",
                {{"TTL", std::to_string(ttl.count())}},
                response)) {
            return std::nullopt;
        }
        const auto id = response.contains("ID")
                            ? json_integer(response.at("ID"))
                            : std::nullopt;
        if (!id.has_value() || *id == 0) {
            set_error("etcd lease grant response did not contain a valid ID");
            return std::nullopt;
        }
        return id;
    }

    bool revoke_lease(std::int64_t lease_id) const {
        Json response;
        return call(
            "/v3/lease/revoke", {{"ID", std::to_string(lease_id)}}, response);
    }

    void set_error(std::string error) const {
        const std::scoped_lock lock(error_mutex_);
        last_error_ = std::move(error);
    }

    void run(std::stop_token stop) {
        while (!stop.stop_requested()) {
            std::vector<RegistrationId> due;
            {
                const std::scoped_lock lock(mutex_);
                const auto now = Clock::now();
                for (const auto& [id, registration] : registrations_) {
                    if (registration.next_refresh <= now) due.push_back(id);
                }
            }
            for (const auto id : due) {
                if (stop.stop_requested()) break;
                static_cast<void>(refresh_registration(id));
            }
            if (!stop.stop_requested()) poll_once();

            std::unique_lock lock(wait_mutex_);
            wakeup_.wait_for(lock, options_.watch_interval, [&stop] {
                return stop.stop_requested();
            });
        }
    }

    EtcdRegistryOptions options_;
    std::shared_ptr<IEtcdHttpClient> http_client_;
    mutable std::mutex mutex_;
    RegistrationId next_registration_id_{1};
    WatchId next_watch_id_{1};
    std::unordered_map<RegistrationId, Registration> registrations_;
    std::unordered_map<WatchId, Watch> watches_;
    mutable std::mutex error_mutex_;
    mutable std::string last_error_;
    std::mutex wait_mutex_;
    std::condition_variable wakeup_;
    std::jthread worker_;
};

EtcdServiceRegistry::EtcdServiceRegistry(EtcdRegistryOptions options)
    : EtcdServiceRegistry(
          options,
          std::make_shared<EtcdHttpClient>(
              options.endpoint, options.request_timeout)) {}

EtcdServiceRegistry::EtcdServiceRegistry(
    EtcdRegistryOptions options, std::shared_ptr<IEtcdHttpClient> http_client)
    : impl_(
          std::make_unique<Impl>(std::move(options), std::move(http_client))) {}

EtcdServiceRegistry::~EtcdServiceRegistry() = default;

RegistrationResult EtcdServiceRegistry::register_instance(
    const ServiceInstance& instance, std::chrono::seconds lease_ttl) {
    return impl_->register_instance(instance, lease_ttl);
}

bool EtcdServiceRegistry::refresh_registration(RegistrationId registration_id) {
    return impl_->refresh_registration(registration_id);
}

bool EtcdServiceRegistry::put_leased(
    RegistrationId registration_id,
    std::string_view key,
    std::string_view value) {
    return impl_->put_leased(registration_id, key, value);
}

bool EtcdServiceRegistry::unregister_instance(RegistrationId registration_id) {
    return impl_->unregister_instance(registration_id);
}

std::vector<ServiceInstance> EtcdServiceRegistry::discover(
    const ServiceType& type) const {
    return try_discover(type).value_or(std::vector<ServiceInstance>{});
}

std::optional<std::vector<ServiceInstance>> EtcdServiceRegistry::try_discover(
    const ServiceType& type) const {
    return impl_->try_discover(type);
}

std::optional<bool> EtcdServiceRegistry::registration_exists(
    const ServiceType& type, std::string_view instance_id) const {
    return impl_->registration_exists(type, instance_id);
}

WatchId EtcdServiceRegistry::watch(
    const ServiceType& type, ServiceEventHandler handler) {
    return impl_->watch(type, std::move(handler));
}

bool EtcdServiceRegistry::cancel_watch(WatchId watch_id) {
    return impl_->cancel_watch(watch_id);
}
bool EtcdServiceRegistry::watch_ready(WatchId watch_id) const {
    return impl_->watch_ready(watch_id);
}

void EtcdServiceRegistry::poll_once() { impl_->poll_once(); }

std::string EtcdServiceRegistry::last_error() const {
    return impl_->last_error();
}

std::shared_ptr<IEtcdHttpClient> make_etcd_http_client(
    std::string endpoint, std::chrono::milliseconds timeout) {
    return std::make_shared<EtcdHttpClient>(std::move(endpoint), timeout);
}

}
