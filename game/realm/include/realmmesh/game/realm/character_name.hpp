#pragma once

#include <cstddef>
#include <string_view>

namespace realm::game::realm {

inline constexpr std::size_t max_character_name_code_points = 16;

[[nodiscard]] bool is_valid_character_name(std::string_view name) noexcept;

}
