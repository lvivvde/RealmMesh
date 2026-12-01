#include "adventure.hpp"

#include <fstream>
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>

namespace adventure {
namespace {
using Json = nlohmann::json;

const Json& array_field(const Json& object, const char* key) {
    const auto& value = object.at(key);
    if (!value.is_array()) throw std::runtime_error(std::string{key} + " 必须是数组");
    return value;
}

std::string text_field(const Json& object, const char* key) {
    auto value = object.at(key).get<std::string>();
    if (value.find_first_not_of(" \t\r\n") == std::string::npos)
        throw std::runtime_error(std::string{key} + " 不可为空");
    return value;
}

int integer_field(const Json& object, const char* key, unsigned low, unsigned high) {
    const auto& value = object.at(key);
    if (!value.is_number_unsigned() || value.get<std::uint64_t>() < low ||
        value.get<std::uint64_t>() > high)
        throw std::runtime_error(std::string{key} + " 必须是范围内的正整数或零");
    return value.get<int>();
}

// 与启动器配置的两个原生分片保持一致。
std::uint64_t shard_id(const Json& object, const char* key) {
    return static_cast<std::uint64_t>(integer_field(object, key, 1, 2));
}

NpcAction npc_action(const Json& object) {
    const auto action = text_field(object, "action");
    if (action == "talk") return NpcAction::talk;
    if (action == "train") return NpcAction::train;
    if (action == "travel") return NpcAction::travel;
    throw std::runtime_error("未知的 NPC 动作 " + action);
}

Npc parse_npc(const Json& row) {
    Npc npc{
        .id = text_field(row, "id"),
        .scene_id = shard_id(row, "sceneId"),
        .x = integer_field(row, "x", 0, 10000),
        .y = integer_field(row, "y", 0, 10000),
        .name = text_field(row, "name"),
        .role = text_field(row, "role"),
        .action_label = text_field(row, "label"),
        .action = npc_action(row),
        .dialogue = text_field(row, "dialogue"),
        .destination = 0,
    };
    constexpr std::string_view id_characters = "abcdefghijklmnopqrstuvwxyz0123456789_-";
    if (npc.id.size() > 64 || npc.id.find_first_not_of(id_characters) != std::string::npos)
        throw std::runtime_error("NPC 编号限 1–64 位小写字母、数字、下划线和短横线");
    if (npc.action == NpcAction::travel) {
        npc.destination = shard_id(row, "target");
        if (npc.destination == npc.scene_id)
            throw std::runtime_error(npc.id + " 的转场目的地与出发地相同");
    } else if (row.contains("target")) {
        throw std::runtime_error(npc.id + " 只有 travel 动作可设置 target");
    }
    return npc;
}
}  // namespace

Catalog load_catalog(const std::filesystem::path& path) {
    try {
        std::ifstream stream(path);
        if (!stream) throw std::runtime_error("无法读取文件");
        const auto contents = Json::parse(stream);
        Catalog catalog;
        std::set<std::uint64_t> scene_ids;
        for (const auto& row : array_field(contents, "scenes")) {
            auto id = shard_id(row, "id");
            if (!scene_ids.insert(id).second) throw std::runtime_error("场景编号重复");
            catalog.scenes.push_back({id, text_field(row, "name"), text_field(row, "description")});
        }
        if (scene_ids.size() != 2) throw std::runtime_error("需要配置编号 1、2 的两个场景");

        std::set<std::string> npc_ids;
        for (const auto& row : array_field(contents, "npcs")) {
            auto npc = parse_npc(row);
            if (!npc_ids.insert(npc.id).second)
                throw std::runtime_error("NPC 编号重复：" + npc.id);
            catalog.npcs.push_back(std::move(npc));
        }
        return catalog;
    } catch (const std::exception& error) {
        throw std::runtime_error("场景配置 " + path.string() + "：" + error.what());
    }
}

}  // namespace adventure
