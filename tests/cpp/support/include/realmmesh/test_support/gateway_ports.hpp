#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace realm::test_support {

inline void set_gateway_listener_ports(std::string& config, std::uint16_t tls_port) {
    const auto set_port = [&](std::string_view protocol, std::uint16_t port) {
        constexpr std::string_view field = "listen_port = 8000,";
        const auto start = config.find(protocol);
        const auto end = config.find('}', start);
        const auto at = config.find(field, start);
        if (end == std::string::npos || at >= end)
            throw std::runtime_error("missing Gateway listener for " + std::string(protocol));
        config.replace(at, field.size(), "listen_port = " + std::to_string(port) + ",");
    };
    set_port(R"(protocol = "quic")", 0);
    set_port(R"(protocol = "tls_tcp")", tls_port);
}

}
