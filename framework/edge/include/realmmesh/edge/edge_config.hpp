#pragma once

#include "realmmesh/edge/edge_runtime_options.hpp"
#include "realmmesh/edge/edge_source_address.hpp"
#include "realmmesh/network/transport/transport_config.hpp"

#include <cstddef>
#include <vector>

namespace realm::edge {

struct EdgeConfig {
    std::vector<network::TransportConfig> transports;
    EdgeRuntimeOptions runtime;
    EdgeSourceConfig ingress_source;

    [[nodiscard]] std::size_t session_capacity() const noexcept {
        std::size_t capacity = 0;
        for (const auto& transport : transports) {
            if (transport.enabled) capacity += transport.max_sessions;
        }
        return capacity;
    }
};

}
