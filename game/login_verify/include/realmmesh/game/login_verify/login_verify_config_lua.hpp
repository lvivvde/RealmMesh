#pragma once

#include "realmmesh/game/login_verify/login_verify_config.hpp"

#include <sol/forward.hpp>

namespace realm::game::login_verify {

[[nodiscard]] LoginVerifyConfig parse_login_verify_config(const sol::table& root);

}
