#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace realm::network::client {

[[nodiscard]] std::optional<std::string> extract_json_string_field(
    std::string_view body,
    std::string_view name);

[[nodiscard]] std::optional<std::int64_t> extract_json_int_field(
    std::string_view body,
    std::string_view name);

}
