#include "realmmesh/game/queue/queue_service.hpp"

#include "realmmesh/concurrency/bounded_work_pool.hpp"
#include "realmmesh/game/common/admission_security_config.hpp"
#include "realmmesh/network/http/http_server.hpp"
#include "realmmesh/observability/logger.hpp"
#include "realmmesh/observability/metrics_registry.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <deque>
#include <stdexcept>
#include <utility>

namespace realm::game::queue {

struct QueueService::Issuance {
    struct Request {
        network::HttpResponseToken token;
        common::IdentityClaims identity;
        std::chrono::steady_clock::time_point deadline;
        QueueIssueReceipt receipt{};
    };

    struct Result {
        std::deque<Request> requests;
        QueueSnapshot snapshot;
        std::size_t committed_batches{0};
        bool uncertain{false};
    };

    [[nodiscard]] std::size_t size() const { return pending.size() + writing; }

    [[nodiscard]] network::HttpHandlerResult enqueue(
        QueueHandler::Prepared result, network::HttpResponseToken token) {
        if (auto* response = std::get_if<network::Http1Response>(&result)) {
            return std::move(*response);
        }
        if (blocked || size() >= capacity) return QueueHandler::issue_response({});
        pending.push_back({token,
                           std::get<common::IdentityClaims>(std::move(result)),
                           std::chrono::steady_clock::now() + max_wait});
        return network::HttpDeferred{};
    }

    void expire(network::HttpServer& server) {
        const auto now = std::chrono::steady_clock::now();
        while (!pending.empty() && (blocked || pending.front().deadline <= now)) {
            const auto token = pending.front().token;
            const bool expired =
                pending.front().identity.expires_at <= std::chrono::system_clock::now();
            pending.pop_front();
            server.complete(token, expired ? QueueHandler::invalid_identity()
                                           : QueueHandler::issue_response({}));
        }
    }

    [[nodiscard]] static Result commit(
        QueueStateStore& store, Result result) noexcept {
        try {
            std::vector<QueueIssueIdentity> identities;
            identities.reserve(queue_issue_batch_limit);
            std::array<Request*, queue_issue_batch_limit> positions{};
            auto next = result.requests.begin();
            while (next != result.requests.end()) {
                identities.clear();
                const auto started = std::chrono::steady_clock::now();
                const auto now = std::chrono::system_clock::now();
                while (next != result.requests.end() &&
                       identities.size() < queue_issue_batch_limit) {
                    auto& request = *next++;
                    if (request.deadline <= started ||
                        request.identity.expires_at <= now) continue;
                    positions[identities.size()] = &request;
                    identities.push_back(
                        {request.identity.jti, request.identity.expires_at});
                }
                if (identities.empty()) break;
                auto batch = store.issue_batch(identities, now, result.snapshot);
                if (!batch) {
                    result.uncertain = store.issuance_blocked();
                    break;
                }
                if (batch->receipts.size() != identities.size()) {
                    result.uncertain = true;
                    break;
                }
                for (std::size_t i = 0; i < identities.size(); ++i) {
                    positions[i]->receipt = batch->receipts[i];
                }
                result.snapshot = std::move(batch->snapshot);
                ++result.committed_batches;
            }
        } catch (...) {
            result.uncertain = true;
        }
        return result;
    }

    void submit(const std::shared_ptr<QueueStateStore>& store, QueueCore& core) {
        if (pending.empty()) return;
        Result work{std::exchange(pending, {}),
                    core.snapshot(std::chrono::system_clock::now())};
        writing = work.requests.size();
        const auto submitted = worker.try_submit(
            1, [store, work = std::move(work)]() mutable noexcept {
                return commit(*store, std::move(work));
            });
        if (submitted != concurrency::WorkSubmitResult::Submitted) {
            throw std::logic_error("queue writer not idle");
        }
    }

