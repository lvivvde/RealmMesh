#pragma once

#include "realmmesh/edge/edge_connection_table.hpp"
#include "realmmesh/edge/edge_event.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>
#include <vector>

namespace realm::edge {
class EdgeRuntime;
}

namespace realm::game::gateway {

enum class PrimaryTransportResult : std::uint8_t {
    Queued,
    Full,
    Stopped,
};

enum class PrimaryTransportCommandKind : std::uint8_t {
    Accept,
    Decline,
    SendHandoff,
    Close,
};

struct PrimaryTransportCommand {
    PrimaryTransportCommandKind kind{PrimaryTransportCommandKind::Close};
    edge::EdgeConnectionId session_id{edge::invalid_edge_connection_id};
    std::vector<std::byte> payload;
};

class GatewayPrimaryTransport {
public:
    virtual ~GatewayPrimaryTransport() = default;

    [[nodiscard]] virtual std::vector<edge::EdgeEvent> drain_events(
        std::size_t max_events) = 0;
    [[nodiscard]] virtual PrimaryTransportResult accept(
        edge::EdgeConnectionId session_id, std::span<const std::byte> response) = 0;
    [[nodiscard]] virtual PrimaryTransportResult decline(
        edge::EdgeConnectionId session_id, std::span<const std::byte> response) = 0;
    [[nodiscard]] virtual PrimaryTransportResult send_handoff(
        edge::EdgeConnectionId session_id, std::span<const std::byte> message) = 0;
    [[nodiscard]] virtual PrimaryTransportResult close(
        edge::EdgeConnectionId session_id) = 0;
};

class EdgeRuntimePrimaryTransport final : public GatewayPrimaryTransport {
public:
    explicit EdgeRuntimePrimaryTransport(edge::EdgeRuntime& runtime)
        : runtime_(&runtime) {}

    [[nodiscard]] std::vector<edge::EdgeEvent> drain_events(
        std::size_t max_events) override;
    [[nodiscard]] PrimaryTransportResult accept(
        edge::EdgeConnectionId session_id,
        std::span<const std::byte> response) override;
    [[nodiscard]] PrimaryTransportResult decline(
        edge::EdgeConnectionId session_id,
        std::span<const std::byte> response) override;
    [[nodiscard]] PrimaryTransportResult send_handoff(
        edge::EdgeConnectionId session_id,
        std::span<const std::byte> message) override;
    [[nodiscard]] PrimaryTransportResult close(
        edge::EdgeConnectionId session_id) override;

private:
    edge::EdgeRuntime* runtime_;
};

class InMemoryGatewayPrimaryTransport final
    : public GatewayPrimaryTransport {
public:
    void push_event(edge::EdgeEvent event);
    void script_result(
        PrimaryTransportCommandKind kind,
        std::deque<PrimaryTransportResult> results);

    [[nodiscard]] const std::vector<PrimaryTransportCommand>& owned_commands()
        const noexcept {
        return owned_commands_;
    }

    [[nodiscard]] std::vector<edge::EdgeEvent> drain_events(
        std::size_t max_events) override;
    [[nodiscard]] PrimaryTransportResult accept(
        edge::EdgeConnectionId session_id,
        std::span<const std::byte> response) override;
    [[nodiscard]] PrimaryTransportResult decline(
        edge::EdgeConnectionId session_id,
        std::span<const std::byte> response) override;
    [[nodiscard]] PrimaryTransportResult send_handoff(
        edge::EdgeConnectionId session_id,
        std::span<const std::byte> message) override;
    [[nodiscard]] PrimaryTransportResult close(
        edge::EdgeConnectionId session_id) override;

private:
    [[nodiscard]] PrimaryTransportResult execute(
        PrimaryTransportCommandKind kind,
        edge::EdgeConnectionId session_id,
        std::span<const std::byte> payload);

    std::deque<edge::EdgeEvent> events_;
    std::array<std::deque<PrimaryTransportResult>, 4> results_;
    std::vector<PrimaryTransportCommand> owned_commands_;
    bool stopped_{false};
};

}
