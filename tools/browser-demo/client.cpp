#include <algorithm>
#include <cerrno>
#include <charconv>
#include <iostream>
#include <memory>
#include <optional>
#include <nlohmann/json.hpp>
#include <poll.h>
#include <random>
#include <stdexcept>
#include <unistd.h>
#include "adventure_view.hpp"
#include "friend_view.hpp"
#include "realmmesh/game/client/friend_session.hpp"
#include "realmmesh/game/client/party_session.hpp"
#include "realmmesh/game/client/scene_session.hpp"
#include "realmmesh/game/client/wire_login_transport.hpp"
#include "realmmesh/game/common/player_data_store.hpp"
#include "realmmesh/game/common/edge_protocol.hpp"

namespace client = realm::game::client;
using realm::game::common::PartyCommand;
using realm::game::common::PartyState;
using Json = nlohmann::json;
using namespace std::chrono_literals;

std::string realm_error(client::RealmCallStatus status, int code) {
    using namespace realm::game::common;
    if (status == client::RealmCallStatus::Displaced)
        return "账号已在其他设备登录，请重新进入游戏";
    if (status == client::RealmCallStatus::Disconnected)
        return "与 Realm 的连接已中断，请重新登录";
    if (status == client::RealmCallStatus::Malformed)
        return "无法确认 Realm 的应答，请重新登录以获取已保存的角色状态";
    switch (code) {
    case edge_error_invalid_character_name: return "角色名格式无效，请更换名字";
    case edge_error_character_name_taken: return "这个角色名已有人使用";
    case edge_error_character_limit_reached: return "角色数量已达到上限";
    case edge_error_character_not_owned: return "此账号无法选择这个角色";
    case edge_error_realm_data_unavailable: return "角色数据暂时不可用，请稍后重试";
    case edge_error_expedition_letter_unavailable: return "请确认任务阶段，并走到对应的任务 NPC 身边";
    case edge_error_camp_supply_unavailable: return "请在林教官身边使用两枚未佩戴的训练徽记，并确认当前补给包数量";
    case edge_error_party_unavailable: return "组队状态已变更或对方暂时无法组队，请查看当前队伍";
    case edge_error_equipment_unavailable: return "请先通过训练获得训练徽记";
    case edge_error_max_level: return "你已达到最高等级，可以继续探索场景";
    default: return "Realm 请求失败：" + std::to_string(code);
    }
}

template <class T>
T checked(client::RealmReply<T> reply) {
    if (!reply.ok()) throw std::runtime_error(realm_error(reply.status, reply.error_code));
    return std::move(reply.value);
}

Json render_character(const client::RealmCharacterView& character) {
    auto inventory = Json::array();
    if (character.training_tokens != 0) {
        inventory.push_back({{"id", "training_token"}, {"name", "训练徽记"},
                             {"quantity", character.training_tokens}});
    }
    if (character.expedition_letter_stage == 1) {
        inventory.push_back({{"id", "expedition_letter"}, {"name", "营地书信"}, {"quantity", 1}});
    } else if (character.expedition_letter_stage == 2) {
        inventory.push_back({{"id", "star_chart_rubbing"}, {"name", "星图拓片"}, {"quantity", 1}});
    }
    if (character.supply_packs != 0) {
        inventory.push_back({{"id", "camp_supply_pack"}, {"name", "营地补给包"},
                             {"quantity", character.supply_packs}});
    }
    return {{"id", std::to_string(character.character_id)}, {"name", character.name},
            {"level", character.level}, {"exp", character.exp},
            {"expeditionLetterStage", character.expedition_letter_stage},
            {"supplyPacks", std::to_string(character.supply_packs)},
            {"trainingTokenEquipped", character.training_token_equipped},
            {"starChartRubbingEquipped", character.star_chart_rubbing_equipped},
            {"inventory", std::move(inventory)}};
}

std::uint64_t positive_id(const std::string& text) {
    std::uint64_t id = 0;
    const char* end = text.data() + text.size();
    const auto [next, error] = std::from_chars(text.data(), end, id);
    if (error != std::errc{} || next != end || id == 0)
        throw std::runtime_error("编号必须为非零正整数");
    return id;
}

