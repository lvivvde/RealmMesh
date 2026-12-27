#pragma once

#include "realmmesh/game/common/identity_token.hpp"
#include "realmmesh/game/queue/queue_ticketing.hpp"
#include "realmmesh/network/http/http1_parser.hpp"
#include "realmmesh/network/http/http1_response.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <variant>

namespace realm::observability {
class MetricsRegistry;
}

namespace realm::game::queue {

class QueueHandler final {
public:
    using Clock = std::function<std::chrono::system_clock::time_point()>;

    static constexpr int error_invalid_request = 1000;
    static constexpr int error_invalid_credentials = 1001;
    static constexpr int error_invalid_number = 2001;
    static constexpr int error_issuance_unavailable = 2002;

    QueueHandler(
        QueueTicketing& ticketing,
        const common::IdentityTokenCodec& identity_codec,
        Clock clock,
        std::string_view identity_issuer,
        observability::MetricsRegistry* metrics = nullptr);

    [[nodiscard]] network::Http1Response handle(
        const network::Http1Request& request) const;

    using Prepared = std::variant<network::Http1Response, common::IdentityClaims>;
    [[nodiscard]] Prepared prepare(const network::Http1Request& request) const;
    [[nodiscard]] static network::Http1Response issue_response(
        const IssuedQueueTicket& issued);
    [[nodiscard]] static network::Http1Response invalid_identity();

private:
    QueueTicketing* ticketing_;
    const common::IdentityTokenCodec* identity_codec_;
    Clock clock_;
    std::string identity_issuer_;
    observability::MetricsRegistry* metrics_{nullptr};
};

}
