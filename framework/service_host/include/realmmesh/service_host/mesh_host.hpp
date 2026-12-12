#pragma once

#include "realmmesh/service_host/layered_config_loader.hpp"
#include "realmmesh/service_host/service_host.hpp"
#include "realmmesh/service_host/service_module.hpp"
#include "realmmesh/service_host/startup_topology.hpp"

#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace realm::service_host {

class MeshHost final {
public:
    [[nodiscard]] static std::vector<ServiceSpec> narrow_single_service(
        std::vector<ServiceSpec> specs, std::string_view name);

    MeshHost(
        std::filesystem::path config_root,
        std::vector<ServiceSpec> specs,
        ServiceModuleRegistry modules,
        CliOverrides overrides = {});

    [[nodiscard]] bool start_all();

    [[nodiscard]] bool entry_ready() const noexcept;

    void tick();
    void record_frame(
        std::chrono::nanoseconds work, std::chrono::nanoseconds budget);

    void shutdown();

    [[nodiscard]] ServiceHost& service(std::string_view name);

private:
    [[nodiscard]] bool mode2_dependency_ready(
        const std::string& name, const std::string& dependency) const;

    std::filesystem::path config_root_;
    ServiceModuleRegistry modules_;
    CliOverrides overrides_;
    StartupTopology topology_;
    std::map<std::string, std::unique_ptr<ServiceHost>> hosts_;
};

}
