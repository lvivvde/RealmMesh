#include "realmmesh/mesh_host/service_modules.hpp"

#include "realmmesh/game/gateway/gateway_module.hpp"
#include "realmmesh/game/login_verify/login_verify_module.hpp"
#include "realmmesh/game/queue/queue_module.hpp"
#include "realmmesh/game/realm/realm_module.hpp"
#include "realmmesh/game/scene/scene_module.hpp"
#include "realmmesh/game/chat/chat_module.hpp"
#include "realmmesh/game/friend/friend_module.hpp"

namespace realm::mesh_host {

service_host::ServiceModuleRegistry game_service_modules() {
    service_host::ServiceModuleRegistry modules;
    modules.add(
        "gateway",
        {.factory = game::gateway::make_gateway_module,
         .dependency = "realm",
         .mode2_waits_for_dependency = true});
    modules.add(
        "realm",
        {.factory = game::realm::make_realm_module, .dependency = "scene"});
    modules.add("scene", {.factory = game::scene::make_scene_module});
    modules.add("friend", {.factory = game::friends::make_friend_module});
    modules.add("chat", {.factory = game::chat::make_chat_module});
    modules.add(
        "login_verify",
        {.factory = game::login_verify::make_login_verify_module});
    modules.add("queue", {.factory = game::queue::make_queue_module});
    return modules;
}

}
