#pragma once


#include "realmmesh/network/client/secure_byte_stream.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>

namespace realm::network::client {

enum class TlsDialFailure {
    None,
    Resolve,
    Socket,
    Configure,
    Connect,
    ConnectTimeout,
    SslSetup,
    Handshake,
    Cancelled,
};

using TlsDialFailureObserver =
    std::function<void(TlsDialFailure failure, int last_errno)>;

[[nodiscard]] std::string_view tls_dial_failure_name(
    TlsDialFailure failure) noexcept;

struct TlsClientOptions final {
    std::string alpn;
    bool verify_peer{true};
    bool reset_close_on_release{false};
    std::string ca_file;
    std::string certificate_chain_file;
    std::string private_key_file;
    std::string server_identity;
    std::stop_token io_stop{};
};

struct ClientDialResult final {
    std::shared_ptr<ISecureByteStream> stream;
    TlsDialFailure failure{TlsDialFailure::None};
    int last_errno{0};
    long verify_result{0};

    [[nodiscard]] bool ok() const noexcept { return stream != nullptr; }
};

class TlsClientStream final : public ISecureConnection,
                              public ISecureByteStream {
public:
    struct DialResult final {
        std::shared_ptr<TlsClientStream> stream;
        TlsDialFailure failure{TlsDialFailure::None};
        int last_errno{0};
        long verify_result{0};
        bool peer_rejected{false};

        [[nodiscard]] bool ok() const noexcept { return stream != nullptr; }
    };

    [[nodiscard]] static DialResult dial(
        std::string_view host,
        std::uint16_t port,
        const TlsClientOptions& options,
        StreamDeadline deadline,
        std::stop_token stop = {});

    ~TlsClientStream() override;
    TlsClientStream(const TlsClientStream&) = delete;
    TlsClientStream& operator=(const TlsClientStream&) = delete;
    TlsClientStream(TlsClientStream&&) = delete;
    TlsClientStream& operator=(TlsClientStream&&) = delete;

    [[nodiscard]] TransportProtocol protocol() const noexcept override;
    [[nodiscard]] ISecureByteStream* stream() noexcept override;
    [[nodiscard]] const std::string& negotiated_alpn() const noexcept;
    [[nodiscard]] bool peer_rejected() const noexcept;

    [[nodiscard]] bool write_all(
        std::span<const std::byte> data,
        StreamDeadline deadline) override;
    [[nodiscard]] std::optional<std::size_t> read_some(
        std::span<std::byte> out,
        StreamDeadline deadline) override;
    void shutdown() override;

private:
    struct Impl;
    explicit TlsClientStream(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}
