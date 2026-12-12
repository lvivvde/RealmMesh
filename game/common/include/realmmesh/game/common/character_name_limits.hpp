#pragma once

#include <cstddef>

namespace realm::game::common {
inline constexpr std::size_t max_character_name_code_points = 16;
inline constexpr std::size_t max_character_name_bytes =
    4 * max_character_name_code_points;
}
