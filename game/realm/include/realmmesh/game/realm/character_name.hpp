#pragma once

#include "realmmesh/game/common/character_name_limits.hpp"

#include <string_view>

namespace realm::game::realm {

using common::max_character_name_code_points;

[[nodiscard]] bool is_valid_character_name(std::string_view name) noexcept;

}
