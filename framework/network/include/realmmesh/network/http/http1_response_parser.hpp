#pragma once

#include "realmmesh/network/core/byte_buffer.hpp"
#include "realmmesh/network/http/http1_response.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace realm::network {

enum class Http1ResponseParseStatus {
    NeedMoreData,
    ResponseReady,
    BadResponse,
    PayloadTooLarge,
    HeadersTooLarge,
    VersionNotSupported,
};

struct Http1ResponseParseResult final {
    Http1ResponseParseStatus status{Http1ResponseParseStatus::NeedMoreData};
    std::optional<Http1Response> response;
};

class Http1ResponseParser final {
public:
    static constexpr std::size_t default_max_head_bytes = 8 * 1024;
    static constexpr std::size_t default_max_body_bytes = 1024 * 1024;

    Http1ResponseParser(
        std::size_t max_head_bytes = default_max_head_bytes,
        std::size_t max_body_bytes = default_max_body_bytes);

    [[nodiscard]] Http1ResponseParseResult try_parse(ByteBuffer& buffer);

private:
    enum class Phase { Head, Body };

    [[nodiscard]] Http1ResponseParseResult consume_body(ByteBuffer& buffer);

    Phase phase_{Phase::Head};
    std::size_t max_head_bytes_;
    std::size_t max_body_bytes_;
    std::uint64_t body_remaining_{0};
    Http1Response pending_response_;
};

}
