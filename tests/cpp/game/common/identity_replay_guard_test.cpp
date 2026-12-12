#include "realmmesh/game/common/identity_token.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <string>

namespace realm::game::common {
namespace {

TEST(IdentityReplayGuardTest, ConsumesOnceAndRejectsReplay) {
    using namespace std::chrono_literals;
    const auto now = std::chrono::system_clock::time_point(1'000s);
    IdentityClaims claims{
        .issuer = "realmmesh/login-verify",
        .account_id = 7,
        .jti = std::string(32, 'a'),
        .issued_at = now,
        .expires_at = now + 30min,
    };

    IdentityReplayGuard guard;
    EXPECT_TRUE(guard.consume(claims, now));
    EXPECT_FALSE(guard.consume(claims, now + 1s));
}

TEST(IdentityReplayGuardTest, DistinctJtiAreIndependent) {
    using namespace std::chrono_literals;
    const auto now = std::chrono::system_clock::time_point(2'000s);
    IdentityReplayGuard guard;
    const IdentityClaims first{
        .issuer = "realmmesh/login-verify",
        .account_id = 7,
        .jti = std::string(31, 'a') + "1",
        .issued_at = now,
        .expires_at = now + 30min,
    };
    const IdentityClaims second{
        .issuer = "realmmesh/login-verify",
        .account_id = 8,
        .jti = std::string(31, 'a') + "2",
        .issued_at = now,
        .expires_at = now + 30min,
    };

    EXPECT_TRUE(guard.consume(first, now));
    EXPECT_TRUE(guard.consume(second, now));
    EXPECT_FALSE(guard.consume(first, now));
}

TEST(IdentityReplayGuardTest, ExpiredEntriesAreEvictedNotReplayed) {
    using namespace std::chrono_literals;
    const auto now = std::chrono::system_clock::time_point(3'000s);
    IdentityReplayGuard guard;
    const IdentityClaims stale{
        .issuer = "realmmesh/login-verify",
        .account_id = 7,
        .jti = std::string(32, 'b'),
        .issued_at = now,
        .expires_at = now + 30min,
    };
    EXPECT_TRUE(guard.consume(stale, now));

    const IdentityClaims renewed = stale;
    const auto after_leeway = stale.expires_at + jws_clock_leeway + 1s;
    EXPECT_TRUE(guard.consume(renewed, after_leeway));
}

TEST(IdentityReplayGuardTest, ReplayWithinLeewayAfterExpiryIsRejected) {
    using namespace std::chrono_literals;
    const auto now = std::chrono::system_clock::time_point(4'000s);
    IdentityReplayGuard guard;
    const IdentityClaims claims{
        .issuer = "realmmesh/login-verify",
        .account_id = 7,
        .jti = std::string(32, 'c'),
        .issued_at = now,
        .expires_at = now + 30min,
    };
    ASSERT_TRUE(guard.consume(claims, now));

    const auto within_leeway = claims.expires_at + jws_clock_leeway - 1s;
    EXPECT_FALSE(guard.consume(claims, within_leeway));

    const auto after_leeway = claims.expires_at + jws_clock_leeway + 1s;
    EXPECT_TRUE(guard.consume(claims, after_leeway));
}

TEST(IdentityReplayGuardTest, ReplayAtExactLeewayBoundaryIsRejected) {
    using namespace std::chrono_literals;
    const auto now = std::chrono::system_clock::time_point(5'000s);
    IdentityReplayGuard guard;
    const IdentityClaims claims{
        .issuer = "realmmesh/login-verify",
        .account_id = 7,
        .jti = std::string(32, 'd'),
        .issued_at = now,
        .expires_at = now + 30min,
    };
    ASSERT_TRUE(guard.consume(claims, now));

    const auto boundary = claims.expires_at + jws_clock_leeway;
    EXPECT_FALSE(guard.consume(claims, boundary));

    const auto past_boundary = boundary + 1s;
    EXPECT_TRUE(guard.consume(claims, past_boundary));
}

}
}
