#pragma once

#include "realmmesh/game/realm/realm_config.hpp"

#include <sol/forward.hpp>

namespace realm::game::realm {

[[nodiscard]] RealmConfig parse_realm_config(const sol::table& root);

}
