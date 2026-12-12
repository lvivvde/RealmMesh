#pragma once

#include "realmmesh/network/transport/transport_config.hpp"

#include <memory>

namespace realm::observability {
class Logger;
}

namespace realm::network {

[[nodiscard]] std::unique_ptr<IMessageTransport> make_quic_transport(
    TransportConfig config, observability::Logger* logger);

}
