#pragma once

#include "realmmesh/game/common/player_data_store.hpp"

namespace realm::game::common {

class IsolatedCharacterCreator final {
public:
    explicit IsolatedCharacterCreator(
        PlayerDataConfig config, std::chrono::milliseconds cleanup_reserve);
    [[nodiscard]] CreateCharacterResult create(
        std::uint64_t account_id, std::uint32_t realm_id,
        std::string_view name, std::size_t max_characters,
        std::chrono::steady_clock::time_point deadline) const;
private:
    PlayerDataConfig config_;
    std::chrono::milliseconds cleanup_reserve_;
    std::string executable_;
};

[[nodiscard]] int run_character_worker() noexcept;

}
