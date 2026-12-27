#pragma once

#include "realmmesh/game/common/friend_rpc.hpp"

#include <bsoncxx/document/value.hpp>
#include <bsoncxx/document/view.hpp>
#include <map>
#include <mongocxx/client_session.hpp>
#include <mongocxx/database.hpp>
#include <set>

namespace realm::game::friends {

using Key = std::pair<std::uint32_t, std::uint64_t>;

struct EntryTime {
    std::int64_t since;
    std::int64_t lifetime_ms{};
};

using Entries = std::map<Key, EntryTime>;

struct Lists {
    Entries friends;
    Entries requests;
    Entries blocklist;
    bool blocklist_format{};
};

bsoncxx::document::value owner_key(Key owner);
Key read_key(bsoncxx::document::view view);
Lists read_lists(bsoncxx::document::view view, std::int64_t now);

bool valid_presence(const common::friend_wire::FriendRequest& request);
std::set<Key> online_contacts(
    mongocxx::database& db, mongocxx::client_session& session,
    const std::set<Key>& contacts, std::int64_t now);
common::friend_wire::FriendReply sync_presence(
    mongocxx::database& db, mongocxx::client_session& session,
    const common::friend_wire::FriendRequest& request);

}
