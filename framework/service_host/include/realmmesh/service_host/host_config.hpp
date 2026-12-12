#pragma once

#include "realmmesh/cluster/service_discovery_config.hpp"
#include "realmmesh/observability/logger.hpp"

namespace realm::service_host {

struct HostConfig {
    cluster::ServiceDiscoveryConfig service_discovery;
    observability::LoggerConfig logging;
    observability::MetricsServerConfig logging_metrics;
    observability::ServiceIdentity logging_identity;
};

}
