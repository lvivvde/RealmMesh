#pragma once

#include "realmmesh/cluster/etcd_service_registry.hpp"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace realm::test_support {

enum class RegistrationState { Unknown, Present, Absent };

[[nodiscard]] inline RegistrationState registration_state(
    const cluster::EtcdServiceRegistry& registry,
    const cluster::ServiceType& service,
    std::string_view instance = {}) {
    const auto snapshot = registry.try_discover(service);
    if (!snapshot) return RegistrationState::Unknown;
    const bool present = std::ranges::any_of(*snapshot, [&](const auto& entry) {
        return instance.empty() || entry.instance_id == instance;
    });
    return present ? RegistrationState::Present : RegistrationState::Absent;
}

inline void wait_for_registration_expiry(
    const cluster::EtcdServiceRegistry& registry,
    const cluster::ServiceType& service,
    std::string_view instance,
    std::chrono::milliseconds timeout,
    std::chrono::milliseconds interval) {
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + timeout;
    RegistrationState state = RegistrationState::Unknown;
    do {
        state = registration_state(registry, service, instance);
        if (state == RegistrationState::Absent) return;
        std::this_thread::sleep_until(std::min(deadline, Clock::now() + interval));
    } while (Clock::now() < deadline);

    auto target = service;
    if (!instance.empty()) target += "/" + std::string(instance);
    if (state == RegistrationState::Unknown) {
        const auto error = registry.last_error();
        if (!error.empty()) target += ": " + error;
        throw std::runtime_error("registration lookup failed: " + target);
    }
    throw std::runtime_error("old registration did not expire: " + target);
}

}