Json render_party(const PartyState& party) {
    const char* status;
    switch (party.status()) {
        case PartyState::SOLO: status = "solo"; break;
        case PartyState::INCOMING: status = "incoming"; break;
        case PartyState::OUTGOING: status = "outgoing"; break;
        case PartyState::GROUPED: status = "grouped"; break;
        default: throw std::runtime_error("无法识别 Realm 返回的队伍状态");
    }
    Json result = {{"status", status}, {"relationId", std::to_string(party.relation_id())},
                   {"peerId", std::to_string(party.peer_character_id())}, {"peerName", party.peer_name()}};
    if (party.status() == PartyState::GROUPED) {
        result["peerSceneId"] = std::to_string(party.peer_shard_id());
        switch (party.peer_accessory()) {
            case PartyState::ACCESSORY_NONE: result["peerAccessory"] = ""; break;
            case PartyState::TRAINING_TOKEN: result["peerAccessory"] = "training_token"; break;
            case PartyState::STAR_CHART_RUBBING: result["peerAccessory"] = "star_chart_rubbing"; break;
            default: break;
        }
    }
    return result;
}

PartyState current_party(client::PartySession& session, client::TimePoint deadline) {
    PartyCommand get;
    get.set_action(PartyCommand::GET);
    return checked(session.party_command(get, deadline));
}

std::uint64_t meeting_destination(const Json& req, const PartyState& party) {
    if (party.status() != PartyState::GROUPED ||
        req.value("relationId", Json{}) != std::to_string(party.relation_id()))
        throw std::runtime_error("队伍已变更，请查看当前队伍");
    const auto destination = party.peer_shard_id();
    if (destination == 0 ||
        req.value("peerSceneId", Json{}) != std::to_string(destination))
        throw std::runtime_error("队友所在场景已变更或待确认，请查看当前队伍");
    return destination;
}

PartyCommand party_action(const Json& req) {
    PartyCommand command;
    const auto action = req.at("action").get<std::string>();
    if (action == "invite") {
        if (req.contains("relationId")) throw std::runtime_error("发出邀请只需目标角色编号");
        command.set_action(PartyCommand::INVITE);
        command.set_target_character_id(positive_id(req.at("targetId").get<std::string>()));
    } else {
        if (action == "accept") command.set_action(PartyCommand::ACCEPT);
        else if (action == "decline") command.set_action(PartyCommand::DECLINE);
        else if (action == "cancel") command.set_action(PartyCommand::CANCEL);
        else if (action == "leave") command.set_action(PartyCommand::LEAVE);
        else throw std::runtime_error("未知的组队操作");
        if (req.contains("targetId")) throw std::runtime_error("处理队伍操作只需关系编号");
        command.set_relation_id(positive_id(req.at("relationId").get<std::string>()));
    }
    return command;
}

class PlayerDirectory {
public:
    realm::game::common::MongoPlayerDataStore& store() {
        if (!store_) {
            const char* uri = std::getenv("REALMMESH_MONGODB_URI");
            const char* database = std::getenv("REALMMESH_DEMO_REGISTER_DB");
            if (!uri || !database) throw std::runtime_error("缺少演示数据库配置");
            store_ = std::make_unique<realm::game::common::MongoPlayerDataStore>(uri, database);
        }
        return *store_;
    }

    void include_leaderboard(Json& out, bool refresh) {
        if (refresh || client::Clock::now() >= next_query_) {
            next_query_ = client::Clock::now() + 2s;
            try {
                Json rows = Json::array();
                // 本演示登录的 Realm 编号为 1。
                for (const auto& item : store().experience_leaderboard(1)) {
                    rows.push_back({{"rank", item.rank}, {"id", std::to_string(item.character_id)},
                                    {"name", item.name}, {"exp", item.exp},
                                    {"trainingTokenEquipped", item.training_token_equipped},
                                    {"starChartRubbingEquipped", item.star_chart_rubbing_equipped}});
                }
                rows_ = std::move(rows);
                available_ = true;
            } catch (const std::exception&) {
                available_ = false;
            }
        }
        out["leaderboard"] = rows_;
        out["leaderboardAvailable"] = available_;
    }
private:
    std::unique_ptr<realm::game::common::MongoPlayerDataStore> store_;
    client::TimePoint next_query_{};
    Json rows_ = Json::array();
    bool available_ = false;
};

