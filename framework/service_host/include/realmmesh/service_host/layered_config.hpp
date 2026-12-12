#pragma once

#include "realmmesh/edge/edge_config.hpp"
#include "realmmesh/service_host/host_config.hpp"

#include <filesystem>
#include <memory>
#include <string>

namespace realm::service_host {

namespace detail {
struct LayeredConfigAccess;
}

class LayeredConfig final {
public:
    LayeredConfig(LayeredConfig&&) noexcept;
    LayeredConfig& operator=(LayeredConfig&&) noexcept;
    ~LayeredConfig();

    LayeredConfig(const LayeredConfig&) = delete;
    LayeredConfig& operator=(const LayeredConfig&) = delete;

    [[nodiscard]] const std::filesystem::path& config_root() const noexcept;
    [[nodiscard]] const std::string& service_name() const noexcept;
    [[nodiscard]] const HostConfig& host() const noexcept;
    [[nodiscard]] const edge::EdgeConfig& edge() const noexcept;
    [[nodiscard]] std::filesystem::path resolve_path(
        const std::filesystem::path& path) const;

private:
    friend class LayeredConfigLoader;
    friend struct detail::LayeredConfigAccess;
    struct State;
    explicit LayeredConfig(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

}
