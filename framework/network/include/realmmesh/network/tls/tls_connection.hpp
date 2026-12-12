#pragma once

#include "realmmesh/network/codec/length_field_codec.hpp"
#include "realmmesh/network/core/byte_buffer.hpp"
#include "realmmesh/network/tcp/tcp_socket.hpp"

#include <memory>
#include <span>
#include <string>
#include <vector>

typedef struct ssl_st SSL;
typedef struct ssl_ctx_st SSL_CTX;

namespace realm::network {

enum class TlsIoState {
    Ready,
    WantRead,
    WantWrite,
    Closed,
    Failed,
};

enum class ReceiveStatus {
    Open,
    PeerClosed,
    FrameTooLarge,
};

struct ReceiveBatch {
    ReceiveStatus status;
    std::vector<std::vector<std::byte>> frames;
};

struct TlsReceiveBatch {
    TlsIoState state{TlsIoState::Ready};
    ReceiveBatch batch{ReceiveStatus::Open, {}};
};

struct TlsStreamBatch {
    TlsIoState state{TlsIoState::Ready};
    ReceiveStatus status{ReceiveStatus::Open};
    std::vector<std::byte> bytes;
};

class TlsConnection final {
public:
    TlsConnection(
        TcpSocket socket,
        SSL_CTX* context,
        std::size_t max_payload_size,
        std::size_t max_pending_output_bytes);

    TlsConnection(const TlsConnection&) = delete;
    TlsConnection& operator=(const TlsConnection&) = delete;
    TlsConnection(TlsConnection&&) noexcept = default;
    TlsConnection& operator=(TlsConnection&&) noexcept = default;

    [[nodiscard]] int native_handle() const noexcept;
    [[nodiscard]] TlsIoState accept_handshake();
    [[nodiscard]] std::string verified_client_identity(
        const std::vector<std::string>& allowed) const;
    [[nodiscard]] TlsReceiveBatch receive_frames(std::size_t max_read_bytes = 0);
    [[nodiscard]] bool has_pending_input() const noexcept;
    [[nodiscard]] TlsStreamBatch receive_stream();
    [[nodiscard]] bool queue_frame(std::span<const std::byte> payload);
    [[nodiscard]] bool queue_bytes(std::span<const std::byte> payload);
    [[nodiscard]] TlsIoState flush_output();
    [[nodiscard]] bool has_pending_output() const noexcept;

private:
    struct Deleter {
        void operator()(SSL* ssl) const noexcept;
    };

    [[nodiscard]] bool decode_available(ReceiveBatch& batch);
    [[nodiscard]] bool fits_pending_output(std::size_t payload_size)
        const noexcept;
    [[nodiscard]] static TlsIoState classify_result(SSL* ssl, int result);

    TcpSocket socket_;
    std::unique_ptr<SSL, Deleter> ssl_;
    LengthFieldCodec codec_;
    std::size_t max_pending_output_bytes_;
    ByteBuffer input_;
    ByteBuffer output_;
    // WANT_READ/WANT_WRITE 后按同一长度重试，不并入后来排队的字节。
    std::size_t retry_write_bytes_{0};
};

}
