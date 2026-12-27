#include "friend_store.hpp"
#include "friend_documents.hpp"
#include "realmmesh/game/common/character_name_limits.hpp"
#include "realmmesh/game/common/player_data_config.hpp"
#include "realmmesh/game/common/player_data_mongo_uri.hpp"
#include "realmmesh/game/friend/friend_config.hpp"

#include <algorithm>
#include <bit>
#include <bsoncxx/builder/basic/array.hpp>
#include <bsoncxx/builder/basic/document.hpp>
#include <bsoncxx/builder/basic/kvp.hpp>
#include <bsoncxx/validate.hpp>
#include <limits>
#include <map>
#include <mongocxx/client_session.hpp>
#include <mongocxx/exception/operation_exception.hpp>
#include <mongocxx/options/index.hpp>
#include <mongocxx/options/transaction.hpp>
#include <optional>
#include <sodium.h>
#include <stdexcept>
#include <thread>

namespace realm::game::friends {
namespace {
using namespace std::chrono;
using namespace common::friend_wire;
using bsoncxx::builder::basic::array;
using bsoncxx::builder::basic::kvp;
using bsoncxx::builder::basic::make_document;
using common::friend_result;
using Session = mongocxx::client_session;
constexpr auto default_lifetime = duration_cast<milliseconds>(days{7}).count();
constexpr auto replay_window = duration_cast<milliseconds>(days{1}).count();

std::int64_t now_ms() {
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch())
        .count();
}

Key key(const Character& character) {
    return {character.realm_id(), character.character_id()};
}

bool listing(Operation op) {
    return op == LIST_FRIENDS || op == LIST_REQUESTS || op == LIST_BLOCKLIST;
}

Status validate(
    const FriendRequest& request, std::int64_t now, const FriendConfig& settings) {
    if (request.deadline_ms() <= now) return UNAVAILABLE;
    if (request.operation() == SYNC_PRESENCE)
        return valid_presence(request) ? OK : INVALID;
    if (!request.presence_updates().empty() || request.operation() == WATCH_UPDATES)
        return INVALID;
    if (!Operation_IsValid(request.operation()) ||
        request.operation() == OPERATION_UNSPECIFIED || !request.account_id() ||
        !request.actor().realm_id() || !request.actor().character_id())
        return INVALID;
    if (listing(request.operation()))
        return !request.has_target() && request.mutation_id().empty() &&
                       !request.issued_at_ms()
                   ? OK
                   : INVALID;
    if (!request.target().realm_id() || !request.target().character_id() ||
        key(request.actor()) == key(request.target()) ||
        request.mutation_id().size() != 16)
        return INVALID;
    if (request.issued_at_ms() <= now - replay_window ||
        request.issued_at_ms() > now + settings.future_tolerance.count())
        return EXPIRED;
    return OK;
}

auto binary(const std::string& value) {
    return bsoncxx::types::b_binary{
        bsoncxx::binary_sub_type::k_binary,
        static_cast<std::uint32_t>(value.size()),
        reinterpret_cast<const std::uint8_t*>(value.data())};
}

}

bsoncxx::document::value owner_key(Key owner) {
    return make_document(
        kvp("realm", std::int64_t{owner.first}),
        kvp("id", std::bit_cast<std::int64_t>(owner.second)));
}

Key read_key(bsoncxx::document::view view) {
    const auto realm = view["realm"].get_int64().value;
    const auto id = std::bit_cast<std::uint64_t>(view["id"].get_int64().value);
    if (realm < 1 || realm > std::numeric_limits<std::uint32_t>::max() || !id)
        throw std::runtime_error("invalid stored friend character");
    return {static_cast<std::uint32_t>(realm), id};
}

