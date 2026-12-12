#pragma once

#include "realmmesh/game/gateway/account_fetch_port.hpp"
#include "realmmesh/game/gateway/gateway_login_config.hpp"
#include "realmmesh/game/gateway/gateway_primary_transport.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace realm::observability {
class Logger;
class MetricsRegistry;
}

namespace realm::game::gateway {

class GatewayAdmission;

enum class GatewayPipelineHealth : std::uint8_t {
    Healthy,
    Unhealthy,
};

struct GatewayAdmissionBudget {
    std::uint64_t conn_free{0};
    std::uint64_t fetch_free{0};
    bool available{false};
};

struct GatewayLoginFrame {
    std::chrono::steady_clock::time_point now;
    std::chrono::system_clock::time_point verification_now;
    std::optional<RealmEndpoint> discovered_realm;
};

struct GatewayLoginAdvanceResult {
    GatewayPipelineHealth health{GatewayPipelineHealth::Healthy};
    GatewayAdmissionBudget local_budget;
};

class GatewayLoginPipeline final {
public:
    [[nodiscard]] static GatewayLoginPipeline create(
        GatewayLoginConfig config,
        common::SessionTicketKey enter_realm_key,
        GatewayAdmission& admission,
        std::string gateway_instance,
        GatewayPrimaryTransport& primary_transport,
        AccountFetchPort& account_fetch,
        observability::Logger* logger = nullptr,
        observability::MetricsRegistry* metrics = nullptr);

    ~GatewayLoginPipeline();
    GatewayLoginPipeline(GatewayLoginPipeline&&) noexcept;
    GatewayLoginPipeline& operator=(GatewayLoginPipeline&&) noexcept;
    GatewayLoginPipeline(const GatewayLoginPipeline&) = delete;
    GatewayLoginPipeline& operator=(const GatewayLoginPipeline&) = delete;

    [[nodiscard]] GatewayLoginAdvanceResult advance(GatewayLoginFrame frame);

private:
    class Impl;
    explicit GatewayLoginPipeline(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}
