#pragma once

#include "realmmesh/game/common/compact_jws.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace realm::game::common {

struct IdentityClaims {
    std::string issuer;
    std::uint64_t account_id;
    std::string jti;
    std::chrono::system_clock::time_point issued_at;
    std::chrono::system_clock::time_point expires_at;
};

class IdentityTokenCodec final {
public:
    IdentityTokenCodec(Ed25519Seed seed, std::string kid);

    [[nodiscard]] std::string issue(const IdentityClaims& claims) const;

    [[nodiscard]] std::optional<IdentityClaims> validate(
        std::string_view token,
        std::string_view expected_issuer,
        std::chrono::system_clock::time_point now) const;

    [[nodiscard]] std::string jwks() const;

private:
    CompactJws jws_;
    std::string kid_;
};

class IdentityReplayGuard final {
public:
    [[nodiscard]] bool consume(
        const IdentityClaims& claims,
        std::chrono::system_clock::time_point now =
            std::chrono::system_clock::now());

private:
    std::unordered_map<std::string, std::chrono::system_clock::time_point>
        consumed_;
};


}
