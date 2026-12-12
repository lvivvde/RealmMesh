#include "realmmesh/game/common/friend_rpc.hpp"
#include "realmmesh/game/friend/friend_config.hpp"
#include "realmmesh/network/codec/length_field_codec.hpp"
#include "realmmesh/service_host/layered_config_lua.hpp"

#include <cmath>
#include <limits>
#include <sol/sol.hpp>
#include <stdexcept>

namespace realm::game::friends {
namespace {
std::uint32_t positive(
    const sol::object& value, std::uint32_t maximum, const char* name) {
    if (value.get_type() == sol::type::number) {
        const auto number = value.as<double>();
        if (number >= 1 && number <= maximum && number == std::trunc(number))
            return static_cast<std::uint32_t>(number);
    }
    throw std::invalid_argument(
        std::string("friend.") + name + " requires an integer in 1.." +
        std::to_string(maximum));
}

sol::table required_table(const sol::table& parent, const char* name) {
    const auto value = parent.raw_get<sol::object>(name);
    if (!value.is<sol::table>())
        throw std::invalid_argument(std::string(name) + " must be a table");
    return value.as<sol::table>();
}
}

FriendConfig load_friend_config(const service_host::LayeredConfig& config) {
    const auto section =
        required_table(service_host::lua_root(config), "friend");
    const auto scopes = required_table(section, "realm_ids");
    FriendConfig result;
    const auto count = [&](const char* name, std::uint32_t maximum,
                           std::size_t& setting) {
        const auto value = section.raw_get<sol::object>(name);
        if (value.valid()) setting = positive(value, maximum, name);
    };
    count("max_friends", common::friend_list_max, result.max_friends);
    count("max_requests", common::friend_list_max, result.max_requests);
    count("max_blocklist", common::friend_list_max, result.max_blocklist);
    count("requests_per_round", 64, result.requests_per_round);
    const auto duration = [&](const char* name, std::uint32_t maximum,
                              std::chrono::milliseconds& setting) {
        const auto value = section.raw_get<sol::object>(name);
        if (value.valid())
            setting = std::chrono::seconds{positive(value, maximum, name)};
    };
    duration("request_lifetime_seconds", 604800, result.request_lifetime);
    duration("idempotency_lifetime_seconds",
             std::numeric_limits<std::uint32_t>::max(),
             result.idempotency_lifetime);
    duration("future_tolerance_seconds", 30, result.future_tolerance);
    if (result.idempotency_lifetime < std::chrono::days{1})
        throw std::invalid_argument("friend must retain mutations for 24 hours");
    std::size_t enabled = 0;
    for (const auto& listener : config.edge().transports) {
        if (!listener.enabled) continue;
        ++enabled;
        constexpr auto min_output =
            common::friend_frame_max + network::LengthFieldCodec::header_size;
        if (listener.max_pending_output_bytes < min_output ||
            listener.max_pending_output_bytes > 1024 * 1024)
            throw std::invalid_argument(
                "friend_internal.max_pending_output_bytes requires " +
                std::to_string(min_output) + "..1048576 bytes");
        if (listener.name != "friend_internal" ||
            listener.protocol != network::TransportProtocol::TlsTcp ||
            !listener.tls || listener.tls->client_ca_file.empty() ||
            listener.tls->allowed_client_identities.empty() ||
            listener.tls->alpn != common::friend_alpn ||
            listener.max_sessions == 0 || listener.max_sessions > 64 ||
            listener.max_payload_size != common::friend_frame_max)
            throw std::invalid_argument(
                "friend requires bounded internal mTLS");
        for (const auto& identity : listener.tls->allowed_client_identities) {
            if (!identity.ends_with(".realm.service") || identity.starts_with('.') ||
                identity.find('*') != std::string::npos ||
                identity.find('\0') != std::string::npos)
                throw std::invalid_argument(
                    "friend requires an exact Realm service identity");
            result.realm_ids.emplace(
                identity,
                positive(
                    scopes.raw_get<sol::object>(identity),
                    std::numeric_limits<std::uint32_t>::max(), "realm_ids"));
        }
    }
    if (enabled != 1)
        throw std::invalid_argument("friend requires one TLS listener");
    return result;
}

}
