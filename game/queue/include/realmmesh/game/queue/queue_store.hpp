#pragma once

#include "realmmesh/cluster/etcd_service_registry.hpp"
#include "realmmesh/game/queue/queue_core.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

namespace realm::game::queue {

enum class QueueIssueStatus {
    Issued,
    Recovered,
    Unavailable,
};

struct QueueIssueRequest final {
    std::string identity_jti;
    std::chrono::system_clock::time_point issued_at;
    std::chrono::system_clock::time_point identity_expires_at;
    QueueSnapshot snapshot;
};

struct QueueIssueResult final {
    QueueIssueStatus status{QueueIssueStatus::Unavailable};
    std::uint64_t number{0};
    std::chrono::system_clock::time_point issued_at;
    QueueSnapshot snapshot;
};

class QueueStateStore {
public:
    virtual ~QueueStateStore() = default;

    [[nodiscard]] virtual std::optional<BudgetAggregate> refresh_budgets() const = 0;

    [[nodiscard]] virtual std::optional<QueueSnapshot> load_snapshot() const = 0;

    [[nodiscard]] virtual QueueIssueResult issue_or_recover(
        const QueueIssueRequest& request) const = 0;

    [[nodiscard]] virtual bool save_snapshot(
        const QueueSnapshot& snapshot, std::int64_t updated_at_seconds) const = 0;
};

class EtcdQueueStore final : public QueueStateStore {
public:
    struct Options {
        std::string budget_prefix{"/realmmesh/budgets/service"};
        std::string snapshot_key{"/realmmesh/queue/snapshot"};
        std::string issuance_prefix{"/realmmesh/queue/issuance"};
    };

    EtcdQueueStore(
        Options options, std::shared_ptr<cluster::IEtcdHttpClient> client);

    [[nodiscard]] std::optional<BudgetAggregate> refresh_budgets() const override;
    [[nodiscard]] std::optional<QueueSnapshot> load_snapshot() const override;
    [[nodiscard]] QueueIssueResult issue_or_recover(
        const QueueIssueRequest& request) const override;
    [[nodiscard]] bool save_snapshot(
        const QueueSnapshot& snapshot, std::int64_t updated_at_seconds) const override;

private:
    Options options_;
    std::shared_ptr<cluster::IEtcdHttpClient> client_;
    mutable std::unordered_map<std::int64_t, std::int64_t> issuance_leases_;
    mutable bool issuance_state_uncertain_{false};
};

}
