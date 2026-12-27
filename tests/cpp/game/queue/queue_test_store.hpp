#pragma once

#include "realmmesh/game/queue/queue_store.hpp"

#include <condition_variable>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace realm::game::queue {

class TestQueueStateStore final : public QueueStateStore {
public:
    void set_issue_available(bool value) {
        const std::scoped_lock lock(mutex_);
        issue_available_ = value;
    }

    void pause_issuance(bool value) {
        const std::scoped_lock lock(mutex_);
        paused_ = value;
        if (!paused_) resumed_.notify_all();
    }

    void throw_after_commit(std::size_t batch) {
        const std::scoped_lock lock(mutex_);
        throw_after_ = batch;
    }

    [[nodiscard]] std::vector<std::size_t> batch_sizes() const {
        const std::scoped_lock lock(mutex_);
        return batch_sizes_;
    }

    void set_budgets(std::optional<BudgetAggregate> value) {
        const std::scoped_lock lock(mutex_);
        budgets_ = std::move(value);
    }

    void set_snapshot(std::optional<QueueSnapshot> value) {
        const std::scoped_lock lock(mutex_);
        snapshot_ = std::move(value);
    }

    void set_save_success(bool value) {
        const std::scoped_lock lock(mutex_);
        save_success_ = value;
    }

    [[nodiscard]] std::size_t save_attempts() const {
        const std::scoped_lock lock(mutex_);
        return save_attempts_;
    }

    [[nodiscard]] std::vector<QueueSnapshot> saved() const {
        const std::scoped_lock lock(mutex_);
        return saved_;
    }

    [[nodiscard]] std::optional<BudgetAggregate> refresh_budgets()
        const override {
        const std::scoped_lock lock(mutex_);
        return budgets_;
    }

    [[nodiscard]] std::optional<QueueSnapshot> load_snapshot() const override {
        const std::scoped_lock lock(mutex_);
        return snapshot_;
    }

    [[nodiscard]] std::optional<QueueIssueBatch> issue_batch(
        std::span<const QueueIssueIdentity> identities,
        std::chrono::system_clock::time_point now,
        QueueSnapshot snapshot) const override {
        std::unique_lock lock(mutex_);
        batch_sizes_.push_back(identities.size());
        if (!resumed_.wait_for(lock, std::chrono::seconds{5},
                               [this] { return !paused_; }) ||
            !issue_available_) {
            return std::nullopt;
        }
        QueueIssueBatch batch;
        for (const auto& identity : identities) {
            const auto [entry, inserted] = issues_.try_emplace(
                identity.identity_jti,
                StoredIssue{snapshot.next_number, now, identity.identity_expires_at});
            if (inserted) ++snapshot.next_number;
            batch.receipts.push_back({
                .status = inserted ? QueueIssueStatus::Issued
                                   : QueueIssueStatus::Recovered,
                .number = entry->second.number,
                .issued_at = entry->second.issued_at,
            });
        }
        snapshot_ = snapshot;
        if (batch_sizes_.size() == throw_after_) {
            throw std::runtime_error("lost queue commit reply");
        }
        batch.snapshot = std::move(snapshot);
        return batch;
    }

    [[nodiscard]] bool issuance_blocked() const noexcept override {
        return false;
    }

    [[nodiscard]] bool save_snapshot(
        const QueueSnapshot& snapshot_value,
        std::int64_t updated_at_seconds) const override {
        const std::scoped_lock lock(mutex_);
        static_cast<void>(updated_at_seconds);
        ++save_attempts_;
        if (!save_success_) return false;
        snapshot_ = snapshot_value;
        saved_.push_back(snapshot_value);
        return true;
    }

private:
    struct StoredIssue final {
        std::uint64_t number;
        std::chrono::system_clock::time_point issued_at;
        std::chrono::system_clock::time_point identity_expires_at;
    };

    mutable std::mutex mutex_;
    mutable std::condition_variable resumed_;
    mutable std::vector<std::size_t> batch_sizes_;
    mutable std::unordered_map<std::string, StoredIssue> issues_;
    std::optional<BudgetAggregate> budgets_;
    mutable std::optional<QueueSnapshot> snapshot_;
    mutable std::vector<QueueSnapshot> saved_;
    mutable std::size_t save_attempts_{0};
    bool issue_available_{true};
    bool paused_{false};
    std::size_t throw_after_{0};
    bool save_success_{true};
};

}
