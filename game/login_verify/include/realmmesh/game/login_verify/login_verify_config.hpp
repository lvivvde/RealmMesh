#pragma once

#include "realmmesh/game/common/player_data_store.hpp"
#include "realmmesh/network/transport/transport_config.hpp"

#include <cstddef>
#include <filesystem>
#include <string>

namespace realm::game::login_verify {

struct LoginVerifyConfig {
    network::TransportConfig::TlsServerIdentity tls;
    std::string listen_address{"127.0.0.1"};
    std::uint16_t listen_port{8443};
    std::string kid{"login-verify-v1"};
    std::filesystem::path accounts_file{"common/accounts.lua"};
    common::PlayerDataConfig player_data;
    std::size_t verify_workers{4};
    std::size_t verify_capacity{64};
};

}
