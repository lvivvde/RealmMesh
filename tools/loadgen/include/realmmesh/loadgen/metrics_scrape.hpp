#pragma once

#include "realmmesh/loadgen/stats.hpp"

#include <chrono>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace realm::loadgen {

struct MetricsSnapshot final {
    std::map<std::string, double> series;

    [[nodiscard]] double total(std::string_view name) const;
    [[nodiscard]] bool has(std::string_view name) const;
};

[[nodiscard]] std::optional<MetricsSnapshot> scrape_metrics(
    const ServiceAddress& address,
    std::chrono::steady_clock::time_point deadline);

void parse_metrics_line(std::string_view line, MetricsSnapshot& into);

}
