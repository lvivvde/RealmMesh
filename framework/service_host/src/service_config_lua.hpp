#pragma once

#include "realmmesh/edge/edge_config.hpp"
#include "realmmesh/service_host/host_config.hpp"

#include <sol/forward.hpp>

namespace realm::service_host {

[[nodiscard]] HostConfig parse_host_config(const sol::table& root);

[[nodiscard]] edge::EdgeConfig parse_edge_config(const sol::table& root);

}
