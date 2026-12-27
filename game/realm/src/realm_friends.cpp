#include "realm_friends.hpp"

#include "realmmesh/game/common/friend_protocol.hpp"

#include <stdexcept>
#include <utility>

namespace realm::game::realm {
namespace wire = common::friend_wire;

RealmFriends::RealmFriends(
    RealmOutbox& outbox,
    const cluster::ServiceDiscoveryConfig& discovery,
    const RealmConfig::Friends& config,
    observability::MetricsRegistry& metrics)
    : outbox_(outbox),
      registry_(cluster::make_etcd_registry_options(discovery)),
      client_(registry_, {.ca_file = config.ca_file,
                          .certificate_chain_file = config.certificate_file,
                          .private_key_file = config.private_key_file,
                          .server_identities = config.server_identities}),
      presence_(outbox, client_, metrics) {}

RealmFriends::~RealmFriends() {
    client_.stop();
    pool_.stop();
}

void RealmFriends::selected(
    edge::EdgeConnectionId id, std::uint64_t account, std::uint64_t character) {
    presence_.selected(id, account, character);
}

void RealmFriends::submit(
    RealmSessions& sessions, edge::EdgeConnectionId id, std::uint64_t request_id,
    wire::FriendCommand command) {
    const auto operation = command.operation();
    const auto respond = [&](wire::Status status) {
        wire::FriendCommandResult result;
        result.set_status(status);
        outbox_.send(id, common::encode_friend_command_result(result, request_id, operation));
    };
    if (operation == wire::WATCH_UPDATES)
        return respond(presence_.watch(id) ? wire::OK : wire::FORBIDDEN);
    if (pending_.contains(id)) return respond(wire::BUSY);
    wire::FriendRequest request;
    request.set_operation(command.operation());
    const bool mutation = command.has_target();
    if (mutation) {
        *request.mutable_target() = command.target();
        request.set_mutation_id(command.mutation_id());
        request.set_issued_at_ms(command.issued_at_ms());
    }
    auto call = sessions.prepare_friend_call(
        id, std::move(request), std::chrono::steady_clock::now() + common::friend_call_timeout);
    if (!call) return respond(wire::FORBIDDEN);
    const auto job = next_id_++;
    const auto submitted = pool_.try_submit(
        job, [this, call = std::move(call), id, request_id, mutation, operation] {
            wire::FriendCommandResult result;
            try {
                auto response = call(client_);
                if (!response.reply.presence_states().empty() ||
                    !response.reply.unknown_fields().empty())
                    throw std::runtime_error("unexpected friend reply fields");
                result.set_status(response.reply.status());
                result.set_outcome_unknown(response.outcome_unknown);
                result.mutable_entries()->Swap(response.reply.mutable_entries());
            } catch (const std::exception&) {
                result.set_status(wire::UNAVAILABLE);
                result.set_outcome_unknown(mutation);
            }
            return Response{
                id, common::encode_friend_command_result(result, request_id, operation)};
        });
    if (submitted != concurrency::WorkSubmitResult::Submitted)
        return respond(wire::BUSY);
    pending_.emplace(id, job);
}

void RealmFriends::complete(std::size_t limit) {
    for (auto& completion : pool_.drain(limit)) {
        auto& response = completion.result;
        const auto found = pending_.find(response.connection);
        if (found == pending_.end() || found->second != completion.id) continue;
        pending_.erase(found);
        outbox_.send(response.connection, std::move(response.payload));
    }
    presence_.complete(limit);
}

void RealmFriends::closed(edge::EdgeConnectionId id) {
    presence_.closed(id);
    const auto found = pending_.find(id);
    if (found == pending_.end()) return;
    pool_.cancel(found->second);
    pending_.erase(found);
}

}
