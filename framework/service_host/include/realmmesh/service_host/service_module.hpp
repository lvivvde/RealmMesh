#pragma once

#include "realmmesh/cluster/budget_publisher.hpp"
#include "realmmesh/network/transport/message_transport.hpp"
#include "realmmesh/service_host/layered_config.hpp"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace realm::cluster {
class InstanceBudgetReporter;
class ServiceResolver;
}

namespace realm::observability {
class Logger;
class MetricsRegistry;
}

namespace realm::service_host {

struct ServiceModuleContext {
    const LayeredConfig& config;
    std::string_view instance_id;
    observability::Logger& logger;
    observability::MetricsRegistry& metrics;
};

struct ServiceTickContext {
    cluster::ServiceResolver* resolver{nullptr};
    cluster::InstanceBudgetReporter* budget_reporter{nullptr};
};

class ServiceModule {
public:
    virtual ~ServiceModule() = default;

    virtual void start() = 0;
    virtual void stop() = 0;
    [[nodiscard]] virtual bool running() const noexcept = 0;
    [[nodiscard]] virtual std::span<const network::TransportEndpoint>
    local_endpoints() const noexcept = 0;
    virtual void tick(const ServiceTickContext& context) = 0;

    virtual void started() {}
    virtual void stopped() {}
    [[nodiscard]] virtual bool ready() const noexcept { return true; }
    [[nodiscard]] virtual std::optional<std::string> terminal_error() const {
        return std::nullopt;
    }
    [[nodiscard]] virtual std::optional<cluster::BudgetPublishPolicy>
    budget_policy() const {
        return std::nullopt;
    }
};

using ServiceModuleFactory =
    std::function<std::unique_ptr<ServiceModule>(const ServiceModuleContext&)>;

struct ServiceModuleRegistration {
    ServiceModuleFactory factory;
    std::optional<std::string> dependency;
    bool mode2_waits_for_dependency{false};
};

class ServiceModuleRegistry final {
public:
    void add(std::string name, ServiceModuleRegistration registration);
    [[nodiscard]] const ServiceModuleRegistration* find(
        std::string_view name) const noexcept;

private:
    std::map<std::string, ServiceModuleRegistration, std::less<>> modules_;
};

}
