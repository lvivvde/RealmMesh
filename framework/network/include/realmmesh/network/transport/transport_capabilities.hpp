#pragma once

namespace realm::network {

struct TransportCapabilities {
    bool quic{false};
    bool tls_tcp{true};

    bool operator==(const TransportCapabilities&) const = default;
};

[[nodiscard]] TransportCapabilities platform_transport_capabilities() noexcept;

}
