#pragma once

#include "realmmesh/game/gateway/gateway_config.hpp"
#include "realmmesh/service_host/layered_config.hpp"
#include "realmmesh/service_host/service_module.hpp"

#include <memory>

namespace realm::game::gateway {

[[nodiscard]] GatewayConfig load_gateway_config(
    const service_host::LayeredConfig& config);

[[nodiscard]] std::unique_ptr<service_host::ServiceModule> make_gateway_module(
    const service_host::ServiceModuleContext& context);

}
