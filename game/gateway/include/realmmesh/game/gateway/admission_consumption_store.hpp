#pragma once

#include "realmmesh/cluster/etcd_service_registry.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace realm::game::gateway {

inline constexpr std::size_t admission_consumption_digest_key_size = 32;
using AdmissionConsumptionDigestKey =
    std::array<std::byte, admission_consumption_digest_key_size>;

[[nodiscard]] AdmissionConsumptionDigestKey
parse_admission_consumption_digest_key(std::string_view value);

struct AdmissionConsumptionOptions final {
    std::string key_prefix{"/realmmesh/admission/consumption"};
    std::chrono::seconds reservation_ttl{10};
    AdmissionConsumptionDigestKey digest_key{};

    void validate() const;
};

struct AdmissionReserveRequest final {
    std::string identity_jti;
    std::string grant_jti;
    std::string owner;
    std::chrono::system_clock::time_point now;
    std::chrono::system_clock::time_point consume_until;
};

struct AdmissionReservation final {
    std::string identity_jti;
    std::string grant_jti;
    std::string owner;
    std::uint64_t fencing{0};
    std::chrono::system_clock::time_point lease_expires_at;
    std::chrono::system_clock::time_point consume_until;
    std::int64_t retention_lease_id{0};

    bool operator==(const AdmissionReservation& other) const noexcept {
        return identity_jti == other.identity_jti && grant_jti == other.grant_jti &&
            owner == other.owner && fencing == other.fencing &&
            lease_expires_at == other.lease_expires_at &&
            consume_until == other.consume_until;
    }
};

enum class AdmissionReserveStatus : std::uint8_t {
    Reserved,
    InProgress,
    Consumed,
    Unavailable,
};

struct AdmissionReserveResult final {
    AdmissionReserveStatus status{AdmissionReserveStatus::Unavailable};
    std::optional<AdmissionReservation> reservation;
};

enum class AdmissionMutationStatus : std::uint8_t {
    Applied,
    Lost,
    Unavailable,
};

class AdmissionConsumptionStore {
public:
    virtual ~AdmissionConsumptionStore() = default;

    [[nodiscard]] virtual AdmissionReserveResult reserve(
        const AdmissionReserveRequest& request) = 0;
    [[nodiscard]] virtual AdmissionMutationStatus commit(
        const AdmissionReservation& reservation,
        std::chrono::system_clock::time_point now) = 0;
    [[nodiscard]] virtual AdmissionMutationStatus release(
        const AdmissionReservation& reservation,
        std::chrono::system_clock::time_point now) = 0;
    [[nodiscard]] virtual bool available() const noexcept = 0;
    [[nodiscard]] virtual bool probe() { return available(); }
};

class InMemoryAdmissionConsumptionStore final
    : public AdmissionConsumptionStore {
public:
    explicit InMemoryAdmissionConsumptionStore(
        AdmissionConsumptionOptions options);
    ~InMemoryAdmissionConsumptionStore() override;

    InMemoryAdmissionConsumptionStore(
        const InMemoryAdmissionConsumptionStore&) = delete;
    InMemoryAdmissionConsumptionStore& operator=(
        const InMemoryAdmissionConsumptionStore&) = delete;

    [[nodiscard]] AdmissionReserveResult reserve(
        const AdmissionReserveRequest& request) override;
    [[nodiscard]] AdmissionMutationStatus commit(
        const AdmissionReservation& reservation,
        std::chrono::system_clock::time_point now) override;
    [[nodiscard]] AdmissionMutationStatus release(
        const AdmissionReservation& reservation,
        std::chrono::system_clock::time_point now) override;
    [[nodiscard]] bool available() const noexcept override;
    [[nodiscard]] bool probe() override;

    void set_available(bool value) noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

class EtcdAdmissionConsumptionStore final
    : public AdmissionConsumptionStore {
public:
    EtcdAdmissionConsumptionStore(
        AdmissionConsumptionOptions options,
        std::shared_ptr<cluster::IEtcdHttpClient> client);
    ~EtcdAdmissionConsumptionStore() override;

    EtcdAdmissionConsumptionStore(
        const EtcdAdmissionConsumptionStore&) = delete;
    EtcdAdmissionConsumptionStore& operator=(
        const EtcdAdmissionConsumptionStore&) = delete;

    [[nodiscard]] AdmissionReserveResult reserve(
        const AdmissionReserveRequest& request) override;
    [[nodiscard]] AdmissionMutationStatus commit(
        const AdmissionReservation& reservation,
        std::chrono::system_clock::time_point now) override;
    [[nodiscard]] AdmissionMutationStatus release(
        const AdmissionReservation& reservation,
        std::chrono::system_clock::time_point now) override;
    [[nodiscard]] bool available() const noexcept override;
    [[nodiscard]] bool probe() override;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}