    static constexpr std::size_t capacity = 256;
    static constexpr auto max_wait = std::chrono::seconds{2};
    std::deque<Request> pending;
    std::size_t writing{0};
    bool blocked{false};
    concurrency::BoundedWorkPool<Result> worker{1, 1};
};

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
    http_config.listen_backlog = static_cast<int>(Issuance::capacity);
    issuance_ = std::make_unique<Issuance>();
    server_ = std::make_unique<network::HttpServer>(
        config_.listen_address, config_.listen_port, http_config,
        [this](const network::Http1Request& request,
               network::HttpResponseToken token) {
            return issuance_->enqueue(handler_->prepare(request), token);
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
    issuance_.reset();
    handler_.reset();
    ticketing_.reset();
    core_.reset();
    number_codec_.reset();
    admission_grant_issuer_.reset();
    identity_codec_.reset();
    budgets_.reset();
    endpoints_.clear();
}

std::size_t QueueService::complete_issuance() {
    if (issuance_->writing == 0) return 0;
    auto done = issuance_->worker.drain(1);
    if (done.empty()) return 0;
    const auto& result = done.front().result;
    issuance_->writing = 0;
    issuance_->blocked = result.uncertain;
    const auto now = std::chrono::system_clock::now();
    if (result.committed_batches != 0) {
        core_->restore(result.snapshot, now);
    }
    const auto progress = ticketing_->progress(now);
    for (const auto& request : result.requests) {
        if (request.identity.expires_at <= now) {
            server_->complete(request.token, QueueHandler::invalid_identity());
            continue;
        }
        IssuedQueueTicket ticket;
        if (request.receipt.status != QueueIssueStatus::Unavailable) {
            ticket = ticketing_->sign_with_progress(
                request.identity, request.receipt, progress);
        }
        server_->complete(request.token, QueueHandler::issue_response(ticket));
    }
    return result.committed_batches;
}

bool QueueService::release_frame() {
    const auto now = std::chrono::system_clock::now();
    const auto before = core_->snapshot(now);
    const auto released =
        core_->release_batch(budgets_.value_or(BudgetAggregate{}), now);
    if (released == 0) {
        return false;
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
    }
    return saved;
}

void QueueService::publish_metrics(std::size_t issued_batches, bool released_batch) {
    if (metrics_ == nullptr) {
        return;
    }
    const auto issued = core_->next_number() - 1;
    const auto released = core_->released_number();
    const auto rate = core_->admit_rate(std::chrono::system_clock::now());
    metrics_->update_scalars(
        {{"tickets_issued_total", static_cast<double>(issued)}},
        {{"issue_in_flight", static_cast<double>(issuance_->size())},
         {"issue_blocked", issuance_->blocked ? 1.0 : 0.0},
         {"released_number", static_cast<double>(released)},
         {"admit_rate", static_cast<double>(rate)},
         {"queue_length_est", static_cast<double>(issued - released)}},
        {{"issue_batches_total", static_cast<double>(issued_batches)},
         {"admit_batches_total", released_batch ? 1.0 : 0.0}});
}

void QueueService::tick() {
    if (server_ == nullptr) {
        return;
    }
    constexpr std::size_t max_event_rounds = 12;
    auto issued_batches = complete_issuance();
    server_->poll_once(std::chrono::milliseconds{2}, max_event_rounds);
    issued_batches += complete_issuance();
    issuance_->expire(*server_);
    if (issuance_->writing != 0 || issuance_->blocked) {
        publish_metrics(issued_batches, false);
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now >= next_budget_poll_) {
        next_budget_poll_ = now + config_.budget_interval;
        budgets_ = store_->refresh_budgets();
    }
    bool released_batch = false;
    if (now >= next_release_) {
        next_release_ = now + config_.release_interval;
        released_batch = release_frame();
    }
    issuance_->submit(store_, *core_);
    publish_metrics(issued_batches, released_batch);
}

bool QueueService::running() const noexcept {
    return server_ != nullptr;
}

const std::vector<network::TransportEndpoint>&
QueueService::local_endpoints() const noexcept {
    return endpoints_;
}

}
