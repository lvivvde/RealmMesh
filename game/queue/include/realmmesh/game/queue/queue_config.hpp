#pragma once

#include "realmmesh/network/transport/transport_config.hpp"

#include <chrono>
#include <cstdint>
#include <string>

namespace realm::game::queue {

struct QueueConfig {
    network::TransportConfig::TlsServerIdentity tls;
    std::string listen_address{"127.0.0.1"};
    std::uint16_t listen_port{8444};
    std::string queue_number_kid{"queue-number-v2"};
    std::string admission_grant_kid{"admission-grant-v1"};
    std::string admission_grant_issuer{"realmmesh/queue"};
    std::string deployment_id{"development"};
    std::string identity_kid{"login-verify-v1"};
    std::string identity_issuer{"realmmesh/login-verify"};
    std::uint64_t release_step{3000};
    std::chrono::milliseconds release_interval{2000};
    std::chrono::milliseconds budget_interval{1000};
    std::chrono::seconds queued_number_ttl{3600};
    std::chrono::seconds admit_grace{300};
    std::string budget_prefix{"/realmmesh/budgets/service"};
    std::string snapshot_key{"/realmmesh/queue/snapshot"};
    std::string issuance_prefix{"/realmmesh/queue/issuance"};
    std::string etcd_endpoint{"http://127.0.0.1:2379"};
};

}
