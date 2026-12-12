#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>

namespace realm::game::client {

struct PollTierConfig final {
    std::uint64_t far_position{1000};
    std::uint64_t near_position{10};
    std::chrono::milliseconds initial_interval{2000};
    std::chrono::milliseconds far_interval{5000};
    std::chrono::milliseconds near_interval{1000};
    std::uint32_t backoff_after_failures{3};
    std::chrono::milliseconds backoff_cap{30000};
    std::chrono::milliseconds min_interval{1000};
    double jitter_ratio{0.2};
};

using JitterSource = std::function<double()>;

[[nodiscard]] JitterSource make_random_jitter_source();

class AdaptivePoller final {
public:
    explicit AdaptivePoller(
        PollTierConfig config = {},
        JitterSource jitter = make_random_jitter_source());

    [[nodiscard]] std::chrono::milliseconds next_interval(
        std::uint64_t position) const;

    void record_success() noexcept;
    void record_failure() noexcept;
    [[nodiscard]] std::uint32_t consecutive_failures() const noexcept {
        return consecutive_failures_;
    }

    [[nodiscard]] static std::optional<std::chrono::seconds> estimate_eta(
        std::uint64_t position, double admit_rate);

private:
    [[nodiscard]] std::chrono::milliseconds tier_interval(
        std::uint64_t position) const;
    [[nodiscard]] std::chrono::milliseconds apply_jitter(
        std::chrono::milliseconds base) const;

    PollTierConfig config_;
    JitterSource jitter_;
    std::uint32_t consecutive_failures_{0};
};

}
