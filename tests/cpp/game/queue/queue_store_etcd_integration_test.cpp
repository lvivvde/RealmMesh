#include "realmmesh/game/queue/queue_store.hpp"

#include "realmmesh/test_support/etcd_process.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace realm::game::queue {
namespace {

using namespace std::chrono_literals;

class DropTransactionReply final : public cluster::IEtcdHttpClient {
public:
    explicit DropTransactionReply(
        std::shared_ptr<cluster::IEtcdHttpClient> client)
        : client_(std::move(client)) {}

    std::optional<std::string> post(
        std::string_view path, std::string_view body, std::string* error) override {
        auto result = client_->post(path, body, error);
        if (path == "/v3/kv/txn" && ++transactions == drop_at) {
            if (throw_after_write) throw std::runtime_error("lost reply");
            return std::nullopt;
        }
        return result;
    }

    std::size_t transactions{};
    std::size_t drop_at{1};
    bool throw_after_write{false};

private:
    std::shared_ptr<cluster::IEtcdHttpClient> client_;
};

TEST(QueueStoreEtcdIntegrationTest, RecoversLostBatchAndMixesReplaysWithNewNumbers) {
    test_support::EtcdProcess etcd;
    etcd.wait_ready();
    const auto client = std::make_shared<DropTransactionReply>(
        cluster::make_etcd_http_client(etcd.endpoint(), 2s));
    const EtcdQueueStore primary({}, client);
    const auto now = std::chrono::system_clock::now();
    const auto expires = now + 30min;
    const std::array fresh{
        QueueIssueIdentity{"a", expires}, QueueIssueIdentity{"b", expires}};
    const auto first = primary.issue_batch(fresh, now, {});
    ASSERT_TRUE(first);
    EXPECT_EQ(client->transactions, 2U);
    ASSERT_EQ(first->receipts.size(), 2U);
    EXPECT_EQ(first->receipts[0].status, QueueIssueStatus::Recovered);
    EXPECT_EQ(first->receipts[0].number, 1U);
    EXPECT_EQ(first->receipts[1].number, 2U);
    EXPECT_EQ(first->snapshot.next_number, 3U);

    QueueCore core{1};
    core.restore(first->snapshot, now);
    ASSERT_EQ(core.release_batch({1, 1}, now), 1U);
    const auto released = core.snapshot(now);
    ASSERT_TRUE(primary.save_snapshot(
        released, std::chrono::duration_cast<std::chrono::seconds>(
                      now.time_since_epoch()).count()));
    const EtcdQueueStore backup({}, client);
    const auto loaded = backup.load_snapshot();
    ASSERT_EQ(loaded, released);
    const std::array mixed{
        QueueIssueIdentity{"c", expires}, fresh[1], fresh[0],
        QueueIssueIdentity{"d", expires}, fresh[1], QueueIssueIdentity{"c", expires}};
    client->drop_at = 4;
    client->throw_after_write = true;
    const auto second = backup.issue_batch(mixed, now + 10s, *loaded);
    ASSERT_TRUE(second);
    EXPECT_FALSE(backup.issuance_blocked());
    EXPECT_EQ(client->transactions, 5U);
    const std::array expected{3U, 2U, 1U, 4U, 2U, 3U};
    ASSERT_EQ(second->receipts.size(), expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_EQ(second->receipts[i].number, expected[i]);
        const auto original = expected[i] <= 2 ? now : now + 10s;
        EXPECT_EQ(second->receipts[i].issued_at,
                  std::chrono::floor<std::chrono::seconds>(original));
    }
    auto committed = released;
    committed.next_number = 5;
    EXPECT_EQ(second->snapshot, committed);
    EXPECT_EQ(backup.load_snapshot(), committed);
    const auto replay = backup.issue_batch(mixed, now + 20s, committed);
    ASSERT_TRUE(replay);
    EXPECT_EQ(client->transactions, 6U);
    EXPECT_EQ(replay->snapshot, committed);
    ASSERT_EQ(replay->receipts.size(), mixed.size());
    for (std::size_t i = 0; i < mixed.size(); ++i) {
        EXPECT_EQ(replay->receipts[i].number, second->receipts[i].number);
        EXPECT_EQ(replay->receipts[i].issued_at, second->receipts[i].issued_at);
    }
}

TEST(QueueStoreEtcdIntegrationTest, PartialReadBackBlocksWritesUntilColdRestart) {
    test_support::EtcdProcess etcd;
    etcd.wait_ready();
    const auto client = std::make_shared<DropTransactionReply>(
        cluster::make_etcd_http_client(etcd.endpoint(), 2s));
    client->drop_at = 2;
    const EtcdQueueStore primary({}, client);
    const auto now = std::chrono::system_clock::now();
    const std::array attempts{
        QueueIssueIdentity{"a", now + 30min}, QueueIssueIdentity{"b", now + 30min}};
    const auto first = primary.issue_batch(
        std::span{attempts}.first(1), now, {});
    ASSERT_TRUE(first);
    EXPECT_FALSE(primary.issue_batch(attempts, now, first->snapshot));
    EXPECT_TRUE(primary.issuance_blocked());
    EXPECT_FALSE(primary.issue_batch(attempts, now, first->snapshot));
    EXPECT_FALSE(primary.save_snapshot(first->snapshot, 42));
    EXPECT_EQ(client->transactions, 3U);
    const EtcdQueueStore backup({}, client);
    const auto snapshot = backup.load_snapshot();
    ASSERT_EQ(snapshot, first->snapshot);
    const auto retried = backup.issue_batch(attempts, now, *snapshot);
    EXPECT_FALSE(backup.issuance_blocked());
    ASSERT_TRUE(retried);
    ASSERT_EQ(retried->receipts.size(), 2U);
    EXPECT_EQ(retried->receipts[0].status, QueueIssueStatus::Recovered);
    EXPECT_EQ(retried->receipts[0].number, 1U);
    EXPECT_EQ(retried->receipts[1].status, QueueIssueStatus::Issued);
    EXPECT_EQ(retried->receipts[1].number, 2U);
}

TEST(QueueStoreEtcdIntegrationTest, ColdBackupRecoversAcknowledgedIssue) {
    test_support::EtcdProcess etcd;
    etcd.wait_ready();
    const EtcdQueueStore::Options options{
        .budget_prefix = "/realmmesh/test/budgets",
        .snapshot_key = "/realmmesh/test/queue/snapshot",
        .issuance_prefix = "/realmmesh/test/queue/issuance",
    };
    const auto now = std::chrono::system_clock::now();
    const auto expires_at = now + 30min;

    auto primary_client =
        cluster::make_etcd_http_client(etcd.endpoint(), 2s);
    EtcdQueueStore primary(options, primary_client);
    const auto first = primary.issue_or_recover(QueueIssueRequest{
        .identity_jti = "0123456789abcdef0123456789abcdef",
        .issued_at = now,
        .identity_expires_at = expires_at,
        .snapshot = QueueSnapshot{},
    });
    ASSERT_EQ(first.status, QueueIssueStatus::Issued);
    ASSERT_EQ(first.number, 1U);
    ASSERT_EQ(first.snapshot.next_number, 2U);

    auto backup_client = cluster::make_etcd_http_client(etcd.endpoint(), 2s);
    EtcdQueueStore cold_backup(options, backup_client);
    const auto restored = cold_backup.load_snapshot();
    ASSERT_TRUE(restored.has_value());
    const auto replay = cold_backup.issue_or_recover(QueueIssueRequest{
        .identity_jti = "0123456789abcdef0123456789abcdef",
        .issued_at = now + 1s,
        .identity_expires_at = expires_at,
        .snapshot = *restored,
    });
    EXPECT_EQ(replay.status, QueueIssueStatus::Recovered);
    EXPECT_EQ(replay.number, 1U);
    EXPECT_EQ(replay.issued_at, first.issued_at);
    EXPECT_EQ(replay.snapshot.next_number, 2U);

    const auto distinct = cold_backup.issue_or_recover(QueueIssueRequest{
        .identity_jti = "fedcba9876543210fedcba9876543210",
        .issued_at = now + 1s,
        .identity_expires_at = expires_at,
        .snapshot = replay.snapshot,
    });
    EXPECT_EQ(distinct.status, QueueIssueStatus::Issued);
    EXPECT_EQ(distinct.number, 2U);
    EXPECT_EQ(distinct.snapshot.next_number, 3U);
}

TEST(QueueStoreEtcdIntegrationTest, IdentityExpiryRemovesRecoveryMapping) {
    test_support::EtcdProcess etcd;
    etcd.wait_ready();
    const EtcdQueueStore::Options options{
        .budget_prefix = "/realmmesh/expiry/budgets",
        .snapshot_key = "/realmmesh/expiry/queue/snapshot",
        .issuance_prefix = "/realmmesh/expiry/queue/issuance",
    };
    const auto now_seconds = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto expires_seconds = ((now_seconds + 60) / 60) * 60;
    const auto issued_at = std::chrono::system_clock::time_point{
        std::chrono::seconds{expires_seconds - 1}};
    const auto expires_at = std::chrono::system_clock::time_point{
        std::chrono::seconds{expires_seconds}};

    EtcdQueueStore primary(
        options, cluster::make_etcd_http_client(etcd.endpoint(), 2s));
    const auto first = primary.issue_or_recover(QueueIssueRequest{
        .identity_jti = "expiring-attempt",
        .issued_at = issued_at,
        .identity_expires_at = expires_at,
        .snapshot = QueueSnapshot{},
    });
    ASSERT_EQ(first.status, QueueIssueStatus::Issued);

    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(100ms);
        EtcdQueueStore retry(
            options,
            cluster::make_etcd_http_client(etcd.endpoint(), 2s));
        const auto restored = retry.load_snapshot();
        ASSERT_TRUE(restored.has_value());
        const auto retry_time = std::chrono::system_clock::now();
        const auto result = retry.issue_or_recover(QueueIssueRequest{
            .identity_jti = "expiring-attempt",
            .issued_at = retry_time,
            .identity_expires_at = retry_time + 30min,
            .snapshot = *restored,
        });
        if (result.status == QueueIssueStatus::Issued) {
            EXPECT_EQ(result.number, 2U);
            return;
        }
    }
    FAIL() << "issuance mapping outlived its identity lease";
}

