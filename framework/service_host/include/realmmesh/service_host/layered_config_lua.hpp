#pragma once

#include "realmmesh/service_host/layered_config.hpp"

#include <sol/forward.hpp>

namespace realm::service_host {

[[nodiscard]] const sol::table& lua_root(const LayeredConfig& config);

}
