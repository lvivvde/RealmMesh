#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <span>
#include <vector>

namespace realm::game::queue {

struct GatewayBudget {
    std::uint64_t conn_free;
    std::uint64_t fetch_free;
};

struct RealmBudget {
    std::uint64_t conn_free;
};

struct BudgetAggregate {
    std::uint64_t gateway_admission{0};
    std::uint64_t realm_connections{0};

    bool operator==(const BudgetAggregate&) const = default;
};

[[nodiscard]] BudgetAggregate aggregate_budgets(
    std::span<const GatewayBudget> gateways,
    std::span<const RealmBudget> realms);

struct QueueReleaseBatch {
    std::uint64_t first_number{0};
    std::uint64_t last_number{0};
    std::chrono::system_clock::time_point released_at;

    bool operator==(const QueueReleaseBatch&) const = default;
};

struct QueueSnapshot {
    std::uint64_t released_number{0};
    std::uint64_t next_number{1};
    std::uint64_t admit_rate{0};
    std::uint64_t release_batches_pruned_through{0};
    std::vector<QueueReleaseBatch> release_batches;

    bool operator==(const QueueSnapshot&) const = default;

    void validate() const;
};

enum class QueueReleaseStatus {
    NotReleased,
    Eligible,
    Expired,
};

struct QueueReleaseEligibility {
    QueueReleaseStatus status{QueueReleaseStatus::NotReleased};
    std::chrono::system_clock::time_point released_at{};

    bool operator==(const QueueReleaseEligibility&) const = default;
};

inline constexpr std::chrono::seconds queue_rate_window{10};

class QueueCore final {
public:
    explicit QueueCore(
        std::uint64_t release_step,
        std::chrono::seconds rate_window = queue_rate_window,
        std::chrono::seconds grant_window = std::chrono::seconds{300});

    [[nodiscard]] std::uint64_t released_number() const noexcept;
    [[nodiscard]] std::uint64_t next_number() const noexcept;

    [[nodiscard]] std::uint64_t admit_rate(
        std::chrono::system_clock::time_point now) const noexcept;

    [[nodiscard]] std::uint64_t release_batch(
        const BudgetAggregate& budgets,
        std::chrono::system_clock::time_point now);

    [[nodiscard]] QueueReleaseEligibility release_eligibility(
        std::uint64_t number,
        std::chrono::system_clock::time_point now) const noexcept;

    void restore(
        const QueueSnapshot& snapshot,
        std::chrono::system_clock::time_point now =
            std::chrono::system_clock::now());

    [[nodiscard]] QueueSnapshot snapshot(
        std::chrono::system_clock::time_point now) const;

private:
    void prune_release_batches(std::chrono::system_clock::time_point now);

    std::uint64_t release_step_;
    std::chrono::seconds rate_window_;
    std::chrono::seconds grant_window_;
    std::atomic<std::uint64_t> released_number_{0};
    std::atomic<std::uint64_t> next_number_{1};
    std::uint64_t release_batches_pruned_through_{0};
    std::deque<QueueReleaseBatch> release_batches_;
};

}