namespace {

Entries read_entries(
    bsoncxx::array::view array_view, std::optional<std::int64_t> request_now) {
    Entries entries;
    for (auto item : array_view) {
        auto view = item.get_document().view();
        const auto since = view["since"].get_int64().value;
        EntryTime time{since};
        if (request_now) {
            const auto lifetime = view["lifetime_ms"];
            time.lifetime_ms = lifetime ? lifetime.get_int64().value : default_lifetime;
            if (time.lifetime_ms <= 0 || time.lifetime_ms > default_lifetime ||
                since > std::numeric_limits<std::int64_t>::max() - time.lifetime_ms)
                throw std::runtime_error("invalid stored friend request lifetime");
            if (since + time.lifetime_ms <= *request_now) continue;
        }
        entries.emplace(read_key(view), time);
    }
    return entries;
}

}

Lists read_lists(bsoncxx::document::view view, std::int64_t now) {
    Lists lists;
    lists.requests = read_entries(view["requests"].get_array().value, now);
    const auto friends = view["friends"];
    if (friends.type() == bsoncxx::type::k_array) {
        lists.friends = read_entries(friends.get_array().value, std::nullopt);
    } else {
        const auto data = friends.get_document().view();
        lists.friends = read_entries(data["members"].get_array().value, std::nullopt);
        lists.blocklist = read_entries(data["blocklist"].get_array().value, std::nullopt);
        lists.blocklist_format = true;
    }
    return lists;
}

