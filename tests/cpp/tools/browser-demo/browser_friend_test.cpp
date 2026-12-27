#include "friend_view.hpp"

#include <gtest/gtest.h>

#include <limits>

namespace {

namespace wire = realm::game::common::friend_wire;
using Json = nlohmann::json;

Json mutation() {
    return {{"op", "friend"}, {"action", "apply"}, {"realmId", 4294967295U},
            {"targetId", "18446744073709551615"}, {"issuedAtMs", 1793419200000LL},
            {"mutationId", "00ffeeddccbbaa998877665544332211"}};
}

TEST(BrowserFriendTest, PreservesFullTargetAndMutationIdentityOnRetry) {
    auto request = mutation();
    for (const auto& [name, operation] : {
             std::pair{"apply", wire::APPLY}, {"accept", wire::ACCEPT}, {"reject", wire::REJECT},
             {"remove", wire::REMOVE}, {"block", wire::BLOCK}, {"unblock", wire::UNBLOCK}}) {
        request["action"] = name;
        const auto first = browser_demo::friend_command(request);
        const auto retried = browser_demo::friend_command(Json::parse(request.dump()));
        EXPECT_EQ(first.operation(), operation);
        EXPECT_EQ(first.target().realm_id(), std::numeric_limits<std::uint32_t>::max());
        EXPECT_EQ(first.target().character_id(), std::numeric_limits<std::uint64_t>::max());
        EXPECT_EQ(first.issued_at_ms(), 1793419200000LL);
        EXPECT_EQ(first.mutation_id(), std::string("\x00\xff\xee\xdd\xcc\xbb\xaa\x99"
                                                   "\x88\x77\x66\x55\x44\x33\x22\x11", 16));
        EXPECT_EQ(first.SerializeAsString(), retried.SerializeAsString());
    }
}

TEST(BrowserFriendTest, OwnListsNeverTakeAnActorOrTarget) {
    for (const auto& [name, operation] : {std::pair{"list", wire::LIST_FRIENDS},
                                          {"requests", wire::LIST_REQUESTS},
                                          {"blocklist", wire::LIST_BLOCKLIST}}) {
        const Json request{{"op", "friend"}, {"action", name}};
        const auto command = browser_demo::friend_command(request);
        EXPECT_EQ(command.operation(), operation);
        EXPECT_FALSE(command.has_target());
        EXPECT_TRUE(command.mutation_id().empty());
        EXPECT_EQ(command.issued_at_ms(), 0);
        for (const auto* field : {"actor", "accountId", "targetId", "realmId", "mutationId", "issuedAtMs"}) {
            auto forged = request;
            forged[field] = 1;
            EXPECT_THROW(browser_demo::friend_command(forged), std::invalid_argument);
        }
    }
}

TEST(BrowserFriendTest, InvalidInputsAreNotSilentlyNarrowedOrReissued) {
    for (const auto& invalid : Json::parse(R"([
            {"action":"ignore"}, {"targetId":"0"}, {"targetId":"-2"}, {"targetId":"1a"},
            {"targetId":"18446744073709551616"}, {"targetId":123}, {"realmId":-1},
            {"realmId":0}, {"realmId":1.5}, {"realmId":4294967296}, {"issuedAtMs":0},
            {"issuedAtMs":1.5}, {"issuedAtMs":9007199254740992}, {"mutationId":"1234"},
            {"mutationId":"00ffzzddccbbaa998877665544332211"}, {"actor":{}}, {"accountId":99}
        ])")) {
        auto request = mutation();
        request.update(invalid);
        EXPECT_THROW(browser_demo::friend_command(request), std::invalid_argument) << invalid.dump();
    }
    for (const auto* field : {"targetId", "realmId", "mutationId", "issuedAtMs"}) {
        auto request = mutation();
        request.erase(field);
        EXPECT_THROW(browser_demo::friend_command(request), std::invalid_argument);
    }
}

TEST(BrowserFriendTest, ReturnsOnlyConfirmedPublicEntriesAndStatus) {
    wire::FriendCommandResult result;
    result.set_status(wire::OK);
    auto* entry = result.add_entries();
    entry->mutable_character()->set_realm_id(8);
    entry->mutable_character()->set_character_id(9007199254740993ULL);
    entry->set_name("旅伴");
    entry->set_since_ms(1793419200000LL);
    entry->set_expires_at_ms(1793422800000LL);
    EXPECT_EQ(browser_demo::friend_view({{"action", "requests"}}, result), Json::parse(R"({
        "action":"requests", "status":"OK", "outcomeUnknown":false,
        "entries":[{"realmId":8,"id":"9007199254740993","name":"旅伴",
                    "sinceMs":1793419200000,"expiresAtMs":1793422800000}]
    })"));
    result.clear_entries();
    result.set_status(wire::UNAVAILABLE);
    result.set_outcome_unknown(true);
    EXPECT_EQ(browser_demo::friend_view(mutation(), result), Json::parse(R"({
        "action":"apply", "status":"UNAVAILABLE", "outcomeUnknown":true,
        "mutationConfirmed":false, "entries":[]
    })"));
    result.set_outcome_unknown(false);
    result.set_status(wire::BUSY);
    EXPECT_EQ(browser_demo::friend_view(mutation(), result).at("mutationConfirmed"), false);
    result.set_status(wire::BLOCKED);
    EXPECT_EQ(browser_demo::friend_view(mutation(), result).at("mutationConfirmed"), true);
}

TEST(BrowserFriendTest, OnlyFriendsExposePresenceAndUnknownIsDistinctFromOffline) {
    wire::FriendCommandResult result;
    result.set_status(wire::OK);
    auto* entry = result.add_entries();
    entry->mutable_character()->set_realm_id(2);
    entry->mutable_character()->set_character_id(42);
    for (const auto& [state, label] : {
             std::pair{wire::PRESENCE_UNSPECIFIED, "PRESENCE_UNSPECIFIED"},
             std::pair{wire::ONLINE, "ONLINE"}, std::pair{wire::OFFLINE, "OFFLINE"}}) {
        entry->set_presence(state);
        const auto view = browser_demo::friend_view({{"action", "list"}}, result);
        EXPECT_EQ(view.at("entries").at(0).at("presence"), label);
        for (const auto* action : {"requests", "blocklist"}) {
            const auto other = browser_demo::friend_view({{"action", action}}, result);
            EXPECT_FALSE(other.at("entries").at(0).contains("presence"));
        }
    }
}

TEST(BrowserFriendTest, UpdateIsSeparateFromCommandRepliesAndHasNoPeerDetails) {
    wire::FriendNotice notice;
    notice.set_pending_count(256);
    notice.set_requests_changed(true);
    EXPECT_EQ(browser_demo::friend_notice(18446744073709551615ULL, notice), Json::parse(R"({
        "friendNotice":{"ownerId":"18446744073709551615","pendingCount":256,
                        "requestsChanged":true,"friendsChanged":false}
    })"));
    notice.set_requests_changed(false);
    notice.set_friends_changed(true);
    notice.set_pending_count(0);
    EXPECT_EQ(browser_demo::friend_notice(42, notice), Json::parse(R"({
        "friendNotice":{"ownerId":"42","pendingCount":0,"requestsChanged":false,"friendsChanged":true}
    })"));
    EXPECT_THROW(browser_demo::friend_command(Json::parse(R"({"op":"friend","action":"watch"})")),
                 std::invalid_argument);
}

}
