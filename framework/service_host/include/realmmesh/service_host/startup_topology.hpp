#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace realm::service_host {

struct ServiceSpec {
    std::string name;
    std::vector<std::string> depends_on;
    bool entry{false};
};

[[nodiscard]] std::vector<ServiceSpec> load_topology(
    const std::filesystem::path& config_root);

class StartupTopology final {
public:
    explicit StartupTopology(std::vector<ServiceSpec> specs);

    [[nodiscard]] const std::vector<std::vector<std::string>>& waves()
        const noexcept;

    [[nodiscard]] std::vector<std::string> shutdown_order() const;

    [[nodiscard]] const std::vector<std::string>& all_names() const noexcept;

private:
    std::vector<std::vector<std::string>> waves_;
    std::vector<std::string> all_names_;
};

}
