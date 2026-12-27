#pragma once

#include "realmmesh/network/core/byte_buffer.hpp"
#include "realmmesh/network/http/http1_parser.hpp"
#include "realmmesh/network/http/http1_response.hpp"
#include "realmmesh/network/reactor/event_loop.hpp"
#include "realmmesh/network/tcp/tcp_listener.hpp"
#include "realmmesh/network/tls/tls_connection.hpp"
#include "realmmesh/network/tls/tls_server_context.hpp"
#include "realmmesh/network/transport/transport_config.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>

namespace realm::network {

struct HttpServerConfig final {
    TransportConfig::TlsServerIdentity tls_identity;
    std::size_t max_head_bytes{Http1Parser::default_max_head_bytes};
    std::size_t max_body_bytes{Http1Parser::default_max_body_bytes};
    std::size_t max_pending_output_bytes{64 * 1024};
    std::size_t max_connections{1024};
    std::chrono::milliseconds parse_timeout{15000};
    std::chrono::milliseconds idle_timeout{60000};
    int listen_backlog{TcpListener::default_backlog};
};

using HttpHandler = std::function<Http1Response(const Http1Request&)>;

using HttpResponseToken = std::uint64_t;
struct HttpDeferred final {};
using HttpHandlerResult = std::variant<Http1Response, HttpDeferred>;
using HttpDeferringHandler =
    std::function<HttpHandlerResult(const Http1Request&, HttpResponseToken)>;

class HttpServer final {
public:
    HttpServer(
        std::string_view address,
        std::uint16_t port,
        HttpServerConfig config,
        HttpHandler handler);
    HttpServer(
        std::string_view address,
        std::uint16_t port,
        HttpServerConfig config,
        HttpDeferringHandler handler);
    ~HttpServer();

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    [[nodiscard]] std::uint16_t local_port() const noexcept;

    void poll_once(std::chrono::milliseconds timeout, std::size_t max_rounds = 1);

    bool complete(HttpResponseToken token, Http1Response response);

private:
    struct Connection {
        TlsConnection connection;
        Http1Parser parser;
        ByteBuffer input;
        std::chrono::steady_clock::time_point last_activity;
        std::chrono::steady_clock::time_point parse_started_at;
        bool handshake_complete{false};
        bool close_after_flush{false};
        bool parse_in_progress{false};
        std::optional<HttpResponseToken> awaiting;
        bool awaiting_keep_alive{true};
        bool peer_closed{false};
        bool registered{true};
        TlsIoState io_need{TlsIoState::WantRead};
    };

    void accept_connections();
    void service_connection(Connection& connection, const ReadyEvent& ready);
    [[nodiscard]] bool parse_and_dispatch(Connection& connection);
    [[nodiscard]] bool dispatch_request(
        Connection& connection,
        Http1Request request);
    [[nodiscard]] bool queue_response(
        Connection& connection,
        const Http1Response& response,
        bool keep_alive);
    void flush_and_settle(Connection& connection, bool writable);
    void reject_and_close(Connection& connection, Http1ParseStatus status);
    void close_connection(Connection& connection);
    void sweep_deadlines();
    void update_interest(Connection& connection);
    [[nodiscard]] std::chrono::steady_clock::time_point connection_deadline(
        const Connection& connection) const;
    [[nodiscard]] std::chrono::milliseconds time_to_earliest_deadline()
        const;

    HttpServerConfig config_;
    HttpDeferringHandler handler_;
    TlsServerContext tls_context_;
    TcpListener listener_;
    std::unique_ptr<IEventLoop> event_loop_;
    std::map<EventLoopHandle, Connection> connections_;
    HttpResponseToken next_token_{1};
    std::unordered_map<HttpResponseToken, EventLoopHandle> awaiting_;
};

}
