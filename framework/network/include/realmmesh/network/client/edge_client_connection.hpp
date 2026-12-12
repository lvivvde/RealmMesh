#pragma once


#include "realmmesh/network/client/tls_client_stream.hpp"
#include "realmmesh/network/codec/length_field_codec.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace realm::network::client {

inline constexpr std::size_t kMaxEdgeFramePayload = 16 * 1024;

class EdgeClientConnection final {
public:
    [[nodiscard]] static ClientDialResult dial(
        std::string_view host,
        std::uint16_t port,
        const TlsClientOptions& options,
        StreamDeadline deadline,
        std::stop_token stop = {});

    /// 复用已建立的流(竞速胜出的连接);流须已按 realmmesh-edge/1 协商。
    explicit EdgeClientConnection(std::shared_ptr<ISecureByteStream> stream,
                                  std::size_t max_payload = kMaxEdgeFramePayload);
    /// 借用流:不接管所有权,调用方保证流在对象生命周期内存活。兑换口在
    /// 调用期内复用链路竞速出的 Realm 流,正是这种用法。
    explicit EdgeClientConnection(ISecureByteStream& stream);
    ~EdgeClientConnection();
    EdgeClientConnection(const EdgeClientConnection&) = delete;
    EdgeClientConnection& operator=(const EdgeClientConnection&) = delete;

    [[nodiscard]] bool send_frame(std::span<const std::byte> payload,
                                  StreamDeadline deadline);

    [[nodiscard]] std::optional<std::vector<std::byte>> receive_frame(
        StreamDeadline deadline);

private:
    std::shared_ptr<ISecureByteStream> owned_;
    ISecureByteStream* stream_{};
    network::LengthFieldCodec codec_{kMaxEdgeFramePayload};
    std::vector<std::byte> pending_;
};

}
