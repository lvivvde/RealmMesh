#pragma once

#include "realmmesh/edge/edge_runtime.hpp"
#include "realmmesh/mesh_host/service_modules.hpp"
#include "realmmesh/service_host/edge_service_module.hpp"
#include "realmmesh/service_host/service_host.hpp"

#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>

namespace realm::service_host::test_modules {

[[nodiscard]] inline ServiceModuleRegistry test_service_modules(
    std::initializer_list<std::string_view> edge_names = {}) {
    auto modules = mesh_host::game_service_modules();
    for (const auto name : edge_names) {
        modules.add(
            std::string(name),
            {.factory = [](const ServiceModuleContext& context) {
                return std::make_unique<EdgeServiceModule>(context);
            }});
    }
    return modules;
}

[[nodiscard]] inline edge::EdgeRuntime& edge_runtime(ServiceHost& host) {
    return dynamic_cast<EdgeServiceModule&>(host.module()).runtime();
}

}
