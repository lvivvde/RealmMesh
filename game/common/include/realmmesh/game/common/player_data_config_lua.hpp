#pragma once

#include "realmmesh/game/common/player_data_config.hpp"

#include <sol/forward.hpp>

namespace realm::game::common {

[[nodiscard]] PlayerDataConfig parse_player_data_config(const sol::table& root);

}
