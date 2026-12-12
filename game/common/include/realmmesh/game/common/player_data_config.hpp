#pragma once

#include "realmmesh/game/common/player_data_store.hpp"

#include <filesystem>
#include <string_view>

namespace realm::game::common {

[[nodiscard]] CredentialHashCost parse_credential_hash_cost(
    std::string_view value);

void resolve_player_data_paths(
    PlayerDataConfig& config, const std::filesystem::path& config_root);

}
