#pragma once

#include "realmmesh/network/core/byte_buffer.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace realm::network {

enum class Http1ParseStatus {
    NeedMoreData,
    RequestReady,
    BadRequest,
    PayloadTooLarge,
    HeadersTooLarge,
    VersionNotSupported,
};

struct Http1Request final {
    std::string method;
    std::string target;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;

    [[nodiscard]] const std::string* header(std::string_view name) const;
    [[nodiscard]] bool wants_keep_alive() const;
};

struct Http1ParseResult final {
    Http1ParseStatus status{Http1ParseStatus::NeedMoreData};
    std::optional<Http1Request> request;
};

class Http1Parser final {
public:
    static constexpr std::size_t default_max_head_bytes = 8 * 1024;
    static constexpr std::size_t default_max_body_bytes = 16 * 1024;

    Http1Parser(
        std::size_t max_head_bytes = default_max_head_bytes,
        std::size_t max_body_bytes = default_max_body_bytes);

    [[nodiscard]] Http1ParseResult try_parse(ByteBuffer& buffer);

    [[nodiscard]] std::size_t max_input_bytes() const noexcept;

private:
    enum class Phase { Head, Body };

    [[nodiscard]] Http1ParseResult consume_body(ByteBuffer& buffer);

    Phase phase_{Phase::Head};
    std::size_t max_head_bytes_;
    std::size_t max_body_bytes_;
    std::uint64_t body_remaining_{0};
    Http1Request pending_request_;
};

}
