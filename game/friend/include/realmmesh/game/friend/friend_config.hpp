#pragma once

#include <chrono>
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
    std::size_t max_friends{200};
    std::size_t max_requests{100};
    std::size_t requests_per_round{64};
    std::chrono::milliseconds request_lifetime{std::chrono::days{7}};
    std::chrono::milliseconds idempotency_lifetime{std::chrono::days{1}};
    std::chrono::milliseconds future_tolerance{std::chrono::seconds{30}};
    std::size_t max_blocklist{200};
};

[[nodiscard]] FriendConfig load_friend_config(
    const service_host::LayeredConfig& config);
}