class FriendUpdates {
public:
    void subscribe(client::FriendSession* friends, std::uint64_t owner) {
        if (!friends) return;
        try {
            browser_demo::wire::FriendCommand command;
            command.set_operation(browser_demo::wire::WATCH_UPDATES);
            const auto reply = friends->friend_command(command, client::Clock::now() + 5s);
            if (reply.ok() && reply.value.status() == browser_demo::wire::OK) {
                friends_ = friends;
                owner_ = owner;
            }
        } catch (const std::exception&) {
            friends_ = nullptr;
        }
    }

    bool read_command(std::string& line) {
        client::TimePoint deadline{};
        while (friends_) {
            try {
                const auto notice = friends_->poll_friend(deadline);
                if (friends_->displaced()) return false;
                if (notice) {
                    std::cout << browser_demo::friend_notice(owner_, *notice).dump() << std::endl;
                }
            } catch (const std::exception&) {
                friends_ = nullptr;
                break;
            }
            pollfd input{STDIN_FILENO, POLLIN, 0};
            const auto ready = ::poll(&input, 1, 40);
            if (ready > 0) break;
            if (ready < 0 && errno != EINTR) return false;
            deadline = client::Clock::now() + 2ms;
        }
        return static_cast<bool>(std::getline(std::cin, line));
    }

private:
    client::FriendSession* friends_{};
    std::uint64_t owner_{};
};

