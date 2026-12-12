#pragma once

#include "realmmesh/service_host/layered_config.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace realm::service_host {

struct CliOverrides {
    std::optional<std::string> instance_id;
    std::optional<std::string> node_id;
    std::optional<std::string> zone;
};

class LayeredConfigLoader final {
public:
    [[nodiscard]] static LayeredConfig load(
        const std::filesystem::path& config_root,
        std::string_view service_name,
        const CliOverrides& overrides = {});
};

}
