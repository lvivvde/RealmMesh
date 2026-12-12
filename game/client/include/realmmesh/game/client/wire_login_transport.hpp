#pragma once


#include "realmmesh/game/client/login_chain.hpp"
#include "realmmesh/network/client/edge_client_connection.hpp"
#include "realmmesh/network/client/http1_client_connection.hpp"
#include "realmmesh/network/client/preferred_transport_connector.hpp"
#include "realmmesh/network/client/tls_tcp_client_dialer.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace realm::game::client {

struct WireEndpoints final {
    std::string login_verify_host{"127.0.0.1"};
    std::uint16_t login_verify_port{0};
    std::string queue_host{"127.0.0.1"};
    std::uint16_t queue_port{0};
    bool verify_peer{true};
};

struct WireTransportOptions final {
    std::chrono::milliseconds request_timeout{10'000};
    std::string network_id{"default"};
    bool reset_close_on_release{false};
    network::client::TlsDialFailureObserver tls_dial_failure_observer;
    network::client::ConnectorOptions connector;
};

class EnterRealmRedeemer {
public:
    virtual ~EnterRealmRedeemer() = default;

    [[nodiscard]] virtual PortStatus redeem(
        network::client::ISecureByteStream& stream,
        std::string_view enter_realm_ticket,
        TimePoint deadline) = 0;
};

class WireEnterRealmRedeemer final : public EnterRealmRedeemer {
public:
    [[nodiscard]] PortStatus redeem(
        network::client::ISecureByteStream& stream,
        std::string_view enter_realm_ticket,
        TimePoint deadline) override;
};

class WireLoginTransport final : public LoginChainTransport {
public:
    WireLoginTransport(WireEndpoints endpoints,
                       EnterRealmRedeemer& redeemer,
                       WireTransportOptions options = {});
    ~WireLoginTransport() override;
    WireLoginTransport(const WireLoginTransport&) = delete;
    WireLoginTransport& operator=(const WireLoginTransport&) = delete;

    [[nodiscard]] PortValue<VerifyResult> verify(
        std::string_view account,
        std::string_view credential,
        TimePoint deadline) override;
    [[nodiscard]] PortValue<TicketResult> take_ticket(
        std::string_view identity_token,
        TimePoint deadline) override;
    [[nodiscard]] PortValue<ProgressResult> poll_progress(
        TimePoint deadline) override;
    [[nodiscard]] PortValue<TicketMeResult> ticket_me(
        std::string_view queue_number_token,
        TimePoint deadline) override;

    [[nodiscard]] PortValue<std::unique_ptr<GatewaySession>> connect_gateway(
        std::span<const network::client::EndpointCandidate> candidates,
        TimePoint deadline) override;
    [[nodiscard]] PortStatus attach(
        GatewaySession& session,
        std::string_view identity_token,
        std::string_view admission_grant,
        TimePoint deadline) override;
    [[nodiscard]] PortValue<HandoffResult> await_handoff(
        GatewaySession& session,
        TimePoint deadline) override;

    [[nodiscard]] PortValue<std::unique_ptr<RealmSession>> connect_realm(
        std::span<const network::client::EndpointCandidate> candidates,
        TimePoint deadline) override;
    [[nodiscard]] PortStatus enter_realm(
        RealmSession& session,
        std::string_view enter_realm_ticket,
        TimePoint deadline) override;

private:
    struct HttpResponse final {
        int status{0};
        std::string body;
    };
    enum class HttpSegment { LoginVerify, Queue };

    [[nodiscard]] std::optional<HttpResponse> call(
        HttpSegment segment,
        std::string_view method,
        std::string_view target,
        const std::optional<std::string>& bearer,
        std::string_view body,
        TimePoint deadline);

    enum class Segment { Gateway, Realm };

    [[nodiscard]] PortStatus connect_racing(
        Segment segment,
        std::span<const network::client::EndpointCandidate> candidates,
        std::shared_ptr<network::client::ISecureConnection>& connection_out,
        std::shared_ptr<network::client::ISecureByteStream>& stream_out,
        TimePoint deadline);

    WireEndpoints endpoints_;
    EnterRealmRedeemer& redeemer_;
    WireTransportOptions options_;
    network::client::TlsClientOptions tls_options_;
    network::client::TlsTcpClientDialer gateway_dialer_;
    network::client::TlsTcpClientDialer realm_dialer_;
    network::client::PreferredTransportConnector gateway_connector_;
    network::client::PreferredTransportConnector realm_connector_;

    std::unique_ptr<network::client::Http1ClientConnection> login_connection_;
    std::unique_ptr<network::client::Http1ClientConnection> queue_connection_;
};

}
