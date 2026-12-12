#pragma once

#include "realmmesh/cluster/service_registry.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace realm::cluster {

inline constexpr std::string_view budget_key_prefix{"/realmmesh/budgets/service"};

struct InstanceBudgetSnapshot {
    std::uint64_t conn_free{0};
    std::uint64_t fetch_free{0};
    bool has_fetch{false};

    bool operator==(const InstanceBudgetSnapshot&) const = default;
};

[[nodiscard]] std::string budget_key(
    const ServiceType& type, std::string_view instance_id);

struct BudgetPublishPolicy {
    double change_threshold{0.10};
    std::chrono::milliseconds min_interval{1000};
    std::uint64_t conn_capacity{0};
    std::uint64_t fetch_capacity{0};

    [[nodiscard]] bool should_publish(
        const std::optional<InstanceBudgetSnapshot>& confirmed,
        const InstanceBudgetSnapshot& next,
        std::chrono::system_clock::time_point confirmed_at,
        std::chrono::system_clock::time_point now) const;
};

class InstanceBudgetReporter final {
public:
    InstanceBudgetReporter(
        IServiceRegistry& registry,
        RegistrationId registration_id,
        ServiceType type,
        std::string instance_id,
        BudgetPublishPolicy policy = {});

    void set_failure_sink(std::function<void(const std::string&)> sink);

    [[nodiscard]] bool publish(
        const InstanceBudgetSnapshot& snapshot,
        std::chrono::system_clock::time_point now =
            std::chrono::system_clock::now());

private:
    IServiceRegistry* registry_;
    RegistrationId registration_id_;
    ServiceType type_;
    std::string instance_id_;
    BudgetPublishPolicy policy_;
    std::optional<InstanceBudgetSnapshot> confirmed_;
    std::optional<std::chrono::system_clock::time_point> confirmed_at_;
    std::optional<InstanceBudgetSnapshot> attempted_;
    std::optional<std::chrono::system_clock::time_point> attempted_at_;
    bool attempted_ok_{false};
    std::function<void(const std::string&)> failure_sink_;
};

}
