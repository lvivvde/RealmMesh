#pragma once

#include "realmmesh/loadgen/login_chain_adapter.hpp"
#include "realmmesh/loadgen/metrics_scrape.hpp"
#include "realmmesh/loadgen/stats.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace realm::loadgen {

enum class Profile {
    None,
    Soak,
    M2,
};

struct LoadgenConfig final {
    LoadgenLoginTarget target{LoadgenLoginTarget::GatewaySoak};
    LoadgenPollingProfile polling{LoadgenPollingProfile::Pressure};
    Profile profile{Profile::None};
    std::uint64_t robots{1};
    double ramp_seconds{0};
    double duration_seconds{10};
    std::uint64_t concurrency{32};
    std::chrono::milliseconds poll_interval{100};
    LoadgenEndpoints endpoints;
    std::string account_prefix{"robot"};
    std::uint64_t accounts{0};
    std::string credential{"loadgen-credential"};
    std::optional<ServiceAddress> metrics_endpoint;
    bool collect_number_tokens{false};
};

struct LoadgenReport final {
    std::uint64_t robots{0};
    std::uint64_t completed{0};
    std::uint64_t skipped{0};
    PhaseCounters verify;
    PhaseCounters tickets;
    PhaseCounters poll;
    PhaseCounters attach;
    PhaseCounters handoff;
    PhaseCounters realm;
    std::optional<MetricsSnapshot> service_metrics;
    std::vector<std::string> number_tokens;

    [[nodiscard]] std::string render() const;
};

[[nodiscard]] LoadgenReport run_loadgen(const LoadgenConfig& config);

}