TEST(QueueStoreEtcdIntegrationTest, MeasuresIssuanceWriteLoadAgainstTarget) {
    test_support::EtcdProcess etcd;
    etcd.wait_ready();
    EtcdQueueStore store(
        {.budget_prefix = "/realmmesh/load/budgets",
         .snapshot_key = "/realmmesh/load/queue/snapshot",
         .issuance_prefix = "/realmmesh/load/queue/issuance"},
        cluster::make_etcd_http_client(etcd.endpoint(), 2s));

    constexpr std::uint64_t issuance_count = 1'700;
    const auto issued_at = std::chrono::system_clock::now();
    const auto expires_at = issued_at + 30min;
    QueueSnapshot snapshot;
    const auto started = std::chrono::steady_clock::now();
    for (std::uint64_t index = 0; index < issuance_count; ++index) {
        const auto result = store.issue_or_recover(QueueIssueRequest{
            .identity_jti = "load-attempt-" + std::to_string(index),
            .issued_at = issued_at,
            .identity_expires_at = expires_at,
            .snapshot = snapshot,
        });
        ASSERT_EQ(result.status, QueueIssueStatus::Issued) << index;
        snapshot = result.snapshot;
    }
    const auto elapsed = std::chrono::steady_clock::now() - started;
    const auto seconds = std::chrono::duration<double>(elapsed).count();
    const auto per_second = static_cast<double>(issuance_count) / seconds;
    ::testing::Test::RecordProperty(
        "committed_numbers_per_second", per_second);
    std::cout << "queue issuance write load: " << per_second
              << " committed numbers/s\n";
    EXPECT_GT(per_second, 0.0);
}

