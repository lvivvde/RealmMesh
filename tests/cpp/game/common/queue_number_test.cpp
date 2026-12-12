#include "realmmesh/test_support/legacy_queue_number.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <string>

#include "realmmesh/game/common/base64url.hpp"
#include "realmmesh/game/common/json.hpp"

namespace realm::game::common {
namespace {

using namespace std::chrono_literals;

using test_support::LegacyQueueNumberClaims;
using test_support::LegacyQueueNumberCodec;

constexpr std::string_view seed_hex =
    "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60";

std::chrono::system_clock::time_point at_time(std::int64_t seconds) {
    return std::chrono::system_clock::time_point(std::chrono::seconds{seconds});
}

LegacyQueueNumberCodec test_codec() {
    return LegacyQueueNumberCodec(
        parse_identity_seed_hex(seed_hex), "test-kid");
}

LegacyQueueNumberClaims test_claims() {
    return LegacyQueueNumberClaims{
        .number = 42,
        .admitted = false,
        .issued_at = at_time(1'700'000'000),
        .expires_at = at_time(1'700'000'000) + 3600s,
    };
}

TEST(LegacyQueueNumberCodecTest, RoundTripsQueuedTicket) {
    const LegacyQueueNumberCodec codec = test_codec();
    const auto token = codec.issue(test_claims());
    const auto claims = codec.validate(token, at_time(1'700'000'100));
    ASSERT_TRUE(claims.has_value());
    EXPECT_EQ(claims->number, 42U);
    EXPECT_FALSE(claims->admitted);
    EXPECT_EQ(claims->issued_at, test_claims().issued_at);
    EXPECT_EQ(claims->expires_at, test_claims().expires_at);
}

TEST(LegacyQueueNumberCodecTest, RoundTripsAdmittedTicket) {
    const LegacyQueueNumberCodec codec = test_codec();
    auto claims = test_claims();
    claims.admitted = true;
    claims.expires_at = claims.issued_at + 300s;
    const auto decoded =
        codec.validate(codec.issue(claims), claims.issued_at + 1s);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_TRUE(decoded->admitted);
    EXPECT_EQ(decoded->number, 42U);
}

TEST(LegacyQueueNumberCodecTest, V1PayloadHasNoIdentityBindingOrContext) {
    const auto token = test_codec().issue(test_claims());
    const auto first = token.find('.');
    const auto second = token.find('.', first + 1);
    ASSERT_NE(first, std::string::npos);
    ASSERT_NE(second, std::string::npos);

    const auto bytes = base64url_decode(
        std::string_view{token}.substr(first + 1, second - first - 1));
    ASSERT_TRUE(bytes.has_value());
    const auto payload = JsonCodec::decode(std::string_view{
        reinterpret_cast<const char*>(bytes->data()), bytes->size()});
    ASSERT_TRUE(payload.has_value());
    EXPECT_EQ(payload->size(), 5U);
    EXPECT_EQ(std::get<std::string>(payload->at("iss")), "realmmesh/queue");
    EXPECT_EQ(std::get<std::int64_t>(payload->at("number")), 42);
    EXPECT_FALSE(std::get<bool>(payload->at("admitted")));
    EXPECT_EQ(std::get<std::int64_t>(payload->at("iat")), 1'700'000'000);
    EXPECT_EQ(std::get<std::int64_t>(payload->at("exp")), 1'700'003'600);
    for (const auto key :
         {"identity_jti", "sub", "aud", "purpose", "version"}) {
        EXPECT_EQ(payload->find(key), payload->end()) << key;
    }
}

TEST(LegacyQueueNumberCodecTest, AcceptsWithinLeewayAfterExpiry) {
    const LegacyQueueNumberCodec codec = test_codec();
    const auto token = codec.issue(test_claims());
    const auto claims = test_claims();
    EXPECT_TRUE(
        codec.validate(token, claims.expires_at + common::jws_clock_leeway)
            .has_value());
    EXPECT_FALSE(
        codec.validate(token, claims.expires_at + common::jws_clock_leeway + 1s)
            .has_value());
}

TEST(LegacyQueueNumberCodecTest, RejectsTokenFromFuture) {
    const LegacyQueueNumberCodec codec = test_codec();
    const auto token = codec.issue(test_claims());
    EXPECT_FALSE(
        codec.validate(
                 token,
                 test_claims().issued_at - common::jws_clock_leeway - 1s)
            .has_value());
}

TEST(LegacyQueueNumberCodecTest, RejectsWrongKid) {
    const LegacyQueueNumberCodec codec = LegacyQueueNumberCodec(
        common::parse_identity_seed_hex(seed_hex), "other-kid");
    const auto token = codec.issue(test_claims());
    EXPECT_FALSE(
        test_codec().validate(token, at_time(1'700'000'100)).has_value());
}

TEST(LegacyQueueNumberCodecTest, RejectsZeroNumber) {
    const LegacyQueueNumberCodec codec = test_codec();
    auto claims = test_claims();
    claims.number = 0;
    const auto token = codec.issue(claims);
    EXPECT_FALSE(codec.validate(token, at_time(1'700'000'100)).has_value());
}

TEST(LegacyQueueNumberCodecTest, RejectsGarbage) {
    const LegacyQueueNumberCodec codec = test_codec();
    EXPECT_FALSE(codec.validate("", at_time(1'700'000'100)).has_value());
    EXPECT_FALSE(codec.validate("a.b.c", at_time(1'700'000'100)).has_value());
}

}
}
