#pragma once

#include "adventure.hpp"
#include <nlohmann/json.hpp>

namespace adventure {

// 对外公开的位置列表不包含对话结果；互动仍以 Scene 的已确认位置为准。
inline nlohmann::json describe(const Catalog& catalog, std::uint64_t shard, int x, int y) {
    auto locations = nlohmann::json::array();
    for (const auto& scene : catalog.scenes) {
        locations.push_back({{"id", scene.id}, {"name", scene.name},
                             {"description", scene.description}});
    }
    auto inhabitants = nlohmann::json::array();
    auto letter_contacts = nlohmann::json::object();
    for (const auto& npc : catalog.npcs) {
        if (npc.id == "guide" || npc.id == "keeper") {
            letter_contacts[npc.id] = {{"sceneId", npc.scene_id}, {"name", npc.name}};
        }
        if (npc.scene_id == shard) {
            inhabitants.push_back({{"id", npc.id}, {"name", npc.name},
                                   {"role", npc.role}, {"action", npc.action_label},
                                   {"x", npc.x}, {"y", npc.y},
                                   {"nearby", nearby(npc, x, y)}});
        }
    }
    return {{"sceneId", shard}, {"scenes", std::move(locations)},
            {"npcs", std::move(inhabitants)}, {"letterContacts", std::move(letter_contacts)},
            {"interactionRadius", interaction_radius}};
}

}  // namespace adventure