void measure_batched_issuance(std::size_t limit, int history = 0) {
    test_support::EtcdProcess etcd;
    etcd.wait_ready();
    const auto client = std::make_shared<DropTransactionReply>(
        cluster::make_etcd_http_client(etcd.endpoint(), 2s));
    client->drop_at = 0;
    EtcdQueueStore store(
        {.budget_prefix = "/realmmesh/load/budgets",
         .snapshot_key = "/realmmesh/load/queue/snapshot",
         .issuance_prefix = "/realmmesh/load/queue/issuance"},
        client);
    constexpr std::size_t count = 1'700;
    const auto now = std::chrono::system_clock::now();
    std::vector<double> latencies;
    QueueSnapshot snapshot;
    if (history > 0) {
        constexpr std::uint64_t step = 3000;
        QueueCore core(step);
        snapshot.next_number += history * step;
        core.restore(snapshot, now);
        for (int i = history - 1; i >= 0; --i) {
            ASSERT_EQ(core.release_batch({step, step}, now - 2s * i), step);
        }
        snapshot = core.snapshot(now);
        ASSERT_EQ(snapshot.release_batches.size(), history);
        ASSERT_TRUE(store.save_snapshot(
            snapshot, std::chrono::duration_cast<std::chrono::seconds>(
                          now.time_since_epoch()).count()));
    }
    const auto first = snapshot.next_number;
    auto expected = snapshot;
    expected.next_number += count;
    const auto cpu_start = std::clock();
    const auto started = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < count; i += limit) {
        std::vector<QueueIssueIdentity> identities;
        const auto size = std::min(limit, count - i);
        for (std::size_t j = 0; j < size; ++j) {
            identities.push_back({"load-attempt-" + std::to_string(i + j),
                                  now + 30min});
        }
        const auto before = std::chrono::steady_clock::now();
        auto batch = store.issue_batch(identities, now, std::move(snapshot));
        latencies.push_back(std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - before).count());
        ASSERT_TRUE(batch) << i;
        ASSERT_EQ(batch->receipts.size(), size);
        for (std::size_t j = 0; j < size; ++j) {
            ASSERT_EQ(batch->receipts[j].status, QueueIssueStatus::Issued);
            ASSERT_EQ(batch->receipts[j].number, first + i + j);
        }
        snapshot = std::move(batch->snapshot);
    }
    const auto elapsed = std::chrono::steady_clock::now() - started;
    const auto cpu_end = std::clock();
    const auto cpu_ms_per_thousand =
        static_cast<double>(cpu_end - cpu_start) * 1'000'000 / CLOCKS_PER_SEC / count;
    const auto seconds = std::chrono::duration<double>(elapsed).count();
    const auto per_second = static_cast<double>(count) / seconds;
    ASSERT_EQ(snapshot, expected);
    EXPECT_EQ(client->transactions, (count + limit - 1) / limit);
    EXPECT_EQ(store.load_snapshot(), expected);
    std::sort(latencies.begin(), latencies.end());
    const auto p99 = latencies[(latencies.size() * 99 + 99) / 100 - 1];
    if (history > 0) {
        std::cout << "queue issuance with release history: ";
    } else if (limit == queue_issue_batch_limit) {
        ::testing::Test::RecordProperty(
            "batched_committed_numbers_per_second", per_second);
        std::cout << "queue batched issuance write load: ";
    } else {
        std::cout << "queue issuance batch sample: ";
    }
    std::cout << per_second << " committed numbers/s batch_limit=" << limit
              << " transactions=" << client->transactions
              << " batch_p99_ms=" << p99
              << " release_batches=" << history
              << " cpu_ms_per_thousand=" << cpu_ms_per_thousand << "\n";
    EXPECT_GT(per_second, 0.0);
}

TEST(QueueStoreEtcdIntegrationTest, ComparesBoundedIssuanceBatchSizes) {
    measure_batched_issuance(8);
    measure_batched_issuance(16);
}

TEST(QueueStoreEtcdIntegrationTest, MeasuresBatchedIssuanceWriteLoadAgainstTarget) {
    measure_batched_issuance(queue_issue_batch_limit);
}

TEST(QueueStoreEtcdIntegrationTest, MeasuresBatchedIssuanceWithLongReleaseHistory) {
    measure_batched_issuance(queue_issue_batch_limit, 150);
}

}
}
