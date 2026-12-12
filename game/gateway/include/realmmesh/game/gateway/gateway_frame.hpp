#pragma once

namespace realm::cluster {
class InstanceBudgetReporter;
class ServiceResolver;
}

namespace realm::edge {
class EdgeRuntime;
}

namespace realm::observability {
class Logger;
}

namespace realm::game::gateway {

class GatewayLoginPipeline;

class GatewayFrame final {
public:
    explicit GatewayFrame(GatewayLoginPipeline& pipeline) noexcept;

    void started(
        observability::Logger& logger,
        const edge::EdgeRuntime& runtime) const;
    void tick(
        observability::Logger& logger,
        edge::EdgeRuntime& runtime,
        cluster::ServiceResolver* resolver,
        cluster::InstanceBudgetReporter* budget_reporter = nullptr);
    void stopped(
        observability::Logger& logger,
        const edge::EdgeRuntime& runtime) const;
    [[nodiscard]] bool ready() const noexcept;

private:
    GatewayLoginPipeline* pipeline_;
    bool ready_{true};
};

}
