#pragma once

#include "realmmesh/game/realm/realm_config.hpp"
#include "realmmesh/service_host/layered_config.hpp"
#include "realmmesh/service_host/service_module.hpp"

#include <memory>

namespace realm::game::realm {

[[nodiscard]] RealmConfig load_realm_config(
    const service_host::LayeredConfig& config);

[[nodiscard]] std::unique_ptr<service_host::ServiceModule> make_realm_module(
    const service_host::ServiceModuleContext& context);

}
