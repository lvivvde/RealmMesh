#pragma once


#include "realmmesh/network/client/preferred_transport_connector.hpp"
#include "realmmesh/network/client/tls_client_stream.hpp"

#include <chrono>
#include <stop_token>
#include <string>

namespace realm::network::client {

class TlsTcpClientDialer final : public ITransportDialer {
public:
    explicit TlsTcpClientDialer(std::string alpn,
                                bool verify_peer = true,
                                bool reset_close_on_release = false,
                                TlsDialFailureObserver failure_observer = {});

    [[nodiscard]] ConnectAttempt connect(
        const EndpointCandidate& endpoint,
        std::chrono::milliseconds handshake_timeout,
        std::stop_token stop_token) override;

private:
    TlsClientOptions options_;
    TlsDialFailureObserver failure_observer_;
};

}
