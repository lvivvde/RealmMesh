#include "realm_presence.hpp"

#include "realmmesh/game/common/friend_client.hpp"
#include "realmmesh/game/common/session_ticket.hpp"
#include "realmmesh/game/realm/realm_sessions.hpp"
#include "realmmesh/observability/metrics_registry.hpp"

#include <algorithm>
#include <utility>

namespace realm::game::realm {
namespace {
namespace wire = common::friend_wire;
constexpr std::size_t leave_capacity = 1024;
static_assert(common::friend_presence_lease > common::friend_call_timeout);
static_assert(common::friend_presence_refresh * 2 < common::friend_presence_lease);

bool valid_states(const wire::FriendRequest& request, const wire::FriendReply& reply) {
    if (reply.status() != wire::OK || !reply.entries().empty() ||
        !reply.unknown_fields().empty())
        return false;
    int index = 0;
    for (const auto& update : request.presence_updates()) {
        if (!update.watch_updates()) continue;
        if (index >= reply.presence_states_size()) return false;
        const auto& state = reply.presence_states(index++);
        if (state.session_id() != update.session_id() || !state.unknown_fields().empty())
            return false;
        if (state.snapshot_unavailable()) {
            if (state.pending_count() || !state.requests_stamp().empty() || !state.friends_stamp().empty())
                return false;
            continue;
        }
        if (state.pending_count() > common::friend_list_max ||
            state.requests_stamp().size() != common::friend_stamp_size ||
            state.friends_stamp().size() != common::friend_stamp_size)
            return false;
    }
    return index == reply.presence_states_size();
}
}

RealmPresence::RealmPresence(
    RealmOutbox& outbox, common::FriendClient& client,
    observability::MetricsRegistry& metrics)
    : outbox_(outbox), client_(client), metrics_(metrics) {
    for (auto name : {"realm_friend_notices_total", "realm_friend_sync_failures_total",
                      "realm_friend_snapshot_failures_total", "realm_friend_leave_overflow_total"})
        metrics_.counter_add(name, 0);
}

void RealmPresence::selected(
    edge::EdgeConnectionId id, std::uint64_t account, std::uint64_t character) {
    closed(id);
    static_assert(common::friend_presence_id_size == common::correlation_id_size);
    const auto nonce = common::make_correlation_id();
    auto& member = members_[id];
    member.update.set_account_id(account);
    member.update.set_character_id(character);
    member.update.set_session_id(nonce.data(), nonce.size());
    member.scheduled = renewals_.emplace(Clock::now(), id);
}

bool RealmPresence::watch(edge::EdgeConnectionId id) {
    const auto found = members_.find(id);
    if (found == members_.end()) return false;
    auto& member = found->second;
    if (member.update.watch_updates()) return true;
    member.update.set_watch_updates(true);
    if (member.scheduled) {
        renewals_.erase(*member.scheduled);
        member.scheduled = renewals_.emplace(Clock::now(), id);
    }
    return true;
}

void RealmPresence::closed(edge::EdgeConnectionId id) {
    const auto found = members_.find(id);
    if (found == members_.end()) return;
    auto& member = found->second;
    if (member.scheduled) renewals_.erase(*member.scheduled);
    if (member.dispatched) {
        if (leaving_.size() == leave_capacity) {
            leaving_.pop_front();
            metrics_.counter_add("realm_friend_leave_overflow_total");
        }
        member.update.set_leaving(true);
        member.update.clear_watch_updates();
        leaving_.push_back(std::move(member.update));
    }
    members_.erase(found);
}

RealmPresence::Batch RealmPresence::collect(Clock::time_point now) {
    Batch batch;
    auto& request = batch.request;
    request.set_operation(wire::SYNC_PRESENCE);
    request.mutable_actor()->set_realm_id(RealmSessions::realm_id);
    constexpr std::size_t capacity = common::friend_presence_batch;
    const auto slots = capacity - std::min(leaving_.size(), capacity / 2);
    for (const auto& [due, connection] : renewals_) {
        if (due > now || batch.connections.size() == slots) break;
        const auto& member = members_.at(connection);
        if (member.isolated && !batch.connections.empty()) break;
        batch.connections.push_back(connection);
        *request.add_presence_updates() = member.update;
        if (member.isolated) return batch;
    }
    for (const auto& update : leaving_) {
        if (request.presence_updates_size() == common::friend_presence_batch) break;
        *request.add_presence_updates() = update;
    }
    return batch;
}

void RealmPresence::notify(
    edge::EdgeConnectionId id, Member& member, const wire::PresenceState& state) {
    const auto& previous = member.previous;
    wire::FriendNotice notice;
    notice.set_pending_count(state.pending_count());
    notice.set_requests_changed(!previous || previous->requests_stamp() != state.requests_stamp() ||
                                previous->pending_count() != state.pending_count());
    notice.set_friends_changed(!previous || previous->friends_stamp() != state.friends_stamp());
    if (!notice.requests_changed() && !notice.friends_changed()) return;
    member.previous = state;
    outbox_.send(id, common::encode_friend_notice(notice));
    metrics_.counter_add("realm_friend_notices_total");
}

void RealmPresence::received(const Batch& batch, Clock::time_point now) {
    const bool valid = valid_states(batch.request, batch.reply);
    if (!valid) metrics_.counter_add("realm_friend_sync_failures_total");
    int updated = 0;
    int state = 0;
    for (const auto connection : batch.connections) {
        const auto& sent = batch.request.presence_updates(updated++);
        const auto* snapshot = valid && sent.watch_updates()
            ? &batch.reply.presence_states(state++) : nullptr;
        const auto found = members_.find(connection);
        if (found == members_.end()) continue;
        auto& member = found->second;
        if (member.update.session_id() != sent.session_id()) continue;
        if (!valid || (snapshot && snapshot->snapshot_unavailable())) {
            member.previous.reset();
            if (valid) metrics_.counter_add("realm_friend_snapshot_failures_total");
        } else if (snapshot) {
            notify(connection, member, *snapshot);
        }
        member.isolated = batch.reply.status() == wire::FORBIDDEN;
        const bool just_subscribed = !sent.watch_updates() && member.update.watch_updates();
        const auto due = just_subscribed ? now : now + common::friend_presence_refresh;
        member.scheduled = renewals_.emplace(due, connection);
    }
}

void RealmPresence::complete(std::size_t limit) {
    const auto now = Clock::now();
    for (auto& completion : pool_.drain(limit))
        received(completion.result, now);
    while (!leaving_.empty() || (!renewals_.empty() && renewals_.begin()->first <= now)) {
        if (pool_.in_flight() == pool_.capacity()) return;
        auto batch = collect(now);
        const auto deadline = now + common::friend_presence_refresh;
        const auto submitted = pool_.try_submit(next_id_++, [this, batch, deadline]() mutable {
            try {
                batch.reply = client_.call(batch.request, deadline).reply;
            } catch (const std::exception&) {
                batch.reply.set_status(wire::UNAVAILABLE);
            }
            return std::move(batch);
        });
        if (submitted != concurrency::WorkSubmitResult::Submitted) return;
        for (const auto connection : batch.connections) {
            auto& member = members_.at(connection);
            renewals_.erase(*member.scheduled);
            member.scheduled.reset();
            member.dispatched = true;
        }
        const auto sent = static_cast<std::size_t>(batch.request.presence_updates_size());
        for (auto i = batch.connections.size(); i < sent; ++i) leaving_.pop_front();
    }
}

}
