#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace adventure {

struct Scene {
    std::uint64_t id;
    std::string name;
    std::string description;
};

enum class NpcAction { talk, train, travel };

struct Npc {
    std::string id;
    std::uint64_t scene_id;
    int x;
    int y;
    std::string name;
    std::string role;
    std::string action_label;
    NpcAction action;
    std::string dialogue;
    std::uint64_t destination;
};

inline constexpr int interaction_radius = 2;

bool nearby(const Npc& npc, int x, int y);

struct Catalog {
    std::vector<Scene> scenes;
    std::vector<Npc> npcs;

    void require_destination(std::uint64_t source, std::uint64_t target) const;
    const Npc& interact(std::uint64_t shard, int x, int y, std::string_view npc_id) const;
};

Catalog load_catalog(const std::filesystem::path& path);

}  // namespace adventure
