#pragma once

#include "realmmesh/game/common/player_data_store.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace realm::game::realm {

class IsolatedCharacterCreator final {
public:
    explicit IsolatedCharacterCreator(
        common::PlayerDataConfig config, std::chrono::milliseconds cleanup_reserve);
    [[nodiscard]] common::CreateCharacterResult create(
        std::uint64_t account_id, std::uint32_t realm_id,
        std::string_view name, std::size_t max_characters,
        std::chrono::steady_clock::time_point deadline) const;
private:
    common::PlayerDataConfig config_;
    std::chrono::milliseconds cleanup_reserve_;
    std::string executable_;
};

[[nodiscard]] int run_character_worker() noexcept;

}
