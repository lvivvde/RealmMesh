#pragma once


#include "realmmesh/network/client/tls_client_stream.hpp"
#include "realmmesh/network/core/byte_buffer.hpp"
#include "realmmesh/network/http/http1_response.hpp"
#include "realmmesh/network/http/http1_response_parser.hpp"

#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>

namespace realm::network::client {

class Http1ClientConnection final {
public:
    [[nodiscard]] static ClientDialResult dial(
        std::string_view host,
        std::uint16_t port,
        const TlsClientOptions& options,
        StreamDeadline deadline,
        std::stop_token stop = {});

    explicit Http1ClientConnection(std::shared_ptr<ISecureByteStream> stream);
    ~Http1ClientConnection();
    Http1ClientConnection(const Http1ClientConnection&) = delete;
    Http1ClientConnection& operator=(const Http1ClientConnection&) = delete;

    [[nodiscard]] std::optional<network::Http1Response> request(
        std::string_view method,
        std::string_view target,
        std::string_view host_header,
        const std::optional<std::string>& bearer,
        std::string_view body,
        StreamDeadline deadline);

private:
    std::shared_ptr<ISecureByteStream> stream_;
    network::Http1ResponseParser parser_;
    network::ByteBuffer pending_;
};

}