namespace {
Lists load(
    mongocxx::database& db, Session& session, Key owner, std::int64_t now) {
    auto row = db["friend_lists"].find_one(
        session, make_document(kvp("_id", owner_key(owner))));
    return row ? read_lists(row->view(), now) : Lists{};
}

auto pack_entries(const Entries& entries) {
    array result;
    for (const auto& [character, time] : entries) {
        auto row = owner_key(character);
        bsoncxx::builder::basic::document entry;
        entry.append(
            bsoncxx::builder::basic::concatenate(row.view()),
            kvp("since", time.since));
        if (time.lifetime_ms && time.lifetime_ms != default_lifetime)
            entry.append(kvp("lifetime_ms", time.lifetime_ms));
        result.append(entry.view());
    }
    return result.extract();
}

void save(
    mongocxx::database& db, Session& session, Key owner, const Lists& lists) {
    mongocxx::options::update opts;
    opts.upsert(true);
    bsoncxx::builder::basic::document fields;
    fields.append(kvp("requests", pack_entries(lists.requests)));
    if (lists.blocklist_format || !lists.blocklist.empty()) {
        fields.append(kvp("friends", make_document(
            kvp("members", pack_entries(lists.friends)),
            kvp("blocklist", pack_entries(lists.blocklist)))));
    } else {
        fields.append(kvp("friends", pack_entries(lists.friends)));
    }
    db["friend_lists"].update_one(
        session,
        make_document(kvp("_id", owner_key(owner))),
        make_document(
            kvp("$inc", make_document(kvp("version", 1))),
            kvp("$set", fields.view())),
        opts);
}

bool character_exists(
    mongocxx::database& db,
    Session& session,
    Key character,
    std::optional<std::uint64_t> account = std::nullopt) {
    bsoncxx::builder::basic::document filter;
    filter.append(
        kvp("_id", std::bit_cast<std::int64_t>(character.second)),
        kvp("realm_id", std::int64_t{character.first}));
    if (account)
        filter.append(kvp("account_id", std::bit_cast<std::int64_t>(*account)));
    mongocxx::options::find id_only;
    id_only.projection(make_document(kvp("_id", 1)));
    return db["characters"].find_one(session, filter.view(), id_only).has_value();
}

FriendReply describe(
    mongocxx::database& db,
    Session& session,
    const Entries& entries,
    Operation operation,
    std::int64_t now) {
    FriendReply reply = friend_result(OK);
    if (entries.empty()) return reply;
    array ids;
    std::set<Key> contacts;
    for (const auto& [character, time] : entries) {
        ids.append(std::bit_cast<std::int64_t>(character.second));
        if (operation == LIST_FRIENDS) contacts.insert(character);
    }
    const auto online = online_contacts(db, session, contacts, now);
    bsoncxx::validator validator;
    validator.check_utf8(true);
    mongocxx::options::find options;
    options.projection(make_document(kvp("name", 1), kvp("realm_id", 1)));
    for (auto profile : db["characters"].find(
             session,
             make_document(kvp("_id", make_document(kvp("$in", ids.view())))),
             options)) {
        const Key character{
            static_cast<std::uint32_t>(profile["realm_id"].get_int64().value),
            std::bit_cast<std::uint64_t>(profile["_id"].get_int64().value)};
        const auto time = entries.at(character);
        auto* entry = reply.add_entries();
        entry->mutable_character()->set_realm_id(character.first);
        entry->mutable_character()->set_character_id(character.second);
        const auto name = profile["name"].get_string().value;
        if (name.empty() || name.size() > common::max_character_name_bytes ||
            !bsoncxx::validate(profile.data(), profile.length(), validator))
            return friend_result(UNAVAILABLE);
        entry->set_name(std::string(name));
        entry->set_since_ms(time.since);
        if (operation == LIST_REQUESTS)
            entry->set_expires_at_ms(time.since + time.lifetime_ms);
        if (operation == LIST_FRIENDS)
            entry->set_presence(online.contains(character) ? ONLINE : OFFLINE);
    }
    if (static_cast<std::size_t>(reply.entries_size()) != entries.size())
        return friend_result(UNAVAILABLE);
    std::sort(
        reply.mutable_entries()->begin(),
        reply.mutable_entries()->end(),
        [](const Entry& a, const Entry& b) {
            if (a.since_ms() != b.since_ms())
                return a.since_ms() > b.since_ms();
            return key(a.character()) < key(b.character());
        });
    return reply;
}

Status change(
    Operation op,
    Key actor,
    Key target,
    Lists& own,
    Lists& other,
    std::int64_t now,
    const FriendConfig& settings) {
    if (op == UNBLOCK) {
        own.blocklist.erase(target);
        return OK;
    }
    if (op == REMOVE || op == BLOCK) {
        if (op == BLOCK) {
            if (!own.blocklist.contains(target) &&
                own.blocklist.size() >= settings.max_blocklist)
                return LIST_FULL;
            own.blocklist.emplace(target, EntryTime{now});
            own.requests.erase(target);
            other.requests.erase(actor);
        }
        own.friends.erase(target);
        other.friends.erase(actor);
        return OK;
    }
    if (op == REJECT) {
        own.requests.erase(target);
        return OK;
    }
    if (op != APPLY && op != ACCEPT) return INVALID;
    if (own.blocklist.contains(target) || other.blocklist.contains(actor))
        return BLOCKED;
    if (op == APPLY && own.friends.contains(target)) return ALREADY_FRIENDS;
    if (!own.requests.contains(target)) {
        if (op == ACCEPT) return REQUEST_NOT_FOUND;
        if (other.requests.contains(actor)) return REQUEST_PENDING;
        if (other.requests.size() >= settings.max_requests) return LIST_FULL;
        other.requests.emplace(actor, EntryTime{now, settings.request_lifetime.count()});
        return REQUEST_PENDING;
    }
    if (own.friends.size() >= settings.max_friends ||
        other.friends.size() >= settings.max_friends)
        return LIST_FULL;
    own.friends.emplace(target, EntryTime{now});
    other.friends.emplace(actor, EntryTime{now});
    own.requests.erase(target);
    other.requests.erase(actor);
    return FRIEND_ADDED;
}

FriendReply transact(
    mongocxx::database& db,
    Session& session,
    const FriendRequest& request,
    const FriendConfig& settings) {
    if (request.operation() == SYNC_PRESENCE)
        return sync_presence(db, session, request);
    const auto actor = key(request.actor());
    const auto target = key(request.target());
    if (!character_exists(db, session, actor, request.account_id()))
        return friend_result(FORBIDDEN);
    const auto now = now_ms();
    if (const auto status = validate(request, now, settings); status != OK)
        return friend_result(status);
    auto own = load(db, session, actor, now);
    if (listing(request.operation())) {
        if (request.operation() == LIST_BLOCKLIST)
            return describe(db, session, own.blocklist, LIST_BLOCKLIST, now);
        const bool pending = request.operation() == LIST_REQUESTS;
        return describe(
            db, session, pending ? own.requests : own.friends, request.operation(), now);
    }
    auto mutations = db["friend_mutations"];
    const auto filter =
        make_document(kvp("_id", binary(request.mutation_id())));
    auto logical = request;
    logical.clear_deadline_ms();
    const std::string binding = logical.SerializeAsString();
    if (auto previous = mutations.find_one(session, filter.view())) {
        auto value = previous->view()["binding"].get_binary();
        if (binding !=
            std::string_view(
                reinterpret_cast<const char*>(value.bytes), value.size))
            return friend_result(ID_CONFLICT);
        return friend_result(
            static_cast<Status>(previous->view()["status"].get_int32().value));
    }
    Status status = CHARACTER_NOT_FOUND;
    if (character_exists(db, session, target)) {
        auto other = load(db, session, target, now);
        status = change(
            request.operation(), actor, target, own, other, now, settings);
        if (actor < target) {
            save(db, session, actor, own);
            save(db, session, target, other);
        } else {
            save(db, session, target, other);
            save(db, session, actor, own);
        }
    }
    mutations.insert_one(
        session,
        make_document(
            kvp("_id", binary(request.mutation_id())),
            kvp("binding", binary(binding)),
            kvp("status", static_cast<int>(status)),
            kvp("expires_at",
                bsoncxx::types::b_date{milliseconds{
                    std::max(now, request.issued_at_ms()) +
                    settings.idempotency_lifetime.count()}})));
    return friend_result(status);
}
}

