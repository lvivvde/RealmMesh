#include "realmmesh/network/transport/transport_capabilities.hpp"

namespace realm::network {

TransportCapabilities platform_transport_capabilities() noexcept {
    return TransportCapabilities{
        .quic = REALM_NETWORK_QUIC_AVAILABLE != 0,
        .tls_tcp = true,
    };
}

}
