#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace realm::game::common {

using JsonValue = std::variant<std::string, std::int64_t, bool>;

using JsonObject = std::map<std::string, JsonValue>;

class JsonCodec final {
public:
static constexpr std::size_t default_max_input_size = 4 * 1024;

JsonCodec() = delete;

[[nodiscard]] static std::string encode(const JsonObject& object);

[[nodiscard]] static std::optional<JsonObject> decode(
    std::string_view input,
    std::size_t max_input_size = default_max_input_size);
};

[[nodiscard]] const std::string* json_string_member(
    const JsonObject& object, std::string_view key);
[[nodiscard]] const std::int64_t* json_int_member(
    const JsonObject& object, std::string_view key);

}
