#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>

namespace realm::service_host {
class LayeredConfig;
}
namespace realm::game::friends {
struct FriendConfig {
    std::map<std::string, std::uint32_t> realm_ids;
    std::size_t max_friends;
    std::size_t max_requests;
};

[[nodiscard]] FriendConfig load_friend_config(
    const service_host::LayeredConfig& config);
}
