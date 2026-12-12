#include "realmmesh/game/queue/queue_service.hpp"

#include "realmmesh/game/common/admission_security_config.hpp"
#include "realmmesh/network/http/http_server.hpp"
#include "realmmesh/observability/logger.hpp"
#include "realmmesh/observability/metrics_registry.hpp"

#include <chrono>
#include <utility>

namespace realm::game::queue {

QueueService::QueueService(
    QueueConfig config,
    observability::MetricsRegistry* metrics)
    : config_(std::move(config)), metrics_(metrics) {
    store_ = std::make_shared<EtcdQueueStore>(
        EtcdQueueStore::Options{
            .budget_prefix = config_.budget_prefix,
            .snapshot_key = config_.snapshot_key,
            .issuance_prefix = config_.issuance_prefix,
        },
        cluster::make_etcd_http_client(
            config_.etcd_endpoint, std::chrono::milliseconds{500}));
}

QueueService::QueueService(
    QueueConfig config,
    std::shared_ptr<QueueStateStore> store,
    observability::MetricsRegistry* metrics)
    : config_(std::move(config)),
      metrics_(metrics),
      store_(std::move(store)) {}

QueueService::~QueueService() = default;

void QueueService::start(observability::Logger* logger) {
    const auto queue_seed = common::seed_from_environment(
        "REALMMESH_QUEUE_NUMBER_KEY_SEED");
    const auto grant_seed = common::seed_from_environment(
        "REALMMESH_ADMISSION_GRANT_KEY_SEED");
    const common::QueueNumberV2SigningKey queue_key{
        .kid = config_.queue_number_kid, .seed = queue_seed};
    const common::AdmissionGrantSigningKey grant_key{
        .kid = config_.admission_grant_kid, .seed = grant_seed};
    common::QueueAdmissionSecurityConfig security{
        .active_queue_number_key = queue_key,
        .queue_number_verification_keys = {{
            .kid = config_.queue_number_kid,
            .public_key = common::ed25519_public_key_from_seed(queue_seed)}},
        .active_admission_grant_key = grant_key,
        .admission_grant_verification_keys = {{
            .kid = config_.admission_grant_kid,
            .public_key = common::ed25519_public_key_from_seed(grant_seed)}},
        .queue_number_ttl = config_.queued_number_ttl,
        .admission_grant = {.issuer = config_.admission_grant_issuer,
                            .deployment_id = config_.deployment_id,
                            .grant_window = config_.admit_grace},
    };
    security.validate();
    number_codec_ = std::make_unique<common::QueueNumberV2Codec>(
        *security.active_queue_number_key,
        security.queue_number_verification_keys,
        security.queue_number_ttl);
    admission_grant_issuer_ = std::make_unique<common::AdmissionGrantIssuer>(
        *security.active_admission_grant_key, security.admission_grant);
    identity_codec_ = std::make_unique<common::IdentityTokenCodec>(
        common::seed_from_environment("REALMMESH_IDENTITY_KEY_SEED"),
        config_.identity_kid);
    core_ = std::make_unique<QueueCore>(
        config_.release_step, queue_rate_window, config_.admit_grace);
    ticketing_ = std::make_unique<QueueTicketing>(
        *core_, *store_, *number_codec_, *admission_grant_issuer_);
    handler_ = std::make_unique<QueueHandler>(
        *ticketing_,
        *identity_codec_,
        [] { return std::chrono::system_clock::now(); },
        config_.identity_issuer,
        metrics_);

    if (const auto snapshot = store_->load_snapshot(); snapshot.has_value()) {
        core_->restore(*snapshot);
        if (logger != nullptr) {
            static_cast<void>(logger->info(
                "queue_snapshot_restored",
                "queue state restored from snapshot",
                {observability::field(
                     "released_number",
                     static_cast<std::int64_t>(snapshot->released_number)),
                 observability::field(
                     "next_number",
                     static_cast<std::int64_t>(snapshot->next_number))}));
        }
    }

    network::HttpServerConfig http_config;
    http_config.tls_identity = config_.tls;
    server_ = std::make_unique<network::HttpServer>(
        config_.listen_address, config_.listen_port, http_config,
        [this](const network::Http1Request& request) {
            return handler_->handle(request);
        });
    endpoints_ = {network::TransportEndpoint{
        .name = "https",
        .protocol = network::TransportProtocol::TlsTcp,
        .address = config_.listen_address,
        .port = server_->local_port()}};
    const auto now = std::chrono::steady_clock::now();
    next_budget_poll_ = now + config_.budget_interval;
    next_release_ = now + config_.release_interval;

    if (logger != nullptr) {
        static_cast<void>(logger->info(
            "listener_started",
            "queue listener started",
            {observability::field("listen_address", config_.listen_address),
             observability::field("listen_port", server_->local_port()),
             observability::field(
                 "transport",
                 network::to_string(network::TransportProtocol::TlsTcp)),
             observability::field("transport_name", std::string("https"))}));
        static_cast<void>(logger->info("service_started", "queue service started"));
    }
}

void QueueService::stop() {
    server_.reset();
    handler_.reset();
    ticketing_.reset();
    core_.reset();
    number_codec_.reset();
    admission_grant_issuer_.reset();
    identity_codec_.reset();
    budgets_.reset();
    endpoints_.clear();
}

void QueueService::release_frame() {
    const auto now = std::chrono::system_clock::now();
    const auto before = core_->snapshot(now);
    const auto released =
        core_->release_batch(budgets_.value_or(BudgetAggregate{}), now);
    if (released == 0) {
        return;
    }
    bool saved = false;
    try {
        saved = store_->save_snapshot(
            core_->snapshot(now),
            std::chrono::duration_cast<std::chrono::seconds>(
                now.time_since_epoch())
                .count());
    } catch (...) {
        core_->restore(before, now);
        throw;
    }
    if (!saved) {
        core_->restore(before, now);
        return;
    }
    if (metrics_ != nullptr) {
        metrics_->counter_add("admit_batches_total");
    }
}

void QueueService::publish_metrics() {
    if (metrics_ == nullptr) {
        return;
    }
    const auto issued = core_->next_number() - 1;
    const auto released = core_->released_number();
    metrics_->counter_set(
        "tickets_issued_total", static_cast<double>(issued));
    metrics_->gauge_set(
        "released_number", static_cast<double>(released));
    metrics_->gauge_set(
        "admit_rate",
        static_cast<double>(core_->admit_rate(std::chrono::system_clock::now())));
    metrics_->gauge_set(
        "queue_length_est", static_cast<double>(issued - released));
}

void QueueService::tick() {
    if (server_ == nullptr) {
        return;
    }
    server_->poll_once(std::chrono::milliseconds(2));
    const auto now = std::chrono::steady_clock::now();
    if (now >= next_budget_poll_) {
        next_budget_poll_ = now + config_.budget_interval;
        budgets_ = store_->refresh_budgets();
    }
    if (now >= next_release_) {
        next_release_ = now + config_.release_interval;
        release_frame();
    }
    publish_metrics();
}

bool QueueService::running() const noexcept {
    return server_ != nullptr;
}

const std::vector<network::TransportEndpoint>&
QueueService::local_endpoints() const noexcept {
    return endpoints_;
}

}
