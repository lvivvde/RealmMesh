#pragma once

#include "realmmesh/game/common/admission_grant.hpp"
#include "realmmesh/game/common/identity_token.hpp"
#include "realmmesh/game/gateway/admission_consumption_store.hpp"
#include "realmmesh/game/gateway/gateway_primary_transport.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace realm::game::gateway {

enum class GatewayAdmissionStartStatus : std::uint8_t {
    Reserved,
    InvalidCredentials,
    InProgress,
    Consumed,
    StoreUnavailable,
};

class GatewayAdmissionReservation final {
public:
    GatewayAdmissionReservation(GatewayAdmissionReservation&&) noexcept =
        default;
    GatewayAdmissionReservation& operator=(
        GatewayAdmissionReservation&&) noexcept = default;
    GatewayAdmissionReservation(const GatewayAdmissionReservation&) = delete;
    GatewayAdmissionReservation& operator=(
        const GatewayAdmissionReservation&) = delete;

    [[nodiscard]] std::uint64_t account_id() const noexcept;

private:
    friend class GatewayAdmission;

    GatewayAdmissionReservation(
        std::uint64_t account_id, AdmissionReservation reservation);

    std::uint64_t account_id_{0};
    AdmissionReservation reservation_;
    bool terminal_{false};
};

struct GatewayAdmissionStartResult final {
    GatewayAdmissionStartStatus status{
        GatewayAdmissionStartStatus::InvalidCredentials};
    std::optional<GatewayAdmissionReservation> reservation;
};

enum class GatewayAdmissionTransitionStatus : std::uint8_t {
    Pending,
    Applied,
    Lost,
    StoreUnavailable,
};

class GatewayAdmission final {
public:
    GatewayAdmission(
        common::IdentityTokenCodec identity_tokens,
        std::string identity_issuer,
        common::AdmissionGrantVerifier admission_grants,
        AdmissionConsumptionStore& store);

    [[nodiscard]] GatewayAdmissionStartResult reserve(
        std::string_view identity_token,
        std::string_view admission_grant,
        std::string owner,
        std::chrono::system_clock::time_point now);

    [[nodiscard]] GatewayAdmissionTransitionStatus on_accept_result(
        GatewayAdmissionReservation& reservation,
        PrimaryTransportResult result,
        std::chrono::system_clock::time_point now);

    [[nodiscard]] GatewayAdmissionTransitionStatus abandon(
        GatewayAdmissionReservation& reservation,
        std::chrono::system_clock::time_point now);

    [[nodiscard]] bool available() const noexcept;
    [[nodiscard]] bool refresh_availability(
        std::chrono::steady_clock::time_point now);

private:
    common::IdentityTokenCodec identity_tokens_;
    std::string identity_issuer_;
    common::AdmissionGrantVerifier admission_grants_;
    AdmissionConsumptionStore* store_;
    std::optional<std::chrono::steady_clock::time_point> next_probe_;
};

}
