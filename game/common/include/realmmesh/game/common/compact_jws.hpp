#pragma once

#include "realmmesh/game/common/json.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace realm::game::common {

inline constexpr std::size_t ed25519_seed_size = 32;
using Ed25519Seed = std::array<std::byte, ed25519_seed_size>;

struct Ed25519PublicKey final {
    std::array<std::byte, ed25519_seed_size> bytes{};
    bool operator==(const Ed25519PublicKey&) const = default;
};

inline constexpr std::chrono::seconds jws_clock_leeway{60};

class CompactJws final {
public:
    explicit CompactJws(Ed25519Seed seed);

    [[nodiscard]] std::string encode(
        const JsonObject& header, const JsonObject& payload) const;

    [[nodiscard]] std::optional<JsonObject> decode(
        std::string_view token, std::string_view expected_kid) const;

    [[nodiscard]] const std::array<std::byte, 32>& public_key() const noexcept;

private:
    std::array<std::byte, 32> public_key_{};
    std::array<std::byte, 64> secret_key_{};
};

class CompactJwsVerifier final {
public:
    explicit CompactJwsVerifier(Ed25519PublicKey public_key);

    [[nodiscard]] std::optional<JsonObject> decode(
        std::string_view token, std::string_view expected_kid) const;

private:
    Ed25519PublicKey public_key_;
};

[[nodiscard]] std::optional<std::string> compact_jws_key_id(
    std::string_view token);

[[nodiscard]] Ed25519PublicKey ed25519_public_key_from_seed(
    const Ed25519Seed& seed);

[[nodiscard]] Ed25519PublicKey parse_ed25519_public_key_hex(
    std::string_view value);

[[nodiscard]] Ed25519Seed parse_identity_seed_hex(std::string_view value);

[[nodiscard]] Ed25519Seed seed_from_environment(const char* name);

}
