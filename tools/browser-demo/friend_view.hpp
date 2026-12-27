#pragma once

#include "realmmesh/game/common/friend_protocol.hpp"

#include <nlohmann/json.hpp>

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace browser_demo {

namespace wire = realm::game::common::friend_wire;

inline wire::FriendCommand friend_command(const nlohmann::json& request) {
    if (!request.is_object() || !request.contains("op") || request["op"] != "friend" ||
        !request.contains("action") || !request["action"].is_string()) {
        throw std::invalid_argument("好友操作格式无效");
    }
    const auto& action = request.at("action");
    wire::FriendCommand command;
    if (action == "list") command.set_operation(wire::LIST_FRIENDS);
    else if (action == "requests") command.set_operation(wire::LIST_REQUESTS);
    else if (action == "blocklist") command.set_operation(wire::LIST_BLOCKLIST);
    if (command.operation() != wire::OPERATION_UNSPECIFIED) {
        if (request.size() != 2) throw std::invalid_argument("只能查询自己的名单");
        return command;
    }
    if (action == "apply") command.set_operation(wire::APPLY);
    else if (action == "accept") command.set_operation(wire::ACCEPT);
    else if (action == "reject") command.set_operation(wire::REJECT);
    else if (action == "remove") command.set_operation(wire::REMOVE);
    else if (action == "block") command.set_operation(wire::BLOCK);
    else if (action == "unblock") command.set_operation(wire::UNBLOCK);
    else throw std::invalid_argument("不支持该好友操作");

    if (request.size() != 6 || !request.contains("realmId") || !request.contains("targetId") ||
        !request.contains("mutationId") || !request.contains("issuedAtMs")) {
        throw std::invalid_argument("请提供目标角色和原始操作编号、时间");
    }
    const auto& realm = request.at("realmId");
    const auto& time = request.at("issuedAtMs");
    if (!realm.is_number_integer() || realm <= 0 || realm > std::numeric_limits<std::uint32_t>::max() ||
        !time.is_number_integer() || time <= 0 || time > 9007199254740991LL ||
        !request.at("targetId").is_string() || !request.at("mutationId").is_string()) {
        throw std::invalid_argument("请核对 Realm、角色编号和操作时间");
    }
    const auto& id = request.at("targetId").get_ref<const std::string&>();
    std::uint64_t target{};
    const auto* end = id.data() + id.size();
    const auto [next, error] = std::from_chars(id.data(), end, target);
    if (error != std::errc{} || next != end || target == 0) {
        throw std::invalid_argument("角色编号必须为非零正整数");
    }
    const auto& key = request.at("mutationId").get_ref<const std::string&>();
    if (key.size() != 32 || key.find_first_not_of("0123456789abcdef") != std::string::npos) {
        throw std::invalid_argument("好友操作编号无效");
    }
    std::string bytes(16, '\0');
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        const auto* digits = key.data() + i * 2;
        unsigned int byte{};
        std::from_chars(digits, digits + 2, byte, 16);
        bytes[i] = static_cast<char>(byte);
    }
    command.mutable_target()->set_realm_id(realm.get<std::uint32_t>());
    command.mutable_target()->set_character_id(target);
    command.set_mutation_id(std::move(bytes));
    command.set_issued_at_ms(time.get<std::int64_t>());
    return command;
}

inline nlohmann::json friend_view(
    const nlohmann::json& request, const wire::FriendCommandResult& result) {
    auto entries = nlohmann::json::array();
    for (const auto& entry : result.entries()) {
        nlohmann::json item{{"realmId", entry.character().realm_id()},
                            {"id", std::to_string(entry.character().character_id())},
                            {"name", entry.name()}, {"sinceMs", entry.since_ms()},
                            {"expiresAtMs", entry.expires_at_ms()}};
        if (request.at("action") == "list") item["presence"] = wire::Presence_Name(entry.presence());
        entries.push_back(std::move(item));
    }
    nlohmann::json view{{"action", request.at("action")}, {"status", wire::Status_Name(result.status())},
                        {"outcomeUnknown", result.outcome_unknown()}, {"entries", std::move(entries)}};
    if (request.contains("mutationId")) {
        view["mutationConfirmed"] = realm::game::common::friend_mutation_confirmed(result.status());
    }
    return view;
}

inline nlohmann::json friend_notice(std::uint64_t owner, const wire::FriendNotice& notice) {
    return {{"friendNotice", {{"ownerId", std::to_string(owner)},
                              {"pendingCount", notice.pending_count()},
                              {"requestsChanged", notice.requests_changed()},
                              {"friendsChanged", notice.friends_changed()}}}};
}

}
