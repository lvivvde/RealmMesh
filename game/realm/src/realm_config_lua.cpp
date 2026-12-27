#include "realmmesh/game/realm/realm_config_lua.hpp"

#include "realmmesh/game/common/player_data_config_lua.hpp"

#include <sol/sol.hpp>

#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace realm::game::realm {
namespace {

[[nodiscard]] std::size_t optional_positive(
    const sol::table& table, std::string_view field, std::size_t fallback) {
    const sol::object value = table.raw_get<sol::object>(std::string(field));
    if (value == sol::lua_nil) return fallback;
    if (!value.is<lua_Integer>() || value.as<lua_Integer>() <= 0) {
        throw std::invalid_argument(
            "realm field " + std::string(field) + " must be a positive integer");
    }
    return static_cast<std::size_t>(value.as<lua_Integer>());
}

[[nodiscard]] std::optional<lua_Integer> strict_integer(const sol::object& value) {
    auto* lua = value.lua_state();
    value.push();
    const bool integer = lua_isinteger(lua, -1);
    const auto number = lua_tointeger(lua, -1);
    lua_pop(lua, 1);
    if (!integer) return std::nullopt;
    return number;
}

[[nodiscard]] std::chrono::milliseconds data_budget(
    const sol::table& table, const char* field, const char* legacy,
    std::chrono::milliseconds fallback) {
    auto value = table.raw_get<sol::object>(field);
    const auto old = table.raw_get<sol::object>(legacy);
    if (old != sol::lua_nil) {
        if (value != sol::lua_nil)
            throw std::invalid_argument(std::string("realm cannot set both ") + field + " and " + legacy);
        value = old;
    }
    if (value == sol::lua_nil) return fallback;
    const auto amount = strict_integer(value);
    if (!amount || *amount < 1 || *amount > 60000)
        throw std::invalid_argument(std::string("realm.") + field + " must be in 1..60000");
    return std::chrono::milliseconds{*amount};
}

[[nodiscard]] std::optional<sol::table> feature_options(
    const sol::table& realm, const char* feature, bool& enabled) {
    const auto section = realm.raw_get<sol::object>(feature);
    if (section == sol::lua_nil) return std::nullopt;
    const auto path = std::string{"realm."} + feature;
    if (!section.is<sol::table>()) throw std::invalid_argument(path + " must be a table");
    const auto options = section.as<sol::table>();
    const auto flag = options.raw_get<sol::object>("enabled");
    if (flag != sol::lua_nil) {
        if (flag.get_type() != sol::type::boolean)
            throw std::invalid_argument(path + ".enabled must be boolean");
        enabled = flag.as<bool>();
    }
    return options;
}

void require_service_credentials(
    const sol::table& options, const char* service, auto& client) {
    const auto path = [&](const char* field) {
        const auto direct = options.get_or(field, std::string{});
        if (!direct.empty()) return direct;
        const auto env = options.get_or(std::string(field) + "_environment", std::string{});
        const char* value = env.empty() ? nullptr : std::getenv(env.c_str());
        if (!value || !*value)
            throw std::invalid_argument(std::string("missing realm.") + service + "." + field);
        return std::string(value);
    };
    client.ca_file = path("ca_file");
    client.certificate_file = path("certificate_file");
    client.private_key_file = path("private_key_file");
}

[[nodiscard]] common::SceneLocation npc_location(
    const sol::table& options, const char* feature, const char* npc, common::SceneLocation fallback) {
    const auto value = options.raw_get<sol::object>(npc);
    if (value == sol::lua_nil) return fallback;
    const auto path = std::string{"realm."} + feature + "." + npc;
    if (!value.is<sol::table>()) throw std::invalid_argument(path + " must be a table");
    const auto fields = value.as<sol::table>();
    const auto integer = [&](const char* field, lua_Integer low, lua_Integer high) {
        const auto number = strict_integer(fields.raw_get<sol::object>(field));
        if (!number || *number < low || *number > high)
            throw std::invalid_argument(path + "." + field + " must be an integer in range");
        return *number;
    };
    return {
        static_cast<std::uint64_t>(integer("shard_id", 1, common::scene_counter_max)),
        static_cast<std::int32_t>(integer("x", 0, common::scene_coordinate_max)),
        static_cast<std::int32_t>(integer("y", 0, common::scene_coordinate_max))};
}

}