FriendStore::FriendStore(const common::PlayerDataConfig& config)
    : pool_(
          mongocxx::uri{
              common::player_data_mongo_uri(config.uri, config.options)}),
      database_(config.database),
      write_timeout_(config.options.socket_timeout) {
    if (sodium_init() < 0)
        throw std::runtime_error("failed to initialize libsodium");
    auto client = pool_.acquire();
    auto db = (*client)[database_];
    if (!db.run_command(make_document(kvp("hello", 1))).view()["setName"])
        throw std::invalid_argument("friend requires a MongoDB replica set");
    mongocxx::options::index ttl;
    ttl.expire_after(seconds{0});
    db["friend_mutations"].create_index(
        make_document(kvp("expires_at", 1)), ttl);
    auto presence = db["friend_presence"];
    presence.create_index(make_document(kvp("expires_at", 1)), ttl);
    presence.create_index(make_document(
        kvp("_id.owner", 1), kvp("closed", 1), kvp("expires_at", 1)));
}

FriendReply FriendStore::handle(
    const FriendRequest& request,
    const FriendConfig& settings) {
    const auto deadline = request.deadline_ms();
    for (int attempt = 0; attempt < 5; ++attempt) {
        const auto now = now_ms();
        auto status = validate(request, now, settings);
        if (status != OK) return friend_result(status);
        try {
            auto connection = pool_.try_acquire();
            if (!connection) return friend_result(BUSY);
            auto& client = *connection;
            auto session = client->start_session();
            mongocxx::read_concern snapshot;
            snapshot.acknowledge_level(
                mongocxx::read_concern::level::k_snapshot);
            mongocxx::write_concern durable;
            durable.majority(
                std::min(write_timeout_, milliseconds{deadline - now}));
            durable.journal(true);
            mongocxx::options::transaction options;
            options.read_concern(snapshot);
            options.write_concern(durable);
            options.max_commit_time_ms(milliseconds{deadline - now});
            session.start_transaction(options);
            auto db = (*client)[database_];
            auto reply = transact(db, session, request, settings);
            if (now_ms() >= deadline) break;
            session.commit_transaction();
            return reply;
        } catch (const mongocxx::operation_exception& error) {
            if (!error.has_error_label("TransientTransactionError") &&
                error.code().value() != 11000)
                break;
            std::this_thread::sleep_for(milliseconds{2 << attempt});
        } catch (const std::exception&) {
            break;
        }
    }
    return friend_result(UNAVAILABLE);
}
}
