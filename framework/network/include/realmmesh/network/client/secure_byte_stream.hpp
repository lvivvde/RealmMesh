#pragma once


#include "realmmesh/network/transport/message_transport.hpp"

#include <chrono>
#include <cstddef>
#include <optional>
#include <span>

namespace realm::network::client {

using StreamClock = std::chrono::steady_clock;
using StreamDeadline = StreamClock::time_point;

class ISecureByteStream {
public:
    virtual ~ISecureByteStream() = default;

    [[nodiscard]] virtual bool write_all(
        std::span<const std::byte> data,
        StreamDeadline deadline) = 0;

    [[nodiscard]] virtual std::optional<std::size_t> read_some(
        std::span<std::byte> out,
        StreamDeadline deadline) = 0;

    virtual void shutdown() = 0;
};

class ISecureConnection {
public:
    virtual ~ISecureConnection() = default;
    [[nodiscard]] virtual TransportProtocol protocol() const noexcept = 0;

    [[nodiscard]] virtual ISecureByteStream* stream() noexcept {
        return nullptr;
    }
};

}