RealmConfig parse_realm_config(const sol::table& root) {
    const sol::object section = root.raw_get<sol::object>("realm");
    if (!section.is<sol::table>()) {
        throw std::invalid_argument(
            "realm configuration requires a realm table");
    }
    const sol::table table = section.as<sol::table>();
    const sol::object rule = table.raw_get<sol::object>("training_rule_file");
    if (!rule.is<std::string>() || rule.as<std::string>().empty()) {
        throw std::invalid_argument(
            "realm.training_rule_file must be a non-empty string");
    }

    RealmConfig config;
    config.training_rule_file = rule.as<std::string>();
    config.data_request_timeout = data_budget(
        table, "data_request_timeout_ms", "create_timeout_ms", config.data_request_timeout);
    config.data_cleanup_reserve = data_budget(
        table, "data_cleanup_reserve_ms", "create_cleanup_reserve_ms", config.data_cleanup_reserve);
    if (config.data_cleanup_reserve >= config.data_request_timeout)
        throw std::invalid_argument("Realm data cleanup reserve must be below its request timeout");
    config.data_workers =
        optional_positive(table, "data_workers", config.data_workers);
    config.data_capacity =
        optional_positive(table, "data_capacity", config.data_capacity);
    config.max_pending_per_session = optional_positive(
        table, "max_pending_per_session", config.max_pending_per_session);
    config.retry_after = std::chrono::seconds{static_cast<std::int64_t>(
        optional_positive(
            table,
            "retry_after_seconds",
            static_cast<std::size_t>(config.retry_after.count())))};
    config.max_events_per_frame = optional_positive(
        root, "max_events_per_frame", config.max_events_per_frame);
    if (const auto letter = feature_options(table, "expedition_letter", config.expedition_letter_enabled)) {
        config.expedition_letter_guide = npc_location(
            *letter, "expedition_letter", "guide", config.expedition_letter_guide);
        config.expedition_letter_keeper = npc_location(
            *letter, "expedition_letter", "keeper", config.expedition_letter_keeper);
    }
    if (const auto supply = feature_options(table, "camp_supply", config.camp_supply_enabled)) {
        config.camp_supply_trainer = npc_location(
            *supply, "camp_supply", "trainer", config.camp_supply_trainer);
    }
    auto& friends = config.friends;
    if (const auto options = feature_options(table, "friends", friends.enabled);
        options && friends.enabled) {
        require_service_credentials(*options, "friends", friends);
        const auto identities = options->raw_get<sol::object>("server_identities");
        if (!identities.is<sol::table>())
            throw std::invalid_argument("realm.friends.server_identities must be a table");
        for (const auto& [key, value] : identities.as<sol::table>()) {
            if (key.get_type() != sol::type::string || value.get_type() != sol::type::string)
                throw std::invalid_argument("realm.friends requires instance and DNS names");
            const auto instance = key.as<std::string>();
            const auto identity = value.as<std::string>();
            if (instance.empty() || instance.find('\0') != std::string::npos ||
                !identity.ends_with(".friend.service") || identity.starts_with('.') ||
                identity.find('*') != std::string::npos || identity.find('\0') != std::string::npos)
                throw std::invalid_argument("invalid realm.friends server identity");
            friends.server_identities.emplace(instance, identity);
        }
        if (friends.server_identities.empty())
            throw std::invalid_argument("realm.friends requires at least one server identity");
    }
    const sol::object scene = table.raw_get<sol::object>("scene");
    if (scene != sol::lua_nil) {
        if (!scene.is<sol::table>())
            throw std::invalid_argument("realm.scene must be table");
        const auto options = scene.as<sol::table>();
        config.scene.enabled = options.get_or("enabled", false);
        const auto dynamic = options.raw_get<sol::object>("dynamic");
        if (dynamic != sol::lua_nil && !dynamic.is<bool>())
            throw std::invalid_argument("realm.scene.dynamic must be boolean");
        config.scene.dynamic = options.get_or("dynamic", false);
        if (config.scene.enabled) {
            const auto text = [&](const char* field, std::string fallback) {
                const auto value = options.get_or(field, std::move(fallback));
                if (value.empty())
                    throw std::invalid_argument("empty Realm Scene option");
                return value;
            };
            config.scene.host = text("host", config.scene.host);
            const auto port =
                optional_positive(options, "port", config.scene.port);
            if (port > 65535) throw std::invalid_argument("invalid Scene port");
            config.scene.port = static_cast<std::uint16_t>(port);
            config.scene.instance_id =
                text("instance_id", config.scene.instance_id);
            config.scene.server_identity =
                text("server_identity", config.scene.server_identity);
            require_service_credentials(options, "scene", config.scene);
            const auto targets = options.raw_get<sol::object>("targets");
            if (targets != sol::lua_nil) {
                if (!targets.is<sol::table>())
                    throw std::invalid_argument("scene.targets must be array");
                const auto list = targets.as<sol::table>();
                std::size_t count = 0;
                for (const auto& item : list) {
                    if (++count > 1 || !item.first.is<lua_Integer>() ||
                        item.first.as<lua_Integer>() != 1 ||
                        !item.second.is<sol::table>())
                        throw std::invalid_argument(
                            "S3 permits only one additional Scene target");
                    const auto target = item.second.as<sol::table>();
                    RealmConfig::SceneTarget value;
                    value.shard_id = optional_positive(target, "shard_id", 2);
                    const auto target_port =
                        optional_positive(target, "port", value.port);
                    if (value.shard_id != 2 || target_port > 65535)
                        throw std::invalid_argument(
                            "invalid Scene target shard/port");
                    value.port = static_cast<std::uint16_t>(target_port);
                    value.host = target.get_or("host", value.host);
                    value.instance_id =
                        target.get_or("instance_id", value.instance_id);
                    value.server_identity =
                        target.get_or("server_identity", value.server_identity);
                    const auto coordinate = [&](const char* field) {
                        const auto x = target.raw_get<sol::object>(field);
                        if (x == sol::lua_nil) return std::int32_t{0};
                        if (!x.is<lua_Integer>() || x.as<lua_Integer>() < 0 ||
                            x.as<lua_Integer>() > 10000)
                            throw std::invalid_argument(
                                "invalid Scene entry coordinate");
                        return static_cast<std::int32_t>(x.as<lua_Integer>());
                    };
                    value.entry_x = coordinate("entry_x");
                    value.entry_y = coordinate("entry_y");
                    if (value.host.empty() || value.instance_id.empty() ||
                        value.server_identity.empty() ||
                        value.instance_id == config.scene.instance_id)
                        throw std::invalid_argument(
                            "Scene target requires independent identity");
                    config.scene.targets.push_back(std::move(value));
                }
            }
        }
    }
    const auto chat = table.raw_get<sol::object>("chat");
    if (chat != sol::lua_nil) {
        if (!chat.is<sol::table>())
            throw std::invalid_argument("realm.chat must be table");
        const auto options = chat.as<sol::table>();
        const auto enabled = options.raw_get<sol::object>("enabled");
        if (enabled != sol::lua_nil && !enabled.is<bool>())
            throw std::invalid_argument("realm.chat.enabled must be boolean");
        config.chat.enabled = options.get_or("enabled", false);
        if (config.chat.enabled) {
            const auto path = [&](const char* field) {
                const auto direct = options.get_or(field, std::string{});
                if (!direct.empty()) return direct;
                const auto env = options.get_or(
                    std::string(field) + "_environment", std::string{});
                const char* value =
                    env.empty() ? nullptr : std::getenv(env.c_str());
                // 缺少认证材料只使 Chat 不可用，不能阻塞 Realm 启动。
                return value ? std::string(value) : std::string{};
            };
            config.chat.ca_file = path("ca_file");
            config.chat.certificate_file = path("certificate_file");
            config.chat.private_key_file = path("private_key_file");
            const auto targets = options.raw_get<sol::object>("targets");
            if (!targets.is<sol::table>())
                throw std::invalid_argument("chat.targets must be array");
            const auto list = targets.as<sol::table>();
            for (std::size_t i = 1; i <= list.size(); ++i) {
                const auto item = list.raw_get<sol::object>(i);
                if (!item.is<sol::table>())
                    throw std::invalid_argument("invalid Chat target");
                const auto t = item.as<sol::table>();
                RealmConfig::ChatTarget value;
                value.instance_id = t.get_or("instance_id", value.instance_id);
                value.server_identity =
                    t.get_or("server_identity", value.server_identity);
                value.host = t.get_or("host", value.host);
                const auto port = optional_positive(t, "port", value.port);
                if (port > 65535)
                    throw std::invalid_argument("invalid Chat port");
                value.port = static_cast<std::uint16_t>(port);
                const auto channels = t.raw_get<sol::object>("channels");
                if (!channels.is<sol::table>())
                    throw std::invalid_argument("Chat channels must be array");
                value.channels.clear();
                const auto c = channels.as<sol::table>();
                for (const auto& entry : c) {
                    if (!entry.first.is<lua_Integer>() ||
                        entry.first.as<lua_Integer>() < 1 ||
                        static_cast<std::size_t>(
                            entry.first.as<lua_Integer>()) > c.size() ||
                        !entry.second.is<lua_Integer>() ||
                        entry.second.as<lua_Integer>() < 0 ||
                        entry.second.as<lua_Integer>() > 2)
                        throw std::invalid_argument("invalid Chat channel");
                    value.channels.push_back(static_cast<std::uint64_t>(
                        entry.second.as<lua_Integer>()));
                }
                config.chat.targets.push_back(std::move(value));
            }
            std::size_t count = 0;
            for (const auto& item : list) {
                ++count;
                if (!item.first.is<lua_Integer>() ||
                    item.first.as<lua_Integer>() < 1 ||
                    static_cast<std::size_t>(item.first.as<lua_Integer>()) >
                        list.size())
                    throw std::invalid_argument(
                        "chat.targets must be dense array");
            }
            if (count != config.chat.targets.size())
                throw std::invalid_argument("invalid Chat targets");
        }
    }
    config.player_data = common::parse_player_data_config(root);
    return config;
}

}
