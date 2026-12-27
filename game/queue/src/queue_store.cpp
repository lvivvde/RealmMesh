#include "realmmesh/game/queue/queue_store.hpp"

#include <nlohmann/json.hpp>
#include <sodium.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace realm::game::queue {
namespace {

using Json = nlohmann::json;


std::string base64_encode(std::string_view input) {
    static constexpr std::string_view alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string output;
    output.reserve(((input.size() + 2U) / 3U) * 4U);
    for (std::size_t offset = 0; offset < input.size(); offset += 3U) {
        const auto first = static_cast<unsigned char>(input[offset]);
        const auto second = offset + 1U < input.size()
                                ? static_cast<unsigned char>(input[offset + 1U])
                                : 0U;
        const auto third = offset + 2U < input.size()
                               ? static_cast<unsigned char>(input[offset + 2U])
                               : 0U;
        const std::uint32_t value = (static_cast<std::uint32_t>(first) << 16U) |
                                    (static_cast<std::uint32_t>(second) << 8U) |
                                    static_cast<std::uint32_t>(third);
        output.push_back(alphabet[(value >> 18U) & 0x3FU]);
        output.push_back(alphabet[(value >> 12U) & 0x3FU]);
        output.push_back(
            offset + 1U < input.size() ? alphabet[(value >> 6U) & 0x3FU] : '=');
        output.push_back(
            offset + 2U < input.size() ? alphabet[value & 0x3FU] : '=');
    }
    return output;
}

std::optional<std::string> base64_decode(std::string_view input) {
    auto decode = [](char character) -> int {
        if (character >= 'A' && character <= 'Z') return character - 'A';
        if (character >= 'a' && character <= 'z') return character - 'a' + 26;
        if (character >= '0' && character <= '9') return character - '0' + 52;
        if (character == '+') return 62;
        if (character == '/') return 63;
        return -1;
    };
    if (input.size() % 4U != 0U) return std::nullopt;
    std::string output;
    output.reserve((input.size() / 4U) * 3U);
    for (std::size_t offset = 0; offset < input.size(); offset += 4U) {
        const int first = decode(input[offset]);
        const int second = decode(input[offset + 1U]);
        const int third =
            input[offset + 2U] == '=' ? 0 : decode(input[offset + 2U]);
        const int fourth =
            input[offset + 3U] == '=' ? 0 : decode(input[offset + 3U]);
        if (first < 0 || second < 0 || third < 0 || fourth < 0) {
            return std::nullopt;
        }
        const auto value = (static_cast<std::uint32_t>(first) << 18U) |
                           (static_cast<std::uint32_t>(second) << 12U) |
                           (static_cast<std::uint32_t>(third) << 6U) |
                           static_cast<std::uint32_t>(fourth);
        output.push_back(static_cast<char>((value >> 16U) & 0xFFU));
        if (input[offset + 2U] != '=') {
            output.push_back(static_cast<char>((value >> 8U) & 0xFFU));
        }
        if (input[offset + 3U] != '=') {
            output.push_back(static_cast<char>(value & 0xFFU));
        }
    }
    return output;
}

std::string prefix_range_end(std::string prefix) {
    for (auto iterator = prefix.rbegin(); iterator != prefix.rend();
         ++iterator) {
        const auto value = static_cast<unsigned char>(*iterator);
        if (value != 0xFFU) {
            *iterator = static_cast<char>(value + 1U);
            prefix.erase(iterator.base(), prefix.end());
            return prefix;
        }
    }
    return std::string(1, '\0');
}

struct RangePage final {
    std::vector<std::pair<std::string, std::string>> entries;
    bool more{false};
};

[[nodiscard]] std::optional<RangePage> range_page(
    cluster::IEtcdHttpClient& client,
    const std::string& key,
    const std::string& range_end,
    std::uint64_t limit = 0) {
    Json request{{"key", base64_encode(key)}};
    if (!range_end.empty()) {
        request["range_end"] = base64_encode(range_end);
    }
    if (limit > 0U) request["limit"] = std::to_string(limit);
    const auto body = client.post("/v3/kv/range", request.dump(), nullptr);
    if (!body.has_value()) {
        return std::nullopt;
    }
    Json response;
    try {
        response = Json::parse(*body);
    } catch (const Json::exception&) {
        return std::nullopt;
    }
    if (!response.is_object() || response.contains("error")) {
        return std::nullopt;
    }
    RangePage page;
    const auto more = response.find("more");
    if (more != response.end()) {
        if (!more->is_boolean()) return std::nullopt;
        page.more = more->get<bool>();
    }
    const auto entries = response.find("kvs");
    if (entries == response.end()) {
        if (page.more) return std::nullopt;
        return page;
    }
    if (!entries->is_array()) return std::nullopt;
    for (const auto& entry : *entries) {
        if (!entry.is_object()) return std::nullopt;
        const auto key_text = base64_decode(entry.value("key", ""));
        const auto value_text = base64_decode(entry.value("value", ""));
        if (!key_text.has_value() || !value_text.has_value()) {
            return std::nullopt;
        }
        page.entries.emplace_back(
            std::move(*key_text), std::move(*value_text));
    }
    return page;
}

[[nodiscard]] std::optional<std::vector<std::pair<std::string, std::string>>>
range(
    cluster::IEtcdHttpClient& client,
    const std::string& key,
    const std::string& range_end) {
    auto page = range_page(client, key, range_end);
    if (!page.has_value() || page->more) return std::nullopt;
    return std::move(page->entries);
}

[[nodiscard]] std::optional<std::uint64_t> budget_integer(
    const Json& value, const char* key) {
    const auto found = value.find(key);
    if (found == value.end()) {
        return std::nullopt;
    }
    if (found->is_number_unsigned()) {
        return found->get<std::uint64_t>();
    }
    if (!found->is_string()) {
        return std::nullopt;
    }
    const auto text = found->get<std::string>();
    if (text.empty() || text.front() == '-') {
        return std::nullopt;
    }
    std::uint64_t result = 0;
    for (const char digit : text) {
        if (digit < '0' || digit > '9') {
            return std::nullopt;
        }
        const auto value = static_cast<std::uint64_t>(digit - '0');
        if (result >
            (std::numeric_limits<std::uint64_t>::max() - value) / 10U) {
            return std::nullopt;
        }
        result = result * 10U + value;
    }
    return result;
}

[[nodiscard]] std::optional<std::int64_t> snapshot_time(
    const Json& value, const char* key) {
    const auto found = value.find(key);
    if (found == value.end()) return std::nullopt;
    if (found->is_number_unsigned()) {
        const auto parsed = found->get<std::uint64_t>();
        if (parsed > static_cast<std::uint64_t>(
                         std::numeric_limits<std::int64_t>::max())) {
            return std::nullopt;
        }
        return static_cast<std::int64_t>(parsed);
    }
    if (!found->is_number_integer()) return std::nullopt;
    const auto parsed = found->get<std::int64_t>();
    return parsed < 0 ? std::nullopt
                      : std::optional<std::int64_t>{parsed};
}

[[nodiscard]] Json snapshot_json(
    const QueueSnapshot& snapshot,
    std::int64_t updated_at_seconds,
    std::size_t new_numbers = 0) {
    snapshot.validate();
    Json::array_t release_batches;
    release_batches.reserve(snapshot.release_batches.size());
    for (const auto& batch : snapshot.release_batches) {
        auto& record = release_batches.emplace_back();
        record["first_number"] = batch.first_number;
        record["last_number"] = batch.last_number;
        record["released_at"] = std::chrono::duration_cast<std::chrono::seconds>(
            batch.released_at.time_since_epoch()).count();
    }
    return Json{
        {"released_number", snapshot.released_number},
        {"next_number", snapshot.next_number + new_numbers},
        {"admit_rate", snapshot.admit_rate},
        {"release_batches_pruned_through",
         snapshot.release_batches_pruned_through},
        {"release_batches", std::move(release_batches)},
        {"updated_at", updated_at_seconds},
    };
}

[[nodiscard]] std::optional<QueueSnapshot> decode_snapshot_value(
    std::string_view encoded) {
    Json snapshot;
    try {
        snapshot = Json::parse(encoded);
    } catch (const Json::exception&) {
        return std::nullopt;
    }
    const auto released = budget_integer(snapshot, "released_number");
    const auto next = budget_integer(snapshot, "next_number");
    const auto rate = budget_integer(snapshot, "admit_rate");
    if (!released.has_value() || !next.has_value() || !rate.has_value() ||
        *released >= *next) {
        return std::nullopt;
    }
    QueueSnapshot result{
        .released_number = *released,
        .next_number = *next,
        .admit_rate = *rate,
    };
    const auto pruned = snapshot.find("release_batches_pruned_through");
    const auto batches = snapshot.find("release_batches");
    if (pruned == snapshot.end() && batches == snapshot.end()) {
        result.release_batches_pruned_through = *released;
    } else {
        if (pruned == snapshot.end() || batches == snapshot.end() ||
            !batches->is_array()) {
            return std::nullopt;
        }
        const auto pruned_value =
            budget_integer(snapshot, "release_batches_pruned_through");
        if (!pruned_value.has_value()) return std::nullopt;
        result.release_batches_pruned_through = *pruned_value;
        result.release_batches.reserve(batches->size());
        for (const auto& batch : *batches) {
            if (!batch.is_object() || batch.size() != 3U) return std::nullopt;
            const auto first = budget_integer(batch, "first_number");
            const auto last = budget_integer(batch, "last_number");
            const auto released_at = snapshot_time(batch, "released_at");
            if (!first.has_value() || !last.has_value() ||
                !released_at.has_value()) {
                return std::nullopt;
            }
            result.release_batches.push_back(QueueReleaseBatch{
                .first_number = *first,
                .last_number = *last,
                .released_at = std::chrono::system_clock::time_point{
                    std::chrono::seconds{*released_at}},
            });
        }
    }
    try {
        result.validate();
    } catch (const std::invalid_argument&) {
        return std::nullopt;
    }
    return result;
}

[[nodiscard]] std::optional<std::string> transaction_range_value(
    const Json& response,
    std::size_t index,
    std::string_view expected_key) {
    const auto responses = response.find("responses");
    if (responses == response.end() || !responses->is_array() ||
        responses->size() <= index) {
        return std::nullopt;
    }
    const auto range_response = responses->at(index).find("response_range");
    if (range_response == responses->at(index).end() ||
        !range_response->is_object() || range_response->contains("error") ||
        range_response->value("more", false) ||
        (range_response->contains("count") &&
         budget_integer(*range_response, "count") != 1)) {
        return std::nullopt;
    }
    const auto kvs = range_response->find("kvs");
    if (kvs == range_response->end() || !kvs->is_array() ||
        kvs->size() != 1U) {
        return std::nullopt;
    }
    const auto& entry = kvs->front();
    const auto key = base64_decode(entry.value("key", ""));
    const auto value = base64_decode(entry.value("value", ""));
    if (!key.has_value() || *key != expected_key || !value.has_value()) {
        return std::nullopt;
    }
    return value;
}

struct PendingIssue {
    std::size_t index;
    std::string key;
    std::int64_t expires_at;
    std::int64_t lease;
};

constexpr std::uint64_t last_queue_number =
    std::numeric_limits<std::int64_t>::max();

[[nodiscard]] std::optional<QueueIssueReceipt> decode_receipt(
    std::string_view value, std::int64_t expires_at, std::uint64_t next) {
    const auto record = Json::parse(value);
    if (!record.is_object() || record.size() != 3U) return std::nullopt;
    const auto number = budget_integer(record, "number");
    const auto issued_at = snapshot_time(record, "issued_at");
    if (!number || *number == 0 || *number > last_queue_number || *number >= next ||
        !issued_at || expires_at <= *issued_at ||
        snapshot_time(record, "identity_expires_at") != expires_at) {
        return std::nullopt;
    }
    return QueueIssueReceipt{
        .status = QueueIssueStatus::Recovered,
        .number = *number,
        .issued_at = std::chrono::system_clock::time_point{
            std::chrono::seconds{*issued_at}},
    };
}

[[nodiscard]] Json issuance_transaction(
    std::span<const PendingIssue> pending,
    const std::string& snapshot_key,
    const QueueSnapshot& snapshot,
    std::int64_t issued_at) {
    Json::array_t compares;
    Json::array_t writes;
    Json::array_t reads;
    compares.reserve(pending.size());
    writes.reserve(pending.size() + 1);
    reads.reserve(pending.size() + 1);
    const auto encoded_snapshot_key = base64_encode(snapshot_key);
    auto& snapshot_put = writes.emplace_back()["requestPut"];
    snapshot_put["key"] = encoded_snapshot_key;
    snapshot_put["value"] = base64_encode(
        snapshot_json(snapshot, issued_at, pending.size()).dump());

    auto number = snapshot.next_number;
    Json value{{"issued_at", issued_at}};
    for (const auto& item : pending) {
        auto key = base64_encode(item.key);
        auto& compare = compares.emplace_back();
        compare["key"] = key;
        compare["target"] = "VERSION";
        compare["result"] = "EQUAL";
        compare["version"] = 0;

        value["number"] = number++;
        value["identity_expires_at"] = item.expires_at;
        auto& put = writes.emplace_back()["requestPut"];
        put["key"] = key;
        put["value"] = base64_encode(value.dump());
        put["lease"] = std::to_string(item.lease);
        reads.emplace_back()["requestRange"]["key"] = std::move(key);
    }
    reads.emplace_back()["requestRange"]["key"] = encoded_snapshot_key;
    return Json{{"compare", std::move(compares)},
                {"success", std::move(writes)},
                {"failure", std::move(reads)}};
}

[[nodiscard]] std::optional<Json> submit_transaction(
    cluster::IEtcdHttpClient& client, const Json& request) {
    try {
        const auto response = client.post("/v3/kv/txn", request.dump(), nullptr);
        if (!response) return std::nullopt;
        auto body = Json::parse(*response, nullptr, false);
        if (!body.is_object() || body.contains("error") ||
            (body.contains("succeeded") && !body.at("succeeded").is_boolean()) ||
            (!body.contains("succeeded") && !body.contains("responses"))) {
            return std::nullopt;
        }
        return body;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

[[nodiscard]] bool empty_range(const Json& response) {
    const auto range = response.find("response_range");
    if (range == response.end() || !range->is_object() ||
        range->contains("error") || range->value("more", false)) {
        return false;
    }
    const auto kvs = range->find("kvs");
    return (!range->contains("count") || budget_integer(*range, "count") == 0) &&
           (kvs == range->end() || (kvs->is_array() && kvs->empty()));
}

[[nodiscard]] bool recover_batch(
    const Json& response,
    const std::string& snapshot_key,
    std::vector<PendingIssue>& pending,
    QueueIssueBatch& batch) {
    const auto ranges = response.find("responses");
    if (ranges == response.end() || !ranges->is_array() ||
        ranges->size() != pending.size() + 1U) {
        return false;
    }
    const auto value =
        transaction_range_value(response, pending.size(), snapshot_key);
    if (!value) return false;
    auto snapshot = decode_snapshot_value(*value);
    if (!snapshot || snapshot->next_number < batch.snapshot.next_number ||
        snapshot->released_number < batch.snapshot.released_number) {
        return false;
    }
    std::vector<PendingIssue> missing;
    std::unordered_set<std::uint64_t> recovered;
    for (const auto& receipt : batch.receipts) {
        if (receipt.status == QueueIssueStatus::Recovered) {
            recovered.insert(receipt.number);
        }
    }
    for (std::size_t index = 0; index < pending.size(); ++index) {
        const auto& item = pending[index];
        if (empty_range(ranges->at(index))) {
            missing.push_back(item);
            continue;
        }
        const auto mapping = transaction_range_value(response, index, item.key);
        if (!mapping) return false;
        const auto receipt =
            decode_receipt(*mapping, item.expires_at, snapshot->next_number);
        if (!receipt || !recovered.insert(receipt->number).second) return false;
        batch.receipts[item.index] = *receipt;
    }
    if (missing.size() == pending.size()) return false;
    batch.snapshot = std::move(*snapshot);
    pending = std::move(missing);
    return true;
}

[[nodiscard]] std::string issuance_digest(std::string_view identity_jti) {
    if (sodium_init() < 0) {
        throw std::runtime_error("failed to initialize libsodium");
    }
    std::array<unsigned char, 16> digest{};
    if (crypto_generichash(
            digest.data(), digest.size(),
            reinterpret_cast<const unsigned char*>(identity_jti.data()),
            identity_jti.size(), nullptr, 0) != 0) {
        throw std::runtime_error("failed to derive queue issuance digest");
    }
    static constexpr char hex[] = "0123456789abcdef";
    std::string encoded;
    encoded.reserve(digest.size() * 2U);
    for (const auto byte : digest) {
        encoded.push_back(hex[byte >> 4U]);
        encoded.push_back(hex[byte & 0x0FU]);
    }
    return encoded;
}

[[nodiscard]] std::int64_t epoch_seconds(
    std::chrono::system_clock::time_point value) {
    return std::chrono::duration_cast<std::chrono::seconds>(
               value.time_since_epoch())
        .count();
}

void validate_issuance_state(
    cluster::IEtcdHttpClient& client,
    std::string_view issuance_prefix,
    const QueueSnapshot& snapshot) {
    const std::string key_prefix = std::string{issuance_prefix} + "/";
    const std::string range_end = prefix_range_end(key_prefix);
    std::string range_start = key_prefix;
    std::unordered_set<std::uint64_t> active_numbers;
    static constexpr std::uint64_t page_size = 1024;
    while (true) {
        auto page = range_page(
            client, range_start, range_end, page_size);
        if (!page.has_value()) {
            throw std::runtime_error(
                "queue issuance state check failed: etcd unavailable");
        }
        for (const auto& [key, value] : page->entries) {
            const std::string_view suffix =
                std::string_view{key}.substr(
                    std::min(key.size(), key_prefix.size()));
            const bool valid_key = key.starts_with(key_prefix) &&
                                   suffix.size() == 32U &&
                                   std::all_of(
                                       suffix.begin(),
                                       suffix.end(),
                                       [](char digit) {
                                           return (digit >= '0' &&
                                                   digit <= '9') ||
                                                  (digit >= 'a' &&
                                                   digit <= 'f');
                                       });
            if (!valid_key) {
                throw std::runtime_error(
                    "queue issuance state check failed: corrupt key");
            }

            try {
                const auto record = Json::parse(value);
                const auto number = budget_integer(record, "number");
                const auto issued_at = snapshot_time(record, "issued_at");
                const auto expires_at =
                    snapshot_time(record, "identity_expires_at");
                if (!record.is_object() || record.size() != 3U ||
                    !number.has_value() || *number == 0U ||
                    *number >= snapshot.next_number ||
                    !issued_at.has_value() || !expires_at.has_value() ||
                    *expires_at <= *issued_at ||
                    !active_numbers.insert(*number).second) {
                    throw std::runtime_error(
                        "queue issuance state check failed: corrupt mapping");
                }
            } catch (const Json::exception&) {
                throw std::runtime_error(
                    "queue issuance state check failed: corrupt mapping");
            }
        }
        if (!page->more) return;
        if (page->entries.empty()) {
            throw std::runtime_error(
                "queue issuance state check failed: invalid pagination");
        }
        range_start = page->entries.back().first;
        range_start.push_back('\0');
    }
}

}

EtcdQueueStore::EtcdQueueStore(
    Options options, std::shared_ptr<cluster::IEtcdHttpClient> client)
    : options_(std::move(options)),
      client_(std::move(client)) {
    if (client_ == nullptr) {
        throw std::invalid_argument("etcd queue store requires a client");
    }
    while (options_.budget_prefix.size() > 1U &&
           options_.budget_prefix.back() == '/') {
        options_.budget_prefix.pop_back();
    }
    while (options_.issuance_prefix.size() > 1U &&
           options_.issuance_prefix.back() == '/') {
        options_.issuance_prefix.pop_back();
    }
    if (options_.budget_prefix.empty() ||
        options_.snapshot_key.empty() || options_.issuance_prefix.empty()) {
        throw std::invalid_argument("invalid etcd queue store options");
    }
}

QueueIssueResult QueueStateStore::issue_or_recover(
    const QueueIssueRequest& request) const {
    const QueueIssueIdentity identity{
        request.identity_jti, request.identity_expires_at};
    auto batch = issue_batch({&identity, 1}, request.issued_at, request.snapshot);
    if (!batch || batch->receipts.size() != 1U) return {};
    const auto& receipt = batch->receipts.front();
    return {
        .status = receipt.status,
        .number = receipt.number,
        .issued_at = receipt.issued_at,
        .snapshot = std::move(batch->snapshot),
    };
}

std::optional<std::int64_t> EtcdQueueStore::issuance_lease(
    std::int64_t expires_at, std::int64_t issued_at) const {
    static constexpr std::int64_t bucket_seconds = 60;
    const auto bucket =
        ((expires_at + bucket_seconds - 1) / bucket_seconds) * bucket_seconds;
    const auto lease = issuance_leases_.find(bucket);
    if (lease != issuance_leases_.end()) return lease->second;

    std::optional<std::string> response;
    try {
        response = client_->post(
            "/v3/lease/grant",
            Json{{"TTL", std::to_string(bucket - issued_at)}}.dump(), nullptr);
    } catch (const std::exception&) {
        return std::nullopt;
    }
    if (!response) return std::nullopt;
    const auto body = Json::parse(*response, nullptr, false);
    const auto id = budget_integer(body, "ID");
    if (!id || *id == 0 ||
        *id > static_cast<std::uint64_t>(
                  std::numeric_limits<std::int64_t>::max())) {
        return std::nullopt;
    }
    return issuance_leases_.emplace(bucket, static_cast<std::int64_t>(*id))
        .first->second;
}

std::optional<QueueIssueBatch> EtcdQueueStore::issue_batch(
    std::span<const QueueIssueIdentity> identities,
    std::chrono::system_clock::time_point now,
    QueueSnapshot snapshot) const {
    if (issuance_state_uncertain_) return std::nullopt;
    snapshot.validate();
    const auto issued_at = epoch_seconds(now);
    if (identities.empty() || identities.size() > queue_issue_batch_limit ||
        issued_at < 0) {
        throw std::invalid_argument("invalid queue issuance batch");
    }

    std::vector<PendingIssue> pending;
    pending.reserve(identities.size());
    std::unordered_map<std::string_view, std::size_t> first;
    first.reserve(identities.size());
    std::array<std::size_t, queue_issue_batch_limit> sources{};
    for (std::size_t i = 0; i < identities.size(); ++i) {
        const auto& identity = identities[i];
        const auto expires_at = epoch_seconds(identity.identity_expires_at);
        const auto [at, inserted] = first.emplace(identity.identity_jti, i);
        if (identity.identity_jti.empty() || expires_at <= issued_at ||
            expires_at != epoch_seconds(identities[at->second].identity_expires_at)) {
            throw std::invalid_argument("invalid queue issuance identity");
        }
        sources[i] = at->second;
        if (inserted) {
            pending.push_back({
                .index = i,
                .key = options_.issuance_prefix + "/" +
                       issuance_digest(identity.identity_jti),
                .expires_at = expires_at,
                .lease = 0,
            });
        }
    }
    if (snapshot.next_number > last_queue_number + 1 - pending.size()) {
        throw std::invalid_argument("queue number overflow");
    }
    std::erase_if(issuance_leases_, [issued_at](const auto& entry) {
        return entry.first <= issued_at;
    });
    for (auto& item : pending) {
        const auto lease = issuance_lease(item.expires_at, issued_at);
        if (!lease) return std::nullopt;
        item.lease = *lease;
    }

    QueueIssueBatch batch{.receipts = {}, .snapshot = std::move(snapshot)};
    batch.receipts.resize(identities.size());
    for (int attempt = 0; attempt < 2 && !pending.empty(); ++attempt) {
        if (batch.snapshot.next_number > last_queue_number + 1 - pending.size()) {
            return std::nullopt;
        }
        const auto transaction = issuance_transaction(
            pending, options_.snapshot_key, batch.snapshot, issued_at);
        issuance_state_uncertain_ = true;
        auto response = submit_transaction(*client_, transaction);
        const bool read_back = !response;
        if (read_back) {
            const Json read{{"success", transaction.at("failure")}};
            response = submit_transaction(*client_, read);
            if (!response) return std::nullopt;
        }
        try {
            const bool succeeded = response->value("succeeded", false);
            if (!read_back && succeeded) {
                for (const auto& item : pending) {
                    batch.receipts[item.index] = {
                        .status = QueueIssueStatus::Issued,
                        .number = batch.snapshot.next_number++,
                        .issued_at = std::chrono::system_clock::time_point{
                            std::chrono::seconds{issued_at}},
                    };
                }
                pending.clear();
            } else if ((read_back && !succeeded) ||
                       !recover_batch(*response, options_.snapshot_key, pending, batch) ||
                       (read_back && !pending.empty())) {
                return std::nullopt;
            }
        } catch (const Json::exception&) {
            return std::nullopt;
        }
    }
    if (!pending.empty()) return std::nullopt;
    for (std::size_t i = 0; i < identities.size(); ++i) {
        if (sources[i] != i) {
            batch.receipts[i] = batch.receipts[sources[i]];
            batch.receipts[i].status = QueueIssueStatus::Recovered;
        }
    }
    issuance_state_uncertain_ = false;
    return batch;
}

std::optional<BudgetAggregate> EtcdQueueStore::refresh_budgets() const {
    const auto gateway_prefix = options_.budget_prefix + "/gateway/";
    const auto realm_prefix = options_.budget_prefix + "/realm/";

    const auto gateway_kvs =
        range(*client_, gateway_prefix, prefix_range_end(gateway_prefix));
    const auto realm_kvs =
        range(*client_, realm_prefix, prefix_range_end(realm_prefix));
    if (!gateway_kvs.has_value() || !realm_kvs.has_value()) {
        return std::nullopt;
    }

    std::vector<GatewayBudget> gateways;
    gateways.reserve(gateway_kvs->size());
    for (const auto& [key, value] : *gateway_kvs) {
        Json budget;
        try {
            budget = Json::parse(value);
        } catch (const Json::exception&) {
            continue;
        }
        const auto conn_free = budget_integer(budget, "conn_free");
        const auto fetch_free = budget_integer(budget, "fetch_free");
        if (!conn_free.has_value() || !fetch_free.has_value()) {
            continue;
        }
        gateways.push_back({*conn_free, *fetch_free});
    }
    std::vector<RealmBudget> realms;
    realms.reserve(realm_kvs->size());
    for (const auto& [key, value] : *realm_kvs) {
        Json budget;
        try {
            budget = Json::parse(value);
        } catch (const Json::exception&) {
            continue;
        }
        const auto conn_free = budget_integer(budget, "conn_free");
        if (!conn_free.has_value()) {
            continue;
        }
        realms.push_back({*conn_free});
    }
    return aggregate_budgets(gateways, realms);
}

std::optional<QueueSnapshot> EtcdQueueStore::load_snapshot() const {
    const auto kvs = range(*client_, options_.snapshot_key, "");
    if (!kvs.has_value()) {
        throw std::runtime_error(
            "queue snapshot load failed: etcd unavailable");
    }
    if (kvs->empty()) {
        const auto issuance = range_page(
            *client_, options_.issuance_prefix + "/",
            prefix_range_end(options_.issuance_prefix + "/"), 1);
        if (!issuance.has_value()) {
            throw std::runtime_error(
                "queue issuance state check failed: etcd unavailable");
        }
        if (!issuance->entries.empty()) {
            throw std::runtime_error(
                "queue snapshot load failed: orphan issuance mappings");
        }
        return std::nullopt;
    }
    const auto snapshot = decode_snapshot_value(kvs->front().second);
    if (!snapshot.has_value()) {
        throw std::runtime_error("queue snapshot load failed: corrupt snapshot");
    }
    validate_issuance_state(*client_, options_.issuance_prefix, *snapshot);
    return snapshot;
}

bool EtcdQueueStore::save_snapshot(
    const QueueSnapshot& snapshot, std::int64_t updated_at_seconds) const {
    if (issuance_state_uncertain_) return false;
    const auto value = snapshot_json(snapshot, updated_at_seconds);
    const auto body = client_->post(
        "/v3/kv/put",
        Json{
            {"key", base64_encode(options_.snapshot_key)},
            {"value", base64_encode(value.dump())},
        }
            .dump(),
        nullptr);
    return body.has_value();
}

}