int main(int argc, char** argv) {
    if (argc != 4) return 2;
    const char* catalog_file = std::getenv("REALMMESH_DEMO_CATALOG");
    adventure::Catalog catalog;
    try {
        catalog = adventure::load_catalog(catalog_file ? catalog_file : REALMMESH_DEFAULT_DEMO_CATALOG);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    client::WireEndpoints endpoints;
    endpoints.login_verify_port = std::stoi(argv[1]);
    endpoints.queue_port = std::stoi(argv[2]);
    endpoints.verify_peer =
        std::getenv("REALMMESH_DEMO_SELF_SIGNED") == nullptr;
    client::WireEnterRealmRedeemer redeemer;
    client::WireLoginTransport transport(endpoints, redeemer);
    client::LoginChainConfig config;
    config.on_queue_position = [](std::uint64_t position) {
        std::cout << Json{{"position", position}}.dump() << std::endl;
    };
    config.gateway_endpoints.push_back(
        {.protocol = realm::network::TransportProtocol::TlsTcp,
         .host = "127.0.0.1",
         .port = static_cast<std::uint16_t>(std::stoi(argv[3])),
         .priority = 1});
    std::unique_ptr<client::RealmSession> session;
    FriendUpdates friend_updates;
    PlayerDirectory directory;
    std::optional<client::RealmSelection> selected;
    realm::game::common::SceneState state;
    PartyState party_state;
    client::TimePoint next_refresh{};
    const auto refresh_scene = [&](client::TimePoint deadline) {
        // 空时刻表示必须先同步恢复，即使上一轮操作已有成功回执。
        next_refresh = {};
        state = checked(session->scene()->get_scene_state(deadline));
        if (state.has_snapshot()) next_refresh = client::Clock::now() + 5s;
    };
    for (std::string line; friend_updates.read_command(line);) try {
            auto req = Json::parse(line);
            auto op = req.at("op").get<std::string>();
            auto deadline = client::Clock::now() + 5s;
            Json out;
            bool refresh_after_reply = false;
            if (op == "register" && !session) {
                const auto name = req.at("account").get<std::string>();
                const auto password = req.at("password").get<std::string>();
                if (name.size() < 3 || name.size() > 24 ||
                    name.find_first_not_of(
                        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") !=
                        std::string::npos ||
                    password.size() < 8 || password.size() > 72)
                    throw std::runtime_error(
                        "账号限 3–24 位字母、数字或下划线；口令限 8–72 字节");
                try {
                    std::random_device random;
                    auto id = std::uniform_int_distribution<std::uint64_t>(
                        1, INT64_MAX)(random);
                    directory.store().insert_account({id, name, password, false, true});
                } catch (const std::exception&) {
                    throw std::runtime_error(
                        "注册未完成：账号已存在或存储暂不可用");
                }
                std::cout << Json{{"registered", true}}.dump() << std::endl;
                continue;
            }
            if (op == "login" && !session) {
                client::LoginChain chain(transport, config);
                auto result = chain.run(
                    client::LoginRun::full(
                        req.at("account"),
                        req.at("password"),
                        client::Clock::now() + 60s));
                if (!result.succeeded())
                    throw std::runtime_error(
                        "登录失败：" + result.failure()->detail);
                session = std::move(
                    std::get<client::FullSuccess>(*result.success()).session);
                op = "list";
                deadline = client::Clock::now() + 5s;
            }
            if (!session) throw std::runtime_error("请先登录");
            if (op == "create") {
                checked(session->create_character(
                    req.at("name").get<std::string>(), deadline));
                op = "list";
            }
            if (op == "friend") {
                if (!selected) throw std::runtime_error("请先选择角色");
                auto* friends = session->friends();
                if (!friends) throw std::runtime_error("好友服务暂不可用");
                const auto command = browser_demo::friend_command(req);
                const auto reply = checked(friends->friend_command(command, deadline + 1s));
                out["friend"] = browser_demo::friend_view(req, reply);
            } else if (op == "list") {
                out["characters"] = Json::array();
                for (const auto& role :
                     checked(session->list_characters(deadline)).characters)
                    out["characters"].push_back(render_character(role));
            } else {
                auto* scene = session->scene();
                if (!scene) throw std::runtime_error("场景不可用");
                auto* party = session->party();
                if (!party) throw std::runtime_error("组队服务不可用");
                bool trained = false;
                if (op == "select") {
                    selected = checked(session->select_character(
                        positive_id(req.at("id").get<std::string>()), deadline));
                    friend_updates = {};
                    state = checked(scene->get_scene_state(deadline));
                    checked(scene->enter_scene(state.last_scene_seq() + 1, deadline));
                    party_state = current_party(*party, deadline);
                } else if (!selected) {
                    throw std::runtime_error("请先选择角色");
                }
                const bool wait_for_change = op == "state" && req.value("waitForSceneChange", false);
                const bool due = client::Clock::now() >= next_refresh;
                bool can_defer_refresh = due && next_refresh != client::TimePoint{} &&
                    state.has_snapshot() &&
                    state.phase() == ::realmmesh::protocol::scene::v1::PHASE_ACTIVE &&
                    (op == "move" || wait_for_change);
                const bool refresh_snapshot = op == "select" || op == "interact" ||
                    op == "travel" || op == "meetParty" || (due && !can_defer_refresh);
                if (refresh_snapshot) refresh_scene(deadline);
                if (can_defer_refresh) next_refresh = {};
                bool confirmed_change = false;
                if (op == "party") {
                    party_state = checked(party->party_command(party_action(req), deadline));
                } else if (op == "equipment") {
                    const auto equipped = req.find("equipped");
                    if (equipped == req.end() || !equipped->is_boolean())
                        throw std::runtime_error("装备操作需要布尔值 equipped");
                    const auto item = req.value("itemId", Json("training_token"));
                    if (item != "training_token" && item != "star_chart_rubbing")
                        throw std::runtime_error("无法将这件物品放入饰品槽");
                    const bool rubbing = item == "star_chart_rubbing";
                    const bool wear = equipped->get<bool>();
                    auto reply = rubbing ? session->set_star_chart_rubbing_equipped(wear, deadline)
                                         : session->set_training_token_equipped(wear, deadline);
                    if (!reply.ok() && rubbing &&
                        reply.error_code == realm::game::common::edge_error_equipment_unavailable)
                        throw std::runtime_error("请先完成营地来信，获得星图拓片");
                    const auto result = checked(std::move(reply));
                    if (result.character_id != selected->character.character_id)
                        throw std::runtime_error("装备回包的角色不匹配，请重新登录");
                    selected->character = result;
                    out["dialogue"] = std::string(wear ? "已佩戴" : "已摘下") +
                                      (rubbing ? "星图拓片。" : "训练徽记。");
                } else if (op == "redeemSupply") {
                    const auto target = req.find("targetCount");
                    if (target == req.end() || !target->is_string())
                        throw std::runtime_error("请指定兑换后的补给包总数");
                    const auto count = positive_id(target->get<std::string>());
                    auto reply = session->redeem_camp_supply(count, deadline);
                    if (reply.status == client::RealmCallStatus::Rejected) {
                        std::cout << Json{{"error", realm_error(reply.status, reply.error_code)},
                                          {"realmErrorCode", reply.error_code}}.dump() << std::endl;
                        continue;
                    }
                    const auto result = checked(std::move(reply));
                    if (result.character_id != selected->character.character_id || result.supply_packs != count)
                        throw std::runtime_error("补给包兑换回包与目标不符，请重新登录查看背包");
                    selected->character = result;
                    out["dialogue"] = "营地补给包已入账，当前持有 " + std::to_string(count) + " 个。";
                } else if (op == "quest") {
                    const auto action = req.at("action").get<std::string>();
                    if (action != "accept" && action != "deliver")
                        throw std::runtime_error("未知的任务操作");
                    // Realm 用已确认落点核验距离并提交进度；重试读取同一状态。
                    const auto result = checked(session->expedition_letter(action == "deliver", deadline));
                    if (result.character_id != selected->character.character_id)
                        throw std::runtime_error("任务回包的角色不匹配，请重新登录");
                    selected->character = result;
                    out["dialogue"] = result.expedition_letter_stage == 2
                        ? "书信已交付，星图拓片已收入背包。"
                        : "已领取营地书信，书信已放入背包。";
                } else if (op == "interact" || op == "travel" || op == "meetParty") {
                    if (!state.has_snapshot()) throw std::runtime_error("场景尚未就绪");
                    const auto& position = state.confirmed_location();
                    std::uint64_t destination = 0;
                    if (op == "interact") {
                        const auto& npc = catalog.interact(position.shard_id(),
                            position.x(), position.y(), req.at("npcId").get<std::string>());
                        std::string dialogue = npc.name + "：" + npc.dialogue;
                        if (npc.action == adventure::NpcAction::train) {
                            const auto result = checked(session->train(selected->training_seq + 1, deadline));
                            selected->training_seq = result.seq;
                            selected->character.level = result.level;
                            selected->character.exp = result.exp;
                            selected->character.training_tokens = result.training_tokens;
                            if (!result.replayed && result.training_tokens > 0)
                                dialogue += " 获得训练徽记 ×1。";
                            trained = true;
                        }
                        destination = npc.destination;
                        out["dialogue"] = std::move(dialogue);
                    } else {
                        if (op == "meetParty") {
                            party_state = current_party(*party, deadline);
                            destination = meeting_destination(req, party_state);
                        } else {
                            if (!req.at("sceneId").is_number_unsigned())
                                throw std::runtime_error("场景编号无效");
                            destination = req.at("sceneId").get<std::uint64_t>();
                        }
                        catalog.require_destination(position.shard_id(), destination);
                    }
                    if (destination != 0) {
                        next_refresh = client::TimePoint{};
                        state = checked(scene->transfer_scene_with_state(
                            state.last_scene_seq() + 1, destination,
                            selected->character.character_id, deadline));
                        if (!state.has_snapshot() ||
                            state.phase() != ::realmmesh::protocol::scene::v1::PHASE_ACTIVE ||
                            state.snapshot().shard_id() != destination)
                            throw std::runtime_error("目标场景尚未就绪，请稍后刷新");
                        next_refresh = client::Clock::now() + 5s;
                    }
                } else if (op != "state" && op != "move" && op != "select") {
                    throw std::runtime_error("无效操作");
                }
                if (op == "move") {
                    auto dir = req.value("dir", std::string{});
                    auto pos = state.confirmed_location();
                    int dx = (dir == "right") - (dir == "left"),
                        dy = (dir == "down") - (dir == "up");
                    if (dir.empty() && req.at("dx").is_number_integer() &&
                        req.at("dy").is_number_integer()) {
                        if (req.at("dx") < -2 || req.at("dx") > 2 ||
                            req.at("dy") < -2 || req.at("dy") > 2)
                            throw std::runtime_error("无效步幅");
                        dx = req.at("dx");
                        dy = req.at("dy");
                    }
                    if (!dx && !dy) throw std::runtime_error("无效方向");
                    const auto seq = state.last_scene_seq() + 1;
                    auto reply = scene->move_in_scene(seq, pos.x() + dx, pos.y() + dy, deadline);
                    if (!reply.ok()) next_refresh = {};
                    auto moved = checked(std::move(reply));
                    if (!moved.replayed() &&
                        moved.kind() == ::realmmesh::protocol::scene::v1::COMMAND_KIND_MOVE &&
                        moved.scene_seq() == seq && moved.binding_epoch() == state.binding_epoch() &&
                        moved.location().shard_id() == pos.shard_id() &&
                        moved.location().x() == pos.x() + dx && moved.location().y() == pos.y() + dy) {
                        state.set_last_scene_seq(seq);
                        *state.mutable_confirmed_location() = moved.location();
                        confirmed_change = true;
                    } else {
                        refresh_scene(deadline);
                        can_defer_refresh = false;
                    }
                }
                // 到期时只短等已在途的事件。若没有新事件，直接通过完整快照回答。
                auto poll_window = wait_for_change && !due ? 60ms : 2ms;
                while (auto notice = scene->poll_scene(client::Clock::now() + poll_window)) {
                    poll_window = 2ms;
                    auto* event =
                        std::get_if<realm::game::common::SceneEvent>(&*notice);
                    if (!event || !state.has_snapshot() ||
                        event->shard_id() != state.snapshot().shard_id() ||
                        event->shard_incarnation() !=
                            state.snapshot().shard_incarnation() ||
                        event->event_seq() > state.snapshot().event_seq() + 1) {
                        refresh_scene(deadline);
                        can_defer_refresh = false;
                        break;
                    }
                    auto* snapshot = state.mutable_snapshot();
                    if (event->event_seq() <= snapshot->event_seq()) continue;
                    snapshot->set_event_seq(event->event_seq());
                    auto* members = snapshot->mutable_members();
                    auto it = std::find_if(
                        members->begin(),
                        members->end(),
                        [&](const auto& member) {
                            return member.character_id() ==
                                   event->member().character_id();
                        });
                    if (event->kind() ==
                        realm::game::common::SceneEvent::KIND_LEAVE) {
                        if (it == members->end() ||
                            it->binding_epoch() != event->member().binding_epoch()) continue;
                        members->erase(it);
                    } else if (it == members->end()) {
                        *members->Add() = event->member();
                    } else {
                        if (it->binding_epoch() > event->member().binding_epoch()) continue;
                        *it = event->member();
                    }
                    confirmed_change = true;
                }
                if (can_defer_refresh) {
                    if (confirmed_change) refresh_after_reply = true;
                    else refresh_scene(deadline);
                }
                if (!state.has_snapshot())
                    throw std::runtime_error("场景快照不可用");
                const auto self = std::to_string(selected->character.character_id);
                const auto& pos = state.confirmed_location();
                out["self"] = self;
                out["adventure"] = adventure::describe(catalog, pos.shard_id(), pos.x(), pos.y());
                out["character"] = render_character(selected->character);
                // Scene 的轮询已分发同一连接上的推送，这里直接取最新队伍状态。
                if (auto change = party->poll_party(client::TimePoint{})) {
                    party_state = std::move(*change);
                }
                out["party"] = render_party(party_state);
                directory.include_leaderboard(out, trained || op == "select" || op == "equipment" ||
                    req.value("refreshLeaderboard", false));
                out["members"] = Json::array();
                for (const auto& member : state.snapshot().members()) {
                    const auto id = std::to_string(member.character_id());
                    const auto& position = id == self ? state.confirmed_location() : member.location();
                    out["members"].push_back({{"id", id}, {"x", position.x()}, {"y", position.y()}});
                }
            }
            std::cout << out.dump() << std::endl;
            if (op == "select" && req.contains("friendHints") && req["friendHints"] == true) {
                auto* friends = session->friends();
                friend_updates.subscribe(friends, selected->character.character_id);
                if (friends && friends->displaced()) return 0;
            }
            if (refresh_after_reply) {
                // 本请求已交付权威变化，在读取下一条请求前校准。同一请求只输出一帧。
                try {
                    refresh_scene(deadline);
                } catch (const std::exception&) {
                    // refresh_scene 已要求下一次同步恢复。
                }
            }
        } catch (const std::exception& error) {
            std::cout << Json{{"error", error.what()}}.dump() << std::endl;
        }
}
