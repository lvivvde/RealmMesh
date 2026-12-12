#include "realmmesh/game/common/friend_rpc.hpp"
#include "realmmesh/game/friend/friend_config.hpp"
#include "realmmesh/service_host/layered_config_lua.hpp"

#include <limits>
#include <sol/sol.hpp>
#include <stdexcept>

namespace realm::game::friends {
namespace {
std::uint32_t positive(const sol::object& value, std::uint32_t maximum) {
    if (!value.is<lua_Integer>() || value.as<lua_Integer>() < 1 ||
        value.as<lua_Integer>() > maximum)
        throw std::invalid_argument(
            "friend configuration integer out of range");
    return static_cast<std::uint32_t>(value.as<lua_Integer>());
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
    FriendConfig result{
        {},
        positive(
            section.raw_get<sol::object>("max_friends"),
            common::friend_list_max),
        positive(
            section.raw_get<sol::object>("max_requests"),
            common::friend_list_max)};
    std::size_t enabled = 0;
    for (const auto& listener : config.edge().transports) {
        if (!listener.enabled) continue;
        ++enabled;
        if (listener.protocol != network::TransportProtocol::TlsTcp ||
            !listener.tls || listener.tls->client_ca_file.empty() ||
            listener.tls->allowed_client_identities.empty() ||
            listener.tls->alpn != common::friend_alpn ||
            listener.max_sessions > 64 ||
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
                    std::numeric_limits<std::uint32_t>::max()));
        }
    }
    if (enabled != 1)
        throw std::invalid_argument("friend requires one TLS listener");
    return result;
}

}
