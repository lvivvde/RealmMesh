#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace realm::loadgen {

enum class FailureKind {
    None,
    VerifyRejected,
    TicketsRejected,
    PollFailed,
    AdmitTimeout,
    AttachRejected,
    AttachTimeout,
    HandoffTimeout,
    HandoffRejected,
    RealmRejected,
    RealmTimeout,
    ConnectionError,
};

[[nodiscard]] std::string_view failure_kind_name(FailureKind kind);

class LatencyRecorder final {
public:
    void record(double milliseconds);

    [[nodiscard]] double percentile(double p) const;
    [[nodiscard]] double max() const;
    [[nodiscard]] std::uint64_t samples() const;

    struct Summary final {
        std::uint64_t samples{0};
        double p50_ms{0};
        double p99_ms{0};
        double max_ms{0};
    };
    [[nodiscard]] Summary summary() const;

    void merge(const LatencyRecorder& other);

private:
    std::vector<double> samples_;
};

struct PhaseCounters final {
    std::uint64_t attempts{0};
    std::uint64_t failures{0};
    std::map<FailureKind, std::uint64_t> by_kind;
    LatencyRecorder latency;

    void record_success(double milliseconds);
    void record_failure(FailureKind kind, double milliseconds);
    void merge(const PhaseCounters& other);

    FailureKind last_failure{FailureKind::None};
};

struct DialDiagnostics final {
    std::atomic<std::uint64_t> resolve{0};
    std::atomic<std::uint64_t> socket{0};
    std::atomic<std::uint64_t> configure{0};
    std::atomic<std::uint64_t> connect{0};
    std::atomic<std::uint64_t> connect_timeout{0};
    std::atomic<std::uint64_t> ssl_setup{0};
    std::atomic<std::uint64_t> handshake{0};
    std::atomic<std::uint64_t> cancelled{0};
    std::atomic<int> last_errno{0};
};

inline DialDiagnostics dial_diagnostics;

struct ServiceAddress final {
    std::string host{"127.0.0.1"};
    std::uint16_t port{0};
};

}
