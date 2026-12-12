#include "adventure.hpp"

#include <algorithm>
#include <cstdlib>
#include <stdexcept>

namespace adventure {

bool nearby(const Npc& npc, int x, int y) {
    const auto dx = std::int64_t{x} - npc.x;
    const auto dy = std::int64_t{y} - npc.y;
    return std::abs(dx) + std::abs(dy) <= interaction_radius;
}

void Catalog::require_destination(std::uint64_t source, std::uint64_t target) const {
    if (source == target) throw std::runtime_error("你已在这个场景中");
    if (std::ranges::find(scenes, target, &Scene::id) == scenes.end())
        throw std::runtime_error("未知的目标场景");
}

const Npc& Catalog::interact(std::uint64_t shard, int x, int y, std::string_view npc_id) const {
    const auto npc = std::ranges::find(npcs, npc_id, &Npc::id);
    if (npc == npcs.end() || npc->scene_id != shard)
        throw std::runtime_error("当前场景没有这位 NPC");
    if (!nearby(*npc, x, y))
        throw std::runtime_error("再靠近一点才能与这位 NPC 互动");
    return *npc;
}

}  // namespace adventure
