#pragma once

#include "realmmesh/network/transport/message_transport.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace realm::edge {

struct EdgeConnectionId {
    std::uint64_t value{0};

    bool operator==(const EdgeConnectionId&) const = default;
};

inline constexpr EdgeConnectionId invalid_edge_connection_id{0};

}

template <>
struct std::hash<realm::edge::EdgeConnectionId> {
    std::size_t operator()(
        const realm::edge::EdgeConnectionId& id) const noexcept {
        return std::hash<std::uint64_t>{}(id.value);
    }
};

namespace realm::edge {

struct EdgeConnectionTransport {
    std::string transport_name;
    network::TransportProtocol protocol{network::TransportProtocol::TlsTcp};
    network::SessionId transport_session_id{network::invalid_session_id};

    bool operator==(const EdgeConnectionTransport&) const = default;
};

enum class SendResult : std::uint8_t {
    Sent,
    UnknownSession,
    SendFailed,
};

struct EdgeConnectionRecord {
    EdgeConnectionTransport primary;
    std::string source;
    bool established{false};
};

struct ClosedEdgeConnection {
    EdgeConnectionId connection_id;
    std::string source;
    bool established{false};
};

class EdgeConnectionTable final {
public:
    void register_transport(network::IMessageTransport& transport);

    [[nodiscard]] EdgeConnectionId open(
        std::string_view transport_name,
        network::SessionId transport_session_id,
        std::string source);

    [[nodiscard]] bool update_source(
        EdgeConnectionId connection_id, std::string source);

    [[nodiscard]] bool establish(EdgeConnectionId connection_id);

    [[nodiscard]] std::optional<EdgeConnectionId> find(
        std::string_view transport_name,
        network::SessionId transport_session_id) const;

    [[nodiscard]] std::optional<EdgeConnectionRecord> record(
        EdgeConnectionId connection_id) const;

    [[nodiscard]] std::optional<ClosedEdgeConnection> on_transport_closed(
        std::string_view transport_name,
        network::SessionId transport_session_id);

    [[nodiscard]] SendResult send(
        EdgeConnectionId connection_id, std::span<const std::byte> payload);

    [[nodiscard]] std::optional<ClosedEdgeConnection> close(
        EdgeConnectionId connection_id);

private:
    using Table = std::unordered_map<EdgeConnectionId, EdgeConnectionRecord>;

    [[nodiscard]] network::IMessageTransport* find_transport(
        std::string_view transport_name) const;
    void erase(Table::iterator session);

    std::unordered_map<std::string, network::IMessageTransport*> transports_;
    Table connections_;
    std::unordered_map<
        std::string,
        std::unordered_map<network::SessionId, EdgeConnectionId>>
        by_transport_;
    EdgeConnectionId next_connection_id_{invalid_edge_connection_id.value + 1};
};

}
