#pragma once

#include "realmmesh/network/transport/message_transport.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace realm::network {

inline constexpr std::string_view kEdgeAlpn = "realmmesh-edge/1";

struct TransportConfig {
    struct TlsServerIdentity {
        std::string certificate_chain_file;
        std::string private_key_file;
        std::string alpn{kEdgeAlpn};
        std::string client_ca_file;
        std::vector<std::string> allowed_client_identities;
    };

    std::string name;
    TransportProtocol protocol{TransportProtocol::TlsTcp};
    bool enabled{true};
    std::string listen_address{"0.0.0.0"};
    std::uint16_t listen_port{0};
    std::size_t max_sessions{1024};
    std::size_t max_payload_size{64 * 1024};
    std::size_t max_pending_output_bytes{4 * 1024 * 1024};
    // 0 保持原有读取策略；非零时限制每连接每轮解密读取字节数。
    std::size_t max_receive_batch_bytes{0};
    std::optional<TlsServerIdentity> tls;
    std::chrono::milliseconds handshake_timeout{3'000};
    std::chrono::milliseconds idle_timeout{30'000};
};

}
