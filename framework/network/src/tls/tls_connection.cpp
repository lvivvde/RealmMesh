#include "realmmesh/network/tls/tls_connection.hpp"

#include "client_identity.hpp"

#include <openssl/err.h>
#include <openssl/ssl.h>

#include <algorithm>
#include <array>
#include <stdexcept>

namespace realm::network {

TlsConnection::TlsConnection(
    TcpSocket socket,
    SSL_CTX* context,
    std::size_t max_payload_size,
    std::size_t max_pending_output_bytes)
    : socket_(std::move(socket)),
      ssl_(SSL_new(context)),
      codec_(max_payload_size),
      max_pending_output_bytes_(max_pending_output_bytes) {
    if (!ssl_) {
        throw std::runtime_error("SSL_new failed");
    }
    if (max_pending_output_bytes_ == 0) {
        throw std::invalid_argument("TLS/TCP output high watermark must be positive");
    }
    if (SSL_set_fd(ssl_.get(), socket_.native_handle()) != 1) {
        throw std::runtime_error("SSL_set_fd failed");
    }
    SSL_set_accept_state(ssl_.get());
    // ByteBuffer 追加可能重分配；重试仍保持原消息字节及长度。
    SSL_set_mode(ssl_.get(), SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
}

void TlsConnection::Deleter::operator()(SSL* ssl) const noexcept {
    SSL_free(ssl);
}

int TlsConnection::native_handle() const noexcept {
    return socket_.native_handle();
}

TlsIoState TlsConnection::accept_handshake() {
    ERR_clear_error();
    const int result = SSL_accept(ssl_.get());
    if (result != 1) {
        return classify_result(ssl_.get(), result);
    }
    const unsigned char* selected_alpn = nullptr;
    unsigned int selected_alpn_size = 0;
    SSL_get0_alpn_selected(ssl_.get(), &selected_alpn, &selected_alpn_size);
    return selected_alpn_size == 0U ? TlsIoState::Failed : TlsIoState::Ready;
}

bool TlsConnection::has_pending_input() const noexcept {
    return SSL_has_pending(ssl_.get()) == 1;
}

std::string TlsConnection::verified_client_identity(
    const std::vector<std::string>& allowed) const {
    if (allowed.empty() || SSL_get_verify_result(ssl_.get()) != X509_V_OK)
        return {};
    return std::string(
        match_client_identity(SSL_get0_peer_certificate(ssl_.get()), allowed));
}

TlsReceiveBatch TlsConnection::receive_frames(std::size_t max_read_bytes) {
    TlsReceiveBatch result;
    std::size_t total_read = 0;
    std::array<std::byte, 8192> receive_buffer{};
    while (true) {
        if (max_read_bytes != 0 && total_read >= max_read_bytes) {
            result.state = TlsIoState::WantRead;
            return result;
        }
        const auto remaining = max_read_bytes == 0 ? receive_buffer.size() :
            std::min(receive_buffer.size(), max_read_bytes - total_read);
        std::size_t received = 0;
        ERR_clear_error();
        const int status = SSL_read_ex(
            ssl_.get(), receive_buffer.data(), remaining, &received);
        if (status == 1) {
            total_read += received;
            input_.append(std::span<const std::byte>{receive_buffer.data(), received});
            if (!decode_available(result.batch)) {
                result.state = TlsIoState::Failed;
                return result;
            }
            continue;
        }
        result.state = classify_result(ssl_.get(), status);
        if (result.state == TlsIoState::Closed) {
            result.batch.status = ReceiveStatus::PeerClosed;
        }
        return result;
    }
}

TlsStreamBatch TlsConnection::receive_stream() {
    TlsStreamBatch result;
    std::array<std::byte, 8192> receive_buffer{};
    while (true) {
        std::size_t received = 0;
        ERR_clear_error();
        const int status = SSL_read_ex(
            ssl_.get(), receive_buffer.data(), receive_buffer.size(), &received);
        if (status == 1) {
            result.bytes.insert(
                result.bytes.end(),
                receive_buffer.begin(),
                receive_buffer.begin() +
                    static_cast<std::ptrdiff_t>(received));
            continue;
        }
        result.state = classify_result(ssl_.get(), status);
        if (result.state == TlsIoState::Closed) {
            result.status = ReceiveStatus::PeerClosed;
        }
        return result;
    }
}

bool TlsConnection::fits_pending_output(std::size_t payload_size) const noexcept {
    const auto available = max_pending_output_bytes_ -
                           std::min(max_pending_output_bytes_, output_.readable_bytes());
    return payload_size <= available;
}

bool TlsConnection::queue_frame(std::span<const std::byte> payload) {
    const auto frame = codec_.encode(payload);
    if (!fits_pending_output(frame.size())) {
        return false;
    }
    output_.append(frame);
    return true;
}

bool TlsConnection::queue_bytes(std::span<const std::byte> payload) {
    if (!fits_pending_output(payload.size())) {
        return false;
    }
    output_.append(payload);
    return true;
}

TlsIoState TlsConnection::flush_output() {
    while (!output_.empty()) {
        const auto pending = output_.readable_data();
        if (retry_write_bytes_ == 0) retry_write_bytes_ = pending.size();
        std::size_t written = 0;
        ERR_clear_error();
        const int result = SSL_write_ex(
            ssl_.get(), pending.data(), retry_write_bytes_, &written);
        if (result == 1) {
            retry_write_bytes_ = 0;
            output_.consume(written);
            continue;
        }
        return classify_result(ssl_.get(), result);
    }
    return TlsIoState::Ready;
}

bool TlsConnection::has_pending_output() const noexcept {
    return !output_.empty();
}

bool TlsConnection::decode_available(ReceiveBatch& batch) {
    while (true) {
        auto decoded = codec_.try_decode(input_);
        switch (decoded.status) {
        case DecodeStatus::FrameReady:
            batch.frames.push_back(std::move(decoded.payload));
            break;
        case DecodeStatus::NeedMoreData:
            return true;
        case DecodeStatus::FrameTooLarge:
            batch.status = ReceiveStatus::FrameTooLarge;
            return false;
        }
    }
}

// SSL_get_error 先看本线程的 OpenSSL 错误队列:队列里若残留别的连接失败时
// 留下的条目,健康连接的 WANT_READ 也会被判成致命。故每个 SSL I/O 调用前
// 都先 ERR_clear_error(),让这里只看到本次调用的结果。
TlsIoState TlsConnection::classify_result(SSL* ssl, int result) {
    switch (SSL_get_error(ssl, result)) {
    case SSL_ERROR_WANT_READ:
        return TlsIoState::WantRead;
    case SSL_ERROR_WANT_WRITE:
        return TlsIoState::WantWrite;
    case SSL_ERROR_ZERO_RETURN:
        return TlsIoState::Closed;
    default:
        return TlsIoState::Failed;
    }
}

}  // namespace realm::network
