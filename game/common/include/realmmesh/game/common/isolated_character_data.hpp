#pragma once

#include <chrono>
#include <memory>

namespace realm::game::common {

class RealmCharacterStore;
struct PlayerDataConfig;

[[nodiscard]] std::unique_ptr<RealmCharacterStore> isolated_character_store(
    PlayerDataConfig config, std::chrono::steady_clock::time_point work_deadline);
[[nodiscard]] int run_character_worker() noexcept;

}
