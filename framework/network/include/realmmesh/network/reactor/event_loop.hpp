#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

namespace realm::network {

enum class EventInterest : std::uint8_t {
    Read = 1U << 0U,
    Write = 1U << 1U,
};

[[nodiscard]] constexpr EventInterest operator|(
    EventInterest left,
    EventInterest right) noexcept {
    return static_cast<EventInterest>(
        static_cast<std::uint8_t>(left) | static_cast<std::uint8_t>(right));
}

using EventLoopHandle = std::uintptr_t;

[[nodiscard]] constexpr EventLoopHandle to_event_loop_handle(
    int descriptor) noexcept {
    return static_cast<EventLoopHandle>(descriptor);
}

struct ReadyEvent {
    EventLoopHandle handle;
    bool readable;
    bool writable;
    bool peer_closed;
    bool error;
};

class IEventLoop {
public:
    virtual ~IEventLoop() = default;

    virtual void add(EventLoopHandle handle, EventInterest interest) = 0;
    virtual void modify(EventLoopHandle handle, EventInterest interest) = 0;
    virtual void remove(EventLoopHandle handle) = 0;

    [[nodiscard]] virtual std::vector<ReadyEvent> wait(
        std::chrono::milliseconds timeout) = 0;
};

[[nodiscard]] std::unique_ptr<IEventLoop> make_default_event_loop();

}
