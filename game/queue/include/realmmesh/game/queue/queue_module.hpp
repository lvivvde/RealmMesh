#pragma once

#include "realmmesh/game/queue/queue_config.hpp"
#include "realmmesh/service_host/layered_config.hpp"
#include "realmmesh/service_host/service_module.hpp"

#include <memory>

namespace realm::game::queue {

[[nodiscard]] QueueConfig load_queue_config(
    const service_host::LayeredConfig& config);

[[nodiscard]] std::unique_ptr<service_host::ServiceModule> make_queue_module(
    const service_host::ServiceModuleContext& context);

}
