#include "friend_documents.hpp"

#include <bit>
#include <bsoncxx/builder/basic/array.hpp>
#include <bsoncxx/builder/basic/document.hpp>
#include <bsoncxx/builder/basic/kvp.hpp>
#include <mongocxx/model/update_one.hpp>
#include <optional>
#include <sodium.h>
#include <stdexcept>
#include <utility>

namespace realm::game::friends {
namespace {
using namespace std::chrono;
using namespace common::friend_wire;
using bsoncxx::builder::basic::array;
using bsoncxx::builder::basic::kvp;
using bsoncxx::builder::basic::make_document;
using Session = mongocxx::client_session;

auto owners(const std::set<Key>& keys) {
    array result;
    for (const auto& owner : keys) result.append(owner_key(owner));
    return make_document(kvp("$in", result.view()));
}

bool authorized(mongocxx::database& db, Session& session, const FriendRequest& request) {
    array ids;
    for (const auto& update : request.presence_updates())
        ids.append(std::bit_cast<std::int64_t>(update.character_id()));
    mongocxx::options::find options;
    options.projection(make_document(kvp("account_id", 1)));
    std::map<std::uint64_t, std::uint64_t> accounts;
    const auto filter = make_document(
        kvp("realm_id", std::int64_t{request.actor().realm_id()}),
        kvp("_id", make_document(kvp("$in", ids.view()))));
    for (auto row : db["characters"].find(session, filter.view(), options))
        accounts.emplace(
            std::bit_cast<std::uint64_t>(row["_id"].get_int64().value),
            std::bit_cast<std::uint64_t>(row["account_id"].get_int64().value));
    for (const auto& update : request.presence_updates()) {
        const auto account = accounts.find(update.character_id());
        if (account == accounts.end() || account->second != update.account_id())
            return false;
    }
    return true;
}

std::set<Key> renew(
    mongocxx::database& db, Session& session, const FriendRequest& request,
    std::int64_t now) {
    auto collection = db["friend_presence"];
    auto bulk = collection.create_bulk_write(session);
    const bsoncxx::types::b_date expires{milliseconds{now} + common::friend_presence_lease};
    std::set<Key> watching;
    for (const auto& update : request.presence_updates()) {
        const Key owner{request.actor().realm_id(), update.character_id()};
        const bsoncxx::types::b_binary id{
            bsoncxx::binary_sub_type::k_binary,
            static_cast<std::uint32_t>(update.session_id().size()),
            reinterpret_cast<const std::uint8_t*>(update.session_id().data())};
        auto key = make_document(kvp("owner", owner_key(owner)), kvp("session", id));
        auto fields = update.leaving()
            ? make_document(kvp("$set", make_document(
                  kvp("closed", true), kvp("expires_at", expires))))
            : make_document(kvp("$set", make_document(kvp("expires_at", expires))),
                            kvp("$setOnInsert", make_document(kvp("closed", false))));
        mongocxx::model::update_one write{
            make_document(kvp("_id", std::move(key))), std::move(fields)};
        write.upsert(true);
        bulk.append(std::move(write));
        if (update.watch_updates()) watching.insert(owner);
    }
    bulk.execute();
    return watching;
}

std::string stamp(const Entries& entries, const std::set<Key>& online) {
    std::string bytes;
    bytes.reserve(entries.size() * 33);
    const auto append = [&bytes](std::uint64_t value) {
        for (unsigned shift = 0; shift < 64; shift += 8)
            bytes.push_back(static_cast<char>((value >> shift) & 0xff));
    };
    for (const auto& [owner, time] : entries) {
        append(owner.first);
        append(owner.second);
        append(std::bit_cast<std::uint64_t>(time.since));
        append(std::bit_cast<std::uint64_t>(time.lifetime_ms));
        bytes.push_back(static_cast<char>(online.contains(owner)));
    }
    std::string digest(common::friend_stamp_size, '\0');
    if (crypto_generichash(
            reinterpret_cast<unsigned char*>(digest.data()), digest.size(),
            reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(),
            nullptr, 0) != 0)
        throw std::runtime_error("failed to compute friend list stamp");
    return digest;
}

std::optional<Lists> presence_lists(bsoncxx::document::view row, std::int64_t now) {
    try {
        auto lists = read_lists(row, now);
        if (lists.friends.size() > common::friend_list_max ||
            lists.requests.size() > common::friend_list_max ||
            lists.blocklist.size() > common::friend_list_max)
            return std::nullopt;
        return lists;
    } catch (const std::runtime_error&) {
        return std::nullopt;
    }
}
}

bool valid_presence(const FriendRequest& request) {
    if (!request.actor().realm_id() || request.actor().character_id() ||
        request.account_id() || request.has_target() ||
        !request.mutation_id().empty() || request.issued_at_ms() ||
        !request.unknown_fields().empty() || !request.actor().unknown_fields().empty() ||
        request.presence_updates().empty() ||
        request.presence_updates_size() > common::friend_presence_batch)
        return false;
    std::set<std::string_view> unique;
    for (const auto& update : request.presence_updates()) {
        if (!update.account_id() || !update.character_id() ||
            update.session_id().size() != common::friend_presence_id_size ||
            (update.leaving() && update.watch_updates()) ||
            !update.unknown_fields().empty() || !unique.insert(update.session_id()).second)
            return false;
    }
    return true;
}

std::set<Key> online_contacts(
    mongocxx::database& db, Session& session,
    const std::set<Key>& contacts, std::int64_t now) {
    std::set<Key> result;
    if (contacts.empty()) return result;
    const auto filter = make_document(
        kvp("_id.owner", owners(contacts)), kvp("closed", false),
        kvp("expires_at", make_document(kvp("$gt", bsoncxx::types::b_date{milliseconds{now}}))));
    mongocxx::options::find options;
    options.projection(make_document(kvp("_id.owner", 1)));
    for (auto row : db["friend_presence"].find(session, filter.view(), options)) {
        const auto id = row["_id"].get_document().view();
        result.insert(read_key(id["owner"].get_document().view()));
    }
    return result;
}

FriendReply sync_presence(
    mongocxx::database& db, Session& session, const FriendRequest& request) {
    if (!authorized(db, session, request)) return common::friend_result(FORBIDDEN);
    const auto now = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    if (request.deadline_ms() <= now) return common::friend_result(UNAVAILABLE);
    const auto watching = renew(db, session, request, now);
    auto reply = common::friend_result(OK);
    if (watching.empty()) return reply;
    std::map<Key, Lists> lists;
    std::set<Key> contacts;
    std::set<Key> unavailable;
    const auto filter = make_document(kvp("_id", owners(watching)));
    for (auto row : db["friend_lists"].find(session, filter.view())) {
        const auto owner = read_key(row["_id"].get_document().view());
        auto values = presence_lists(row, now);
        if (!values) {
            unavailable.insert(owner);
            continue;
        }
        for (const auto& [peer, time] : values->friends) contacts.insert(peer);
        lists.emplace(owner, std::move(*values));
    }
    const auto online = online_contacts(db, session, contacts, now);
    for (const auto& update : request.presence_updates()) {
        if (!update.watch_updates()) continue;
        auto* state = reply.add_presence_states();
        state->set_session_id(update.session_id());
        const Key owner{request.actor().realm_id(), update.character_id()};
        if (unavailable.contains(owner)) {
            state->set_snapshot_unavailable(true);
            continue;
        }
        const auto& own = lists[owner];
        state->set_pending_count(static_cast<std::uint32_t>(own.requests.size()));
        state->set_requests_stamp(stamp(own.requests, {}));
        state->set_friends_stamp(stamp(own.friends, online));
    }
    return reply;
}
}
