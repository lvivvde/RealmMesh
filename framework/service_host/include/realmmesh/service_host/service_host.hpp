#pragma once

#include "realmmesh/cluster/service_discovery_config.hpp"
#include "realmmesh/observability/metrics_registry.hpp"
#include "realmmesh/service_host/layered_config_loader.hpp"
#include "realmmesh/service_host/service_module.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace realm::cluster {
class EtcdServiceRegistry;
class InstanceBudgetReporter;
class ServicePublisher;
class ServiceResolver;
}

namespace realm::observability {
class Logger;
class LoggerMetricsServer;
}

namespace realm::service_host {

class ServiceHost final {
public:
    ServiceHost(
        const std::filesystem::path& config_root,
        std::string_view service_name,
        const ServiceModuleRegistry& modules,
        const CliOverrides& overrides = {});
    ~ServiceHost();

    ServiceHost(const ServiceHost&) = delete;
    ServiceHost& operator=(const ServiceHost&) = delete;

    [[nodiscard]] bool start();
    [[nodiscard]] bool ready() const noexcept;
    void stop();

    [[nodiscard]] ServiceModule& module() noexcept;
    [[nodiscard]] bool healthy() const noexcept;
    [[nodiscard]] std::optional<std::string> terminal_error() const;
    [[nodiscard]] observability::Logger& logger() noexcept;
    [[nodiscard]] cluster::ServiceResolver* resolver() noexcept;

    void tick();
    void record_frame(
        std::chrono::nanoseconds work, std::chrono::nanoseconds budget);
    [[nodiscard]] std::string prometheus_metrics() const;

private:
    std::string service_name_;
    std::string instance_;
    std::optional<std::string> dependency_;
    cluster::ServiceDiscoveryConfig discovery_config_;
    std::atomic_bool ready_{false};
    bool started_{false};
    bool stopped_{false};
    observability::MetricsRegistry metrics_registry_;
    std::unique_ptr<observability::Logger> logger_;
    std::unique_ptr<observability::LoggerMetricsServer> metrics_;
    std::unique_ptr<ServiceModule> module_;
    std::unique_ptr<cluster::EtcdServiceRegistry> registry_;
    std::unique_ptr<cluster::ServicePublisher> publisher_;
    std::unique_ptr<cluster::ServiceResolver> resolver_;
    std::unique_ptr<cluster::InstanceBudgetReporter> budget_reporter_;
};

}
