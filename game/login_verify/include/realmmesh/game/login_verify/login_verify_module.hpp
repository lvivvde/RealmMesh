#pragma once

#include "realmmesh/game/login_verify/login_verify_config.hpp"
#include "realmmesh/service_host/layered_config.hpp"
#include "realmmesh/service_host/service_module.hpp"

#include <memory>

namespace realm::game::login_verify {

[[nodiscard]] LoginVerifyConfig load_login_verify_config(
    const service_host::LayeredConfig& config);

[[nodiscard]] std::unique_ptr<service_host::ServiceModule>
make_login_verify_module(const service_host::ServiceModuleContext& context);

}
