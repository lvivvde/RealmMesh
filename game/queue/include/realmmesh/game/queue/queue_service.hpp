#pragma once

#include "realmmesh/game/queue/queue_config.hpp"
#include "realmmesh/game/queue/queue_core.hpp"
#include "realmmesh/game/queue/queue_handler.hpp"
#include "realmmesh/game/queue/queue_store.hpp"
#include "realmmesh/game/common/admission_grant.hpp"
#include "realmmesh/game/common/queue_number_v2.hpp"
#include "realmmesh/game/queue/queue_ticketing.hpp"
#include "realmmesh/network/transport/message_transport.hpp"

#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

namespace realm::network {
class HttpServer;
}

namespace realm::observability {
class Logger;
class MetricsRegistry;
}

namespace realm::game::queue {

class QueueService final {
public:
    explicit QueueService(
        QueueConfig config,
        observability::MetricsRegistry* metrics = nullptr);
    QueueService(
        QueueConfig config,
        std::shared_ptr<QueueStateStore> store,
        observability::MetricsRegistry* metrics = nullptr);
    ~QueueService();

    QueueService(const QueueService&) = delete;
    QueueService& operator=(const QueueService&) = delete;

    void start(observability::Logger* logger = nullptr);
    void stop();

    void tick();

    [[nodiscard]] bool running() const noexcept;
    [[nodiscard]] const std::vector<network::TransportEndpoint>&
    local_endpoints() const noexcept;

private:
    struct Issuance;
    [[nodiscard]] std::size_t complete_issuance();
    [[nodiscard]] bool release_frame();
    void publish_metrics(std::size_t issued_batches, bool released_batch);

    QueueConfig config_;
    observability::MetricsRegistry* metrics_{nullptr};
    std::shared_ptr<QueueStateStore> store_;
    std::unique_ptr<common::IdentityTokenCodec> identity_codec_;
    std::unique_ptr<common::QueueNumberV2Codec> number_codec_;
    std::unique_ptr<common::AdmissionGrantIssuer> admission_grant_issuer_;
    std::unique_ptr<QueueCore> core_;
    std::unique_ptr<QueueTicketing> ticketing_;
    std::unique_ptr<QueueHandler> handler_;
    std::unique_ptr<Issuance> issuance_;
    std::unique_ptr<network::HttpServer> server_;
    std::vector<network::TransportEndpoint> endpoints_;
    std::optional<BudgetAggregate> budgets_;
    std::chrono::steady_clock::time_point next_budget_poll_{};
    std::chrono::steady_clock::time_point next_release_{};
};

}
