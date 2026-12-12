#pragma once

#include "realmmesh/game/queue/queue_config.hpp"

#include <sol/forward.hpp>

namespace realm::game::queue {

[[nodiscard]] QueueConfig parse_queue_config(const sol::table& root);

}
