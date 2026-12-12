#pragma once

#include "realmmesh/edge/edge_connection_table.hpp"
#include "realmmesh/network/transport/message_transport.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace realm::edge {

enum class EdgeEventKind : std::uint8_t {
    ConnectionOpened,
    MessageReceived,
    ConnectionEstablished,
    ConnectionClosed,
    PeerAddressChanged,
};

struct EdgeEvent {
    EdgeEventKind kind;
    EdgeConnectionId connection_id{invalid_edge_connection_id};
    network::TransportProtocol protocol{network::TransportProtocol::TlsTcp};
    bool established{false};
    std::vector<std::byte> payload;
    std::string source;
    std::string verified_client_identity{};
};

}
