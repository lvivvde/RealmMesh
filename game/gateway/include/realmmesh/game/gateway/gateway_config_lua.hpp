#pragma once

#include "realmmesh/game/gateway/gateway_config.hpp"

#include <sol/forward.hpp>

namespace realm::game::gateway {

[[nodiscard]] GatewayConfig parse_gateway_config(const sol::table& root);

}
