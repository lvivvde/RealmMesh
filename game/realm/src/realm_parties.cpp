#include "realmmesh/game/realm/realm_sessions.hpp"

#include "realmmesh/game/common/edge_protocol.hpp"
#include "realmmesh/game/realm/realm_scenes.hpp"

namespace realm::game::realm {
namespace {

using Command = common::PartyCommand;
using State = common::PartyState;

State invite_state(State::Status status, std::uint64_t relation_id,
                   const common::RealmCharacter& peer) {
    State state;
    state.set_status(status);
    state.set_relation_id(relation_id);
    state.set_peer_character_id(peer.character_id);
    state.set_peer_name(peer.name);
    return state;
}

bool can_end_relation(Command::Action action, State::Status status) {
    return (action == Command::DECLINE && status == State::INCOMING) ||
           (action == Command::CANCEL && status == State::OUTGOING) ||
           (action == Command::LEAVE && status == State::GROUPED);
}

State::PeerAccessory worn_accessory(const common::RealmCharacter& character) {
    if (character.star_chart_rubbing_equipped) return State::STAR_CHART_RUBBING;
    if (character.training_token_equipped) return State::TRAINING_TOKEN;
    return State::ACCESSORY_NONE;
}

}  // namespace

bool RealmSessions::refresh_party_peer(State& view, edge::EdgeConnectionId peer_id) const {
    const auto accessory = worn_accessory(*sessions_.at(peer_id).character);
    const auto shard = scenes_ ? scenes_->confirmed_shard(peer_id) : 0;
    if (view.peer_accessory() == accessory && view.peer_shard_id() == shard) return false;
    view.set_peer_accessory(accessory);
    view.set_peer_shard_id(shard);
    return true;
}

void RealmSessions::process_party(edge::EdgeConnectionId id, Session& session,
                                  const PartyRequest& command, std::uint64_t request_id) {
    const auto reject = [&] {
        send_error(id, request_id, common::edge_error_party_unavailable,
                   "party action unavailable");
    };
    const auto self = session.character->character_id;
    auto& party = session.party;
    switch (command.action) {
        case Command::GET:
            if (command.target_character_id || command.relation_id) return reject();
            party_sessions_.try_emplace(self, id);
            if (party.status() == State::GROUPED) {
                refresh_party_peer(party, party_sessions_.at(party.peer_character_id()));
            }
            break;
        case Command::INVITE: {
            const auto target = party_sessions_.find(command.target_character_id);
            if (command.relation_id || !command.target_character_id ||
                command.target_character_id == self || !party_sessions_.contains(self) ||
                party.status() != State::SOLO || target == party_sessions_.end() ||
                next_party_relation_id_ == 0) return reject();
            auto& peer = sessions_.at(target->second);
            if (peer.party.status() != State::SOLO) return reject();
            const auto relation_id = next_party_relation_id_++;
            auto outgoing = invite_state(State::OUTGOING, relation_id, *peer.character);
            auto incoming = invite_state(State::INCOMING, relation_id, *session.character);
            party.Swap(&outgoing);
            peer.party.Swap(&incoming);
            outbox_.send(target->second, common::encode_party_changed(peer.party));
            break;
        }
        case Command::ACCEPT:
        case Command::DECLINE:
        case Command::CANCEL:
        case Command::LEAVE: {
            if (command.target_character_id || !command.relation_id ||
                command.relation_id != party.relation_id()) return reject();
            const auto peer_id = party_sessions_.at(party.peer_character_id());
            auto& peer = sessions_.at(peer_id).party;
            if (command.action == Command::ACCEPT && party.status() == State::INCOMING) {
                party.set_status(State::GROUPED);
                peer.set_status(State::GROUPED);
                refresh_party_peer(party, peer_id);
                refresh_party_peer(peer, id);
            } else if (can_end_relation(command.action, party.status())) {
                party.Clear();
                peer.Clear();
            } else {
                return reject();
            }
            outbox_.send(peer_id, common::encode_party_changed(peer));
            break;
        }
        default:
            return reject();
    }
    outbox_.send(id, common::encode(party, request_id));
}

void RealmSessions::publish_party_member(edge::EdgeConnectionId member_id) {
    const auto member = sessions_.find(member_id);
    if (member == sessions_.end() || member->second.party.status() != State::GROUPED) return;
    const auto peer_id = party_sessions_.at(member->second.party.peer_character_id());
    auto& peer = sessions_.at(peer_id).party;
    if (refresh_party_peer(peer, member_id)) {
        outbox_.send(peer_id, common::encode_party_changed(peer));
    }
}

void RealmSessions::disconnect_party(const Session& session) {
    if (!session.character) return;
    party_sessions_.erase(session.character->character_id);
    if (session.party.status() == State::SOLO) return;
    const auto peer_id = party_sessions_.at(session.party.peer_character_id());
    auto& peer = sessions_.at(peer_id).party;
    peer.Clear();
    outbox_.send(peer_id, common::encode_party_changed(peer));
}

}  // namespace realm::game::realm
