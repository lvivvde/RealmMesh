#pragma once


#include "realmmesh/game/common/compact_jws.hpp"
#include "realmmesh/game/common/json.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace realm::test_support {

inline constexpr std::string_view legacy_queue_number_issuer =
    "realmmesh/queue";

struct LegacyQueueNumberClaims {
    std::uint64_t number;
    bool admitted;
    std::chrono::system_clock::time_point issued_at;
    std::chrono::system_clock::time_point expires_at;
};

class LegacyQueueNumberCodec final {
public:
    LegacyQueueNumberCodec(
        realm::game::common::Ed25519Seed seed,
        std::string kid)
        : jws_(seed),
          kid_(std::move(kid)) {}

    [[nodiscard]] std::string issue(const LegacyQueueNumberClaims& claims) const {
        const realm::game::common::JsonObject header{
            {"alg", std::string{"EdDSA"}},
            {"typ", std::string{"JWT"}},
            {"kid", kid_},
        };
        const auto issued_at = std::chrono::duration_cast<std::chrono::seconds>(
                                   claims.issued_at.time_since_epoch())
                                   .count();
        const auto expires_at = std::chrono::duration_cast<std::chrono::seconds>(
                                    claims.expires_at.time_since_epoch())
                                    .count();
        const realm::game::common::JsonObject payload{
            {"iss", std::string{legacy_queue_number_issuer}},
            {"number", static_cast<std::int64_t>(claims.number)},
            {"admitted", claims.admitted},
            {"iat", static_cast<std::int64_t>(issued_at)},
            {"exp", static_cast<std::int64_t>(expires_at)},
        };
        return jws_.encode(header, payload);
    }

    [[nodiscard]] std::optional<LegacyQueueNumberClaims> validate(
        std::string_view token,
        std::chrono::system_clock::time_point now) const {
        const auto payload = jws_.decode(token, kid_);
        if (!payload.has_value()) {
            return std::nullopt;
        }

        const auto* issuer =
            realm::game::common::json_string_member(*payload, "iss");
        const auto* number =
            realm::game::common::json_int_member(*payload, "number");
        const auto* admitted = bool_member(*payload, "admitted");
        const auto* issued_at =
            realm::game::common::json_int_member(*payload, "iat");
        const auto* expires_at =
            realm::game::common::json_int_member(*payload, "exp");
        if (payload->size() != 5 || issuer == nullptr || number == nullptr ||
            admitted == nullptr || issued_at == nullptr ||
            expires_at == nullptr) {
            return std::nullopt;
        }
        if (issuer->empty() || *issuer != legacy_queue_number_issuer ||
            *number <= 0) {
            return std::nullopt;
        }

        const auto issued = std::chrono::system_clock::time_point(
            std::chrono::seconds{*issued_at});
        const auto expires = std::chrono::system_clock::time_point(
            std::chrono::seconds{*expires_at});
        if (now > expires + realm::game::common::jws_clock_leeway ||
            now + realm::game::common::jws_clock_leeway < issued) {
            return std::nullopt;
        }

        return LegacyQueueNumberClaims{
            .number = static_cast<std::uint64_t>(*number),
            .admitted = *admitted,
            .issued_at = issued,
            .expires_at = expires,
        };
    }

private:
    [[nodiscard]] static const bool* bool_member(
        const realm::game::common::JsonObject& object,
        std::string_view key) {
        const auto found = object.find(std::string{key});
        if (found == object.end()) {
            return nullptr;
        }
        return std::get_if<bool>(&found->second);
    }

    realm::game::common::CompactJws jws_;
    std::string kid_;
};

}
