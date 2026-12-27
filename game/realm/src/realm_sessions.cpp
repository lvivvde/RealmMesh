#include "realmmesh/game/realm/realm_sessions.hpp"
#include "realmmesh/game/common/isolated_character_data.hpp"

#include "realmmesh/edge/edge_runtime.hpp"
#include "realmmesh/game/common/chat_protocol.hpp"
#include "realmmesh/game/common/edge_protocol.hpp"
#include "realmmesh/game/common/friend_client.hpp"
#include "realmmesh/game/common/friend_protocol.hpp"
#include "realm_friends.hpp"
#include "realmmesh/game/common/scene_protocol.hpp"
#include "realmmesh/game/realm/character_name.hpp"
#include "realmmesh/game/realm/realm_chat.hpp"
#include "realmmesh/game/realm/realm_scenes.hpp"
#include "realmmesh/game/realm/training_rule.hpp"
#include "realmmesh/observability/logger.hpp"

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <type_traits>
#include <utility>

namespace realm::game::realm {
namespace {

template <typename... Visitors>
struct Overloaded : Visitors... {
    using Visitors::operator()...;
};
template <typename... Visitors>
Overloaded(Visitors...) -> Overloaded<Visitors...>;

bool within_npc_reach(const common::SceneLocation& location, const common::SceneLocation& npc) {
    const auto dx = static_cast<std::int64_t>(location.x) - npc.x;
    const auto dy = static_cast<std::int64_t>(location.y) - npc.y;
    return location.shard_id == npc.shard_id && std::abs(dx) + std::abs(dy) <= 2;
}

}

void EdgeRuntimeRealmOutbox::send(
    edge::EdgeConnectionId session, std::vector<std::byte> payload) {
    if (runtime_.try_send(session, payload) != edge::QueueResult::Queued) {
        static_cast<void>(runtime_.try_close(session));
    }
}

void EdgeRuntimeRealmOutbox::close(edge::EdgeConnectionId session) {
    static_cast<void>(runtime_.try_close(session));
}

RealmSessions::RealmSessions(
    TrainingRule& rule,
    RealmOutbox& outbox,
    const RealmConfig& config,
    observability::Logger* logger,
    RealmScenes* scenes,
    RealmChat* chat,
    RealmFriends* friends)
    : scenes_(scenes),
      chat_(chat),
      friends_(friends),
      rule_(rule),
      outbox_(outbox),
      config_(config),
      logger_(logger),
      pool_(config.data_workers, config.data_capacity) {}

RealmSessions::RealmSessions(
    common::RealmCharacterStore& store,
    TrainingRule& rule,
    RealmOutbox& outbox,
    const RealmConfig& config)
    : RealmSessions(rule, outbox, config) {
    local_store_ = &store;
}

RealmSessions::~RealmSessions() = default;

void RealmSessions::enter(
    edge::EdgeConnectionId session, std::uint64_t account_id) {
    closed(session);
    if (const auto online = online_.find(account_id);
        online != online_.end() && online->second != session) {
        const auto displaced = online->second;
        outbox_.send(displaced, common::encode(common::RealmSessionDisplaced{}));
        outbox_.close(displaced);
        closed(displaced);
    }
    online_[account_id] = session;
    sessions_[session] = Session{.account_id = account_id};
}

void RealmSessions::closed(edge::EdgeConnectionId session) {
    const auto found = sessions_.find(session);
    if (found == sessions_.end()) return;
    if (const auto online = online_.find(found->second.account_id);
        online != online_.end() && online->second == session) {
        online_.erase(online);
    }
    disconnect_party(found->second);
    if (friends_) friends_->closed(session);
    if (chat_) chat_->closed(session);
    if (scenes_ != nullptr) scenes_->closed(session);
    sessions_.erase(found);
}

bool RealmSessions::contains(edge::EdgeConnectionId session) const {
    return sessions_.contains(session);
}

std::optional<RealmSessionPhase> RealmSessions::phase(
    edge::EdgeConnectionId session) const {
    const auto found = sessions_.find(session);
    if (found == sessions_.end()) return std::nullopt;
    return found->second.phase;
}

RealmSessions::FriendCall RealmSessions::prepare_friend_call(
    edge::EdgeConnectionId id,
    common::friend_wire::FriendRequest request,
    std::chrono::steady_clock::time_point deadline) {
    if (request.account_id() != 0 || request.has_actor() ||
        !request.presence_updates().empty() ||
        request.operation() < common::friend_wire::APPLY ||
        request.operation() > common::friend_wire::UNBLOCK)
        return {};
    const auto found = sessions_.find(id);
    if (found == sessions_.end()) return {};
    auto& session = found->second;
    if (session.phase != RealmSessionPhase::InGame || !session.character) return {};
    if (!session.friend_authorization)
        session.friend_authorization = std::make_shared<FriendAuthorization>();
    request.set_account_id(session.account_id);
    request.mutable_actor()->set_realm_id(realm_id);
    request.mutable_actor()->set_character_id(session.character->character_id);
    return [authorization = std::weak_ptr{session.friend_authorization},
            request = std::move(request), deadline](common::FriendClient& client) {
        if (authorization.expired())
            return common::FriendCallResult{
                .reply = common::friend_result(common::friend_wire::FORBIDDEN),
                .instance_id = {},
                .state = common::FriendCallState::IdentityRejected};
        return client.call(request, deadline);
    };
}

bool RealmSessions::handle(
    edge::EdgeConnectionId id, std::span<const std::byte> payload) {
    if (common::chat_message_id(payload)) {
        const auto found = sessions_.find(id);
        if (found == sessions_.end()) return false;
        const auto type = static_cast<int>(*common::chat_message_id(payload));
        if (type != 1701 && type != 1703) return false;
        if (found->second.phase != RealmSessionPhase::InGame) {
            send_error(
                id,
                common::chat_request_id(payload).value_or(0),
                common::chat_error_character_not_selected,
                "character not selected");
            return true;
        }
        if (!common::decode_get_chat_state(payload) &&
            !common::decode_send_chat(payload)) {
            send_error(
                id,
                common::chat_request_id(payload).value_or(0),
                common::chat_error_invalid_request,
                "invalid chat request");
            return true;
        }
        return chat_ && chat_->handle(id, payload);
    }
    if (scenes_ != nullptr && common::scene_message_id(payload)) {
        const auto found = sessions_.find(id);
        if (found == sessions_.end()) return false;
        const auto kind = static_cast<int>(*common::scene_message_id(payload));
        const bool supported =
            kind == 1501 || kind == 1503 || kind == 1504 || kind == 1507;
        if (!supported) return false;
        if (found->second.phase != RealmSessionPhase::InGame) {
            send_error(
                id,
                common::scene_request_id(payload).value_or(0),
                common::edge_error_phase_mismatch,
                "character not selected");
            return true;
        }
        if (!common::decode_enter_scene(payload) &&
            !common::decode_move_in_scene(payload) &&
            !common::decode_get_scene_state(payload) &&
            !common::decode_transfer_scene(payload)) {
            send_error(
                id,
                common::scene_request_id(payload).value_or(0),
                (kind == 1503 || kind == 1507)
                    ? common::scene_error_invalid_target
                    : common::scene_error_invalid_seq,
                "invalid scene request");
            return true;
        }
        return scenes_->handle(id, payload);
    }
    const auto message = common::realm_message_id(payload);
    const auto found = sessions_.find(id);
    if (found == sessions_.end()) return false;
    if (!message) {
        auto decoded = common::decode_friend_command(payload);
        if (!decoded) return false;
        auto& [request_id, command] = *decoded;
        if (found->second.phase != RealmSessionPhase::InGame) {
            send_error(id, request_id, common::edge_error_phase_mismatch, "character not selected");
        } else if (friends_) {
            friends_->submit(*this, id, request_id, std::move(command));
        } else {
            common::friend_wire::FriendCommandResult unavailable;
            unavailable.set_status(common::friend_wire::UNAVAILABLE);
            outbox_.send(id, common::encode_friend_command_result(unavailable, request_id));
        }
        return true;
    }

    using common::RealmMessageId;
    std::optional<Request> request;
    switch (*message) {
        case RealmMessageId::MESSAGE_ID_C2S_LIST_CHARACTERS:
            if (const auto decoded = common::decode_list_characters(payload)) {
                request = Request{.body = ListRequest{}};
            }
            break;
        case RealmMessageId::MESSAGE_ID_C2S_CREATE_CHARACTER:
            if (const auto decoded = common::decode_create_character(payload)) {
                request = Request{.body = CreateRequest{.name = decoded->name()}};
            }
            break;
        case RealmMessageId::MESSAGE_ID_C2S_SELECT_CHARACTER:
            if (const auto decoded = common::decode_select_character(payload)) {
                request = Request{
                    .body = SelectRequest{
                        .character_id = decoded->character_id()}};
            }
            break;
        case RealmMessageId::MESSAGE_ID_C2S_TRAIN:
            if (const auto decoded = common::decode_train(payload)) {
                request = Request{.body = TrainRequest{.seq = decoded->seq()}};
            }
            break;
        case RealmMessageId::MESSAGE_ID_C2S_EXPEDITION_LETTER:
            if (const auto decoded = common::decode_expedition_letter_request(payload)) {
                using Letter = common::ExpeditionLetterRequest;
                if (decoded->action() != Letter::ACCEPT && decoded->action() != Letter::DELIVER) {
                    send_error(id, common::realm_request_id(payload).value_or(0),
                               common::edge_error_expedition_letter_unavailable,
                               "invalid expedition letter action");
                    return true;
                }
                request = Request{.body = LetterRequest{decoded->action() == Letter::DELIVER}};
            }
            break;
        case RealmMessageId::MESSAGE_ID_C2S_REDEEM_CAMP_SUPPLY:
            if (const auto decoded = common::decode_redeem_camp_supply(payload)) {
                request = Request{.body = SupplyRequest{decoded->target_count()}};
            }
            break;
        case RealmMessageId::MESSAGE_ID_C2S_SET_TRAINING_TOKEN_EQUIPPED:
        case RealmMessageId::MESSAGE_ID_C2S_SET_STAR_CHART_RUBBING_EQUIPPED: {
            const auto parse = [&](const auto& decoded, Accessory item) {
                if (!decoded) return false;
                if (decoded->has_equipped())
                    request = Request{.body = EquipmentRequest{item, decoded->equipped()}};
                else
                    send_error(id, common::realm_request_id(payload).value_or(0),
                               common::edge_error_equipment_unavailable,
                               "equipment state is required");
                return true;
            };
            const bool handled =
                *message == RealmMessageId::MESSAGE_ID_C2S_SET_TRAINING_TOKEN_EQUIPPED
                ? parse(common::decode_set_training_token_equipped(payload), Accessory::TrainingToken)
                : parse(common::decode_set_star_chart_rubbing_equipped(payload), Accessory::StarChartRubbing);
            if (!request) return handled;
            break;
        }
        case RealmMessageId::MESSAGE_ID_C2S_PARTY_COMMAND:
            if (const auto decoded = common::decode_party_command(payload)) {
                request = Request{.body = PartyRequest{
                    decoded->action(), decoded->target_character_id(), decoded->relation_id()}};
            }
            break;
        default:
            return false;
    }
    if (!request.has_value()) return false;
    request->request_id = common::realm_request_id(payload).value_or(0);
    auto& session = found->second;
    if (session.phase == RealmSessionPhase::InGame &&
        std::holds_alternative<CreateRequest>(request->body)) {
        send_error(id, request->request_id, common::edge_error_phase_mismatch,
                   "character already selected");
        return true;
    }
    request->accepted_at = std::chrono::steady_clock::now();
    expire_data_requests();
    const auto pending =
        session.waiting.size() + (session.pending_data ? std::size_t{1} : 0);
    if (pending >= config_.max_pending_per_session) {
        send_error(
            id,
            request->request_id,
            common::edge_error_throttled,
            "too many pending realm requests",
            static_cast<std::uint32_t>(config_.retry_after.count()));
        return true;
    }
    if (!std::holds_alternative<PartyRequest>(request->body)) {
        request->work_deadline =
            request->accepted_at + (config_.data_request_timeout - config_.data_cleanup_reserve);
        next_data_deadline_ = std::min(next_data_deadline_, request->work_deadline);
    }
    session.waiting.push_back(std::move(*request));
    process_next(id, session);
    return true;
}

std::optional<edge::EdgeConnectionId> RealmSessions::replacement_session(
    const PendingData& data) const {
    if (data.selected_character_id == 0) return std::nullopt;
    const auto current = online_.find(data.account_id);
    if (current == online_.end()) return std::nullopt;
    return current->second;
}

void RealmSessions::expire_data_requests() {
    using Clock = std::chrono::steady_clock;
    if (next_data_deadline_ == Clock::time_point::max()) return;
    const auto now = Clock::now();
    if (now < next_data_deadline_) return;
    next_data_deadline_ = Clock::time_point::max();
    const auto expired = [&](const Request& request) {
        if (request.work_deadline <= now) return true;
        next_data_deadline_ = std::min(next_data_deadline_, request.work_deadline);
        return false;
    };
    const auto reject = [&](edge::EdgeConnectionId id, const Request& request) {
        send_error(id, request.request_id, common::edge_error_realm_data_unavailable,
                   "player data deadline exceeded");
    };
    for (auto& [id, session] : sessions_) {
        std::erase_if(session.waiting, [&](const Request& request) {
            if (!expired(request)) return false;
            reject(id, request);
            return true;
        });
    }
    std::vector<edge::EdgeConnectionId> ready;
    for (auto it = pending_.begin(); it != pending_.end();) {
        const auto& data = it->second;
        if (!expired(data.request) || !pool_.try_cancel_queued(it->first)) {
            ++it;
            continue;
        }
        const auto found = sessions_.find(data.session);
        if (found != sessions_.end() && found->second.pending_data == it->first) {
            found->second.pending_data.reset();
            reject(data.session, data.request);
            ready.push_back(data.session);
        } else if (const auto current = replacement_session(data)) {
            ready.push_back(*current);
        }
        it = pending_.erase(it);
    }
    for (const auto id : ready) process_next(id, sessions_.at(id));
}

void RealmSessions::complete(std::size_t max_completions) {
    expire_data_requests();
    if (scenes_ != nullptr) {
        for (const auto member : scenes_->complete(max_completions))
            publish_party_member(member);
    }
    if (chat_) chat_->complete(max_completions);
    if (friends_) friends_->complete(max_completions);
    for (auto& completion : pool_.drain(max_completions)) {
        const auto pending = pending_.find(completion.id);
        if (pending == pending_.end()) continue;
        const auto data = std::move(pending->second);
        pending_.erase(pending);

        const auto found = sessions_.find(data.session);
        if (found == sessions_.end() || found->second.pending_data != completion.id) {
            if (const auto current = replacement_session(data)) {
                process_next(*current, sessions_.at(*current));
            }
            continue;
        }
        auto& session = found->second;
        session.pending_data.reset();
        static_cast<void>(guarded(data.session, data.request, [&] {
            finish(data.session, session, data.request, completion.result);
            return false;
        }));
        process_next(data.session, session);
    }
}

void RealmSessions::process_next(edge::EdgeConnectionId id, Session& session) {
    while (!session.pending_data && !session.waiting.empty()) {
        // 顶替或断线不取消旧写。选中同一角色前等写完成，再由正常选角读取库中摘要。
        const auto* select = std::get_if<SelectRequest>(&session.waiting.front().body);
        if (select && select->character_id != 0 && session.phase == RealmSessionPhase::Selecting &&
            std::ranges::any_of(pending_, [&](const auto& entry) {
                return entry.second.account_id == session.account_id &&
                       entry.second.selected_character_id == select->character_id;
            })) return;
        const auto request = std::move(session.waiting.front());
        session.waiting.pop_front();
        if (request.work_deadline <= std::chrono::steady_clock::now()) {
            send_error(id, request.request_id, common::edge_error_realm_data_unavailable,
                       "player data deadline exceeded");
            continue;
        }
        static_cast<void>(guarded(
            id, request, [&] { return process(id, session, request); }));
    }
}

template <typename Step>
bool RealmSessions::guarded(
    edge::EdgeConnectionId id, const Request& request, Step&& step) {
    try {
        return step();
    } catch (const std::exception& error) {
        if (logger_ != nullptr) {
            static_cast<void>(logger_->error(
                "realm_training_rule_failed",
                "realm training rule raised an error",
                {observability::field("session_id", id.value),
                 observability::field("error", std::string(error.what()))}));
        }
        send_error(
            id,
            request.request_id,
            common::edge_error_realm_data_unavailable,
            "realm request failed");
        return false;
    }
}

bool RealmSessions::process(
    edge::EdgeConnectionId id, Session& session, const Request& request) {
    const bool selecting = session.phase == RealmSessionPhase::Selecting;
    const auto account_id = session.account_id;
    const auto mismatch = [&] {
        send_error(
            id,
            request.request_id,
            common::edge_error_phase_mismatch,
            selecting ? "character not selected" : "character already selected");
        return false;
    };

    return std::visit(
        Overloaded{
            [&](const PartyRequest& command) {
                if (selecting || !session.character) return mismatch();
                process_party(id, session, command, request.request_id);
                return false;
            },
            [&](const ListRequest&) {
                if (!selecting) return mismatch();
                return submit(id, session, request, [account_id](auto& store) {
                    return DataResult{
                        .ok = true,
                        .value = store.list_characters(account_id, realm_id)};
                });
            },
            [&](const CreateRequest& create) {
                if (!selecting) return mismatch();
                if (!is_valid_character_name(create.name)) {
                    send_error(
                        id,
                        request.request_id,
                        common::edge_error_invalid_character_name,
                        "invalid character name");
                    return false;
                }
                return submit(
                    id, session, request,
                    [account_id, name = create.name](auto& store) {
                        return DataResult{
                            .ok = true,
                            .value = store.create_character(
                                account_id,
                                realm_id,
                                name,
                                max_characters_per_account)};
                    });
            },
            [&](const SelectRequest& select) {
                if (!selecting) return mismatch();
                if (select.character_id == 0) {
                    send_error(
                        id,
                        request.request_id,
                        common::edge_error_character_not_owned,
                        "character not owned");
                    return false;
                }
                return submit(
                    id,
                    session,
                    request,
                    [account_id, character_id = select.character_id](auto& store) {
                        return DataResult{
                            .ok = true,
                            .value = store.choose_character(
                                account_id, realm_id, character_id)};
                    });
            },
            [&](const LetterRequest& letter) {
                if (selecting || !session.character) return mismatch();
                const auto location = config_.expedition_letter_enabled && scenes_
                    ? scenes_->confirmed_location(id) : std::nullopt;
                const auto& npc = letter.deliver ? config_.expedition_letter_keeper
                                                 : config_.expedition_letter_guide;
                if (!location || !within_npc_reach(*location, npc)) {
                    send_error(id, request.request_id, common::edge_error_expedition_letter_unavailable,
                               "expedition letter NPC is not within reach");
                    return false;
                }
                return submit(id, session, request,
                    [account_id, character_id = session.character->character_id,
                     deliver = letter.deliver](auto& store) {
                        return DataResult{.ok = true,
                            .value = store.update_expedition_letter(account_id, realm_id, character_id, deliver)};
                    });
            },
            [&](const SupplyRequest& supply) {
                if (selecting || !session.character) return mismatch();
                const auto location = config_.camp_supply_enabled && scenes_
                    ? scenes_->confirmed_location(id) : std::nullopt;
                if (supply.target_count == 0 || !location ||
                    !within_npc_reach(*location, config_.camp_supply_trainer)) {
                    send_error(id, request.request_id, common::edge_error_camp_supply_unavailable,
                               "invalid camp supply target or trainer out of reach");
                    return false;
                }
                return submit(id, session, request,
                    [account_id, character_id = session.character->character_id, supply](auto& store) {
                        return DataResult{.ok = true,
                            .value = store.redeem_camp_supply(account_id, realm_id, character_id, supply.target_count)};
                    });
            },
            [&](const EquipmentRequest& equipment) {
                if (selecting || !session.character) return mismatch();
                return submit(id, session, request,
                    [account_id, character_id = session.character->character_id,
                     equipment](auto& store) {
                        auto character = equipment.item == Accessory::TrainingToken
                            ? store.set_training_token_equipped(account_id, realm_id, character_id, equipment.equipped)
                            : store.set_star_chart_rubbing_equipped(account_id, realm_id, character_id, equipment.equipped);
                        return DataResult{.ok = true, .value = std::move(character)};
                    });
            },
            [&](const TrainRequest& train) {
                if (selecting || !session.character.has_value()) {
                    return mismatch();
                }
                const auto& character = *session.character;
                if (train.seq == character.last_training_seq) {
                    send_train_result(id, request.request_id, character, true);
                    return false;
                }
                if (train.seq != character.last_training_seq + 1) {
                    send_error(
                        id,
                        request.request_id,
                        common::edge_error_invalid_training_seq,
                        "invalid training seq");
                    return false;
                }
                const auto exp = rule_.train(character.exp);
                if (!exp.has_value()) {
                    send_error(
                        id,
                        request.request_id,
                        common::edge_error_max_level,
                        "character is at max level");
                    return false;
                }
                const common::TrainingWrite write{
                    .account_id = account_id,
                    .realm_id = realm_id,
                    .character_id = character.character_id,
                    .seq = train.seq,
                    .exp = *exp,
                };
                return submit(id, session, request, [write](auto& store) {
                    return DataResult{
                        .ok = true, .value = store.record_training(write)};
                });
            },
        },
        request.body);
}

bool RealmSessions::submit(
    edge::EdgeConnectionId id,
    Session& session,
    const Request& request,
    std::function<DataResult(common::RealmCharacterStore&)> job) {
    const auto throttle = [&] {
        send_error(
            id,
            request.request_id,
            common::edge_error_throttled,
            "realm data access is saturated",
            static_cast<std::uint32_t>(config_.retry_after.count()));
        return false;
    };
    if (pool_.in_flight() >= pool_.capacity()) return throttle();

    const auto data_id = next_data_id_++;
    auto guarded = [this, job = std::move(job), deadline = request.work_deadline]() noexcept {
        try {
            if (std::chrono::steady_clock::now() >= deadline)
                return DataResult{.error = "player data deadline exceeded"};
            if (local_store_) return job(*local_store_);
            auto store = common::isolated_character_store(config_.player_data, deadline);
            return job(*store);
        } catch (const std::exception& error) {
            return DataResult{.error = error.what(), .released_at = std::chrono::steady_clock::now()};
        } catch (...) {
            return DataResult{.error = "unknown error", .released_at = std::chrono::steady_clock::now()};
        }
    };
    switch (pool_.try_submit(data_id, std::move(guarded))) {
        case concurrency::WorkSubmitResult::Submitted:
            pending_.emplace(
                data_id,
                PendingData{
                    .session = id,
                    .account_id = session.account_id,
                    // 游戏中提交的存储任务可更新角色摘要，新会话选角须等待它们完成。
                    .selected_character_id = session.character ? session.character->character_id : 0,
                    .request = request});
            session.pending_data = data_id;
            return true;
        case concurrency::WorkSubmitResult::Full:
            return throttle();
        case concurrency::WorkSubmitResult::Stopped:
            break;
    }
    send_error(
        id,
        request.request_id,
        common::edge_error_realm_data_unavailable,
        "realm data unavailable");
    return false;
}

void RealmSessions::finish(
    edge::EdgeConnectionId id,
    Session& session,
    const Request& request,
    const DataResult& result) {
    if (!result.ok) {
        send_error(id, request.request_id, common::edge_error_realm_data_unavailable,
                   "realm data unavailable");
        if (!logger_) return;
        using namespace std::chrono;
        if (result.released_at == steady_clock::time_point{}) {
            static_cast<void>(logger_->warn(
                "realm_data_unavailable", "realm character data access failed",
                {observability::field("session_id", id.value),
                 observability::field("request_id", request.request_id),
                 observability::field("error", result.error)}));
            return;
        }
        const auto submitted_at = steady_clock::now();
        const auto elapsed = [&](steady_clock::time_point instant) {
            return duration_cast<microseconds>(instant - request.accepted_at).count();
        };
        static_cast<void>(logger_->warn(
            "realm_data_unavailable", "realm character data access failed",
            {observability::field("session_id", id.value),
             observability::field("request_id", request.request_id),
             observability::field("released_us", elapsed(result.released_at)),
             observability::field("outbox_us", elapsed(submitted_at))}));
        return;
    }

    std::visit(
        Overloaded{
            [](const PartyRequest&) {},  // 队伍动作在帧线程内同步完成。
            [&](const ListRequest&) {
                const auto& roster =
                    std::get<common::CharacterRoster>(result.value);
                common::CharacterList list;
                for (const auto& character : roster.characters) {
                    *list.add_characters() = summary(character);
                }
                list.set_last_selected_character_id(
                    roster.last_selected_character_id);
                outbox_.send(id, common::encode(list, request.request_id));
            },
            [&](const CreateRequest&) {
                const auto& created =
                    std::get<common::CreateCharacterResult>(result.value);
                switch (created.outcome) {
                    case common::CreateCharacterOutcome::Created: {
                        common::CharacterCreated reply;
                        *reply.mutable_character() = summary(created.character);
                        outbox_.send(
                            id, common::encode(reply, request.request_id));
                        return;
                    }
                    case common::CreateCharacterOutcome::NameTaken:
                        send_error(
                            id,
                            request.request_id,
                            common::edge_error_character_name_taken,
                            "character name taken");
                        return;
                    case common::CreateCharacterOutcome::LimitReached:
                        send_error(
                            id,
                            request.request_id,
                            common::edge_error_character_limit_reached,
                            "character limit reached");
                        return;
                }
            },
            [&](const SelectRequest&) {
                const auto& chosen =
                    std::get<std::optional<common::RealmCharacter>>(result.value);
                if (!chosen.has_value()) {
                    send_error(
                        id,
                        request.request_id,
                        common::edge_error_character_not_owned,
                        "character not owned");
                    return;
                }
                common::CharacterSelected reply;
                *reply.mutable_character() = summary(*chosen);
                reply.set_training_seq(chosen->last_training_seq);
                session.character = *chosen;
                session.phase = RealmSessionPhase::InGame;
                if (scenes_ != nullptr)
                    scenes_->selected(
                        id,
                        common::SceneCharacterKey{
                            session.account_id,
                            realm_id,
                            chosen->character_id});
                if (chat_) chat_->selected(id, chosen->character_id);
                if (friends_)
                    friends_->selected(id, session.account_id, chosen->character_id);
                outbox_.send(id, common::encode(reply, request.request_id));
            },
            [&](const LetterRequest& letter) {
                const auto& character =
                    std::get<std::optional<common::RealmCharacter>>(result.value);
                if (!character) {
                    send_error(id, request.request_id, common::edge_error_character_not_owned,
                               "character not owned");
                    return;
                }
                session.character = *character;
                if (letter.deliver && character->expedition_letter_stage != 2) {
                    send_error(id, request.request_id, common::edge_error_expedition_letter_unavailable,
                               "expedition letter has not been accepted");
                    return;
                }
                common::ExpeditionLetterResult reply;
                *reply.mutable_character() = summary(*character);
                outbox_.send(id, common::encode(reply, request.request_id));
            },
            [&](const SupplyRequest& supply) {
                const auto& character = std::get<std::optional<common::RealmCharacter>>(result.value);
                if (!character) {
                    send_error(id, request.request_id, common::edge_error_character_not_owned,
                               "character not owned");
                    return;
                }
                session.character = *character;
                if (character->supply_packs != supply.target_count) {
                    send_error(id, request.request_id, common::edge_error_camp_supply_unavailable,
                               "camp supply target unavailable or insufficient spare training tokens");
                    return;
                }
                common::CampSupplyRedeemed reply;
                *reply.mutable_character() = summary(*character);
                outbox_.send(id, common::encode(reply, request.request_id));
            },
            [&](const EquipmentRequest& equipment) {
                const auto& character =
                    std::get<std::optional<common::RealmCharacter>>(result.value);
                if (!character) {
                    send_error(id, request.request_id, common::edge_error_character_not_owned,
                               "character not owned");
                    return;
                }
                session.character = *character;
                const bool token = equipment.item == Accessory::TrainingToken;
                const bool worn = token ? character->training_token_equipped
                                        : character->star_chart_rubbing_equipped;
                if (worn != equipment.equipped) {
                    send_error(id, request.request_id, common::edge_error_equipment_unavailable,
                               token ? "a training token is required" : "a star chart rubbing is required");
                    return;
                }
                const auto send_result = [&](auto reply) {
                    *reply.mutable_character() = summary(*character);
                    outbox_.send(id, common::encode(reply, request.request_id));
                };
                if (token) send_result(common::TrainingTokenEquipmentResult{});
                else send_result(common::StarChartRubbingEquipmentResult{});
                publish_party_member(id);
            },
            [&](const TrainRequest& train) {
                finish_train(
                    id,
                    session,
                    request,
                    train.seq,
                    std::get<std::optional<common::TrainingWriteResult>>(
                        result.value));
            },
        },
        request.body);
}

void RealmSessions::finish_train(
    edge::EdgeConnectionId id,
    Session& session,
    const Request& request,
    std::uint64_t seq,
    const std::optional<common::TrainingWriteResult>& write) {
    if (!write.has_value()) {
        send_error(
            id,
            request.request_id,
            common::edge_error_character_not_owned,
            "character not owned");
        return;
    }
    session.character = write->character;
    if (write->committed || write->character.last_training_seq == seq) {
        send_train_result(
            id, request.request_id, write->character, !write->committed);
        return;
    }
    send_error(
        id,
        request.request_id,
        common::edge_error_invalid_training_seq,
        "invalid training seq");
}

void RealmSessions::send_error(
    edge::EdgeConnectionId id,
    std::uint64_t request_id,
    int code,
    std::string_view message,
    std::uint32_t retry_after_seconds) {
    common::EdgeError error;
    error.set_code(static_cast<std::uint32_t>(code));
    error.set_message(std::string(message));
    error.set_retry_after_seconds(retry_after_seconds);
    outbox_.send(id, common::encode(error, request_id));
}

void RealmSessions::send_train_result(
    edge::EdgeConnectionId id,
    std::uint64_t request_id,
    const common::RealmCharacter& character,
    bool replayed) {
    common::TrainResult result;
    result.set_character_id(character.character_id);
    result.set_exp(character.exp);
    result.set_level(rule_.level(character.exp));
    result.set_seq(character.last_training_seq);
    result.set_replayed(replayed);
    result.set_training_tokens(character.training_tokens);
    outbox_.send(id, common::encode(result, request_id));
}

common::CharacterSummary RealmSessions::summary(
    const common::RealmCharacter& character) {
    common::CharacterSummary summary;
    summary.set_character_id(character.character_id);
    summary.set_name(character.name);
    summary.set_exp(character.exp);
    summary.set_level(rule_.level(character.exp));
    summary.set_training_tokens(character.training_tokens);
    summary.set_supply_packs(character.supply_packs);
    summary.set_expedition_letter_stage(character.expedition_letter_stage);
    summary.set_training_token_equipped(character.training_token_equipped);
    summary.set_star_chart_rubbing_equipped(character.star_chart_rubbing_equipped);
    return summary;
}

}
