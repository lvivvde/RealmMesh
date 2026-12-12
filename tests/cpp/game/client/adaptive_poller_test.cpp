#include "realmmesh/game/client/adaptive_poller.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace realm::game::client {
namespace {

using std::chrono::milliseconds;

[[nodiscard]] JitterSource scripted_jitter(std::vector<double> values) {
    auto index = std::make_shared<std::size_t>(0);
    return [values = std::move(values), index] {
        const auto value = values[*index < values.size() ? *index
                                                         : values.size() - 1];
        ++*index;
        return value;
    };
}

[[nodiscard]] PollTierConfig spec_defaults() {
    PollTierConfig config;
    config.jitter_ratio = 0.0;
    return config;
}

TEST(AdaptivePollerTest, TiersFollowSpecThresholds) {
    AdaptivePoller poller(spec_defaults());

    EXPECT_EQ(poller.next_interval(0), milliseconds{1000});
    EXPECT_EQ(poller.next_interval(10), milliseconds{1000});
    EXPECT_EQ(poller.next_interval(11), milliseconds{2000});
    EXPECT_EQ(poller.next_interval(1000), milliseconds{2000});
    EXPECT_EQ(poller.next_interval(1001), milliseconds{5000});
    EXPECT_EQ(poller.next_interval(50000), milliseconds{5000});
}

TEST(AdaptivePollerTest, JitterStaysWithinTwentyPercentAndHonoursFloor) {
    AdaptivePoller poller(PollTierConfig{},
                          scripted_jitter({0.0, 1.0, 0.5, 0.0, 1.0, 1.0}));

    EXPECT_EQ(poller.next_interval(5000), milliseconds{4000});
    EXPECT_EQ(poller.next_interval(5000), milliseconds{6000});
    EXPECT_EQ(poller.next_interval(5000), milliseconds{5000});

    EXPECT_EQ(poller.next_interval(5), milliseconds{1000});
    EXPECT_EQ(poller.next_interval(5), milliseconds{1200});
}

TEST(AdaptivePollerTest, BackoffDoublesAfterThresholdAndCaps) {
    AdaptivePoller poller(spec_defaults());

    poller.record_failure();
    poller.record_failure();
    EXPECT_EQ(poller.consecutive_failures(), 2U);
    EXPECT_EQ(poller.next_interval(5), milliseconds{1000});

    poller.record_failure();
    EXPECT_EQ(poller.next_interval(5), milliseconds{2000});
    poller.record_failure();
    EXPECT_EQ(poller.next_interval(5), milliseconds{4000});

    for (int step = 0; step < 6; ++step) {
        poller.record_failure();
    }
    EXPECT_EQ(poller.next_interval(5), milliseconds{30000});
    EXPECT_EQ(poller.next_interval(50000), milliseconds{30000});

    poller.record_success();
    EXPECT_EQ(poller.consecutive_failures(), 0U);
    EXPECT_EQ(poller.next_interval(5), milliseconds{1000});
}

TEST(AdaptivePollerTest, EstimatesEtaFromPositionOverRate) {
    EXPECT_EQ(AdaptivePoller::estimate_eta(100, 10.0),
              std::chrono::seconds{10});
    EXPECT_EQ(AdaptivePoller::estimate_eta(7, 2.5),
              std::chrono::seconds{2});
    EXPECT_EQ(AdaptivePoller::estimate_eta(0, 10.0), std::chrono::seconds{0});
    EXPECT_EQ(AdaptivePoller::estimate_eta(100, 0.0), std::nullopt);
    EXPECT_EQ(AdaptivePoller::estimate_eta(100, -1.0), std::nullopt);
}

TEST(AdaptivePollerTest, DefaultJitterSourceVariesWithinUnitInterval) {
    const auto jitter = make_random_jitter_source();
    bool varies = false;
    const auto first = jitter();
    for (int index = 0; index < 64; ++index) {
        const auto value = jitter();
        EXPECT_GE(value, 0.0);
        EXPECT_LT(value, 1.0);
        varies = varies || value != first;
    }
    EXPECT_TRUE(varies);
}

}
}
