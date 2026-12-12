#pragma once

#include "realmmesh/concurrency/bounded_queue.hpp"
#include "realmmesh/edge/edge_connection_table.hpp"
#include "realmmesh/edge/edge_event.hpp"
#include "realmmesh/edge/edge_runtime_options.hpp"
#include "realmmesh/edge/edge_source_address.hpp"
#include "realmmesh/network/transport/message_transport.hpp"
#include "realmmesh/network/transport/transport_config.hpp"
#include "realmmesh/observability/logger.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace realm::edge {

enum class QueueResult : std::uint8_t {
    Queued,
    Full,
    Stopped,
};

struct EdgeRuntimeStats {
    std::uint64_t overload_disconnects{0};
    std::uint64_t rejected_outbound_commands{0};
    std::uint64_t unknown_session_commands{0};
    std::uint64_t successful_deliveries{0};
    std::uint64_t failed_deliveries{0};
    std::uint64_t invalid_source_disconnects{0};
};

class EdgeRuntime final {
public:
    EdgeRuntime(
        const std::vector<network::TransportConfig>& transports,
        EdgeRuntimeOptions options,
        EdgeSourceConfig source_config = {},
        observability::Logger* logger = nullptr);
    EdgeRuntime(
        std::vector<std::unique_ptr<network::IMessageTransport>> transports,
        EdgeRuntimeOptions options);
    EdgeRuntime(
        std::vector<std::unique_ptr<network::IMessageTransport>> transports,
        EdgeRuntimeOptions options,
        EdgeSourceConfig source_config);
    ~EdgeRuntime();

    EdgeRuntime(const EdgeRuntime&) = delete;
    EdgeRuntime& operator=(const EdgeRuntime&) = delete;

    void start();
    void stop() noexcept;
    [[nodiscard]] bool running() const noexcept;

    [[nodiscard]] std::uint16_t local_port() const noexcept;
    [[nodiscard]] std::optional<network::TransportEndpoint> local_endpoint(
        std::string_view transport_name) const;
    [[nodiscard]] const std::vector<network::TransportEndpoint>&
    local_endpoints() const noexcept;

    [[nodiscard]] std::optional<EdgeEvent> try_receive();
    [[nodiscard]] std::vector<EdgeEvent> drain_events(
        std::size_t max_events);

    [[nodiscard]] QueueResult try_send(
        EdgeConnectionId connection_id, std::span<const std::byte> payload);
    [[nodiscard]] QueueResult try_accept(
        EdgeConnectionId connection_id, std::span<const std::byte> response);
    [[nodiscard]] QueueResult try_decline(
        EdgeConnectionId connection_id, std::span<const std::byte> response);
    [[nodiscard]] QueueResult try_close(EdgeConnectionId connection_id);
    [[nodiscard]] QueueResult try_reload_credentials();

    [[nodiscard]] EdgeRuntimeStats stats() const noexcept;
    [[nodiscard]] std::optional<std::string> terminal_error() const;

private:
    enum class CommandKind : std::uint8_t {
        Send,
        Accept,
        Decline,
        Close,
        ReloadCredentials,
    };

    struct OutboundCommand {
        CommandKind kind;
        EdgeConnectionId connection_id{invalid_edge_connection_id};
        std::vector<std::byte> payload;
    };

    [[nodiscard]] QueueResult enqueue(OutboundCommand command);
    void io_loop(std::stop_token stop_token) noexcept;
    void process_outbound_commands();
    void process_command(OutboundCommand command);
    [[nodiscard]] bool finish_close(EdgeConnectionId connection_id);
    [[nodiscard]] std::vector<EdgeEvent> poll_events(
        std::chrono::milliseconds timeout);
    void publish_event(EdgeEvent event);

    std::vector<std::unique_ptr<network::IMessageTransport>> transports_;
    EdgeConnectionTable connections_;
    EdgeRuntimeOptions options_;
    EdgeSourceNormalizer source_normalizer_;
    std::uint16_t local_port_{0};
    std::vector<network::TransportEndpoint> local_endpoints_;
    concurrency::BoundedQueue<EdgeEvent> inbound_;
    concurrency::BoundedQueue<OutboundCommand> outbound_;
    std::jthread io_thread_;
    std::atomic_bool running_{false};
    std::atomic_uint64_t overload_disconnects_{0};
    std::atomic_uint64_t rejected_outbound_commands_{0};
    std::atomic_uint64_t unknown_session_commands_{0};
    std::atomic_uint64_t successful_deliveries_{0};
    std::atomic_uint64_t failed_deliveries_{0};
    std::atomic_uint64_t invalid_source_disconnects_{0};
    mutable std::mutex terminal_error_mutex_;
    std::optional<std::string> terminal_error_;
};

}
