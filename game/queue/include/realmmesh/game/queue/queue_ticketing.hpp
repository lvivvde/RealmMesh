#pragma once

#include "realmmesh/game/common/admission_grant.hpp"
#include "realmmesh/game/common/identity_token.hpp"
#include "realmmesh/game/common/queue_number_v2.hpp"
#include "realmmesh/game/queue/queue_core.hpp"
#include "realmmesh/game/queue/queue_store.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace realm::game::queue {

struct IssuedQueueTicket final {
    QueueIssueStatus status{QueueIssueStatus::Unavailable};
    std::string queue_number_token;
    std::uint64_t number{0};
    std::uint64_t estimated_wait_seconds{0};
};

enum class QueueTicketQueryStatus {
    Queued,
    Admitted,
    InvalidQueueNumber,
    ReleaseExpired,
};

struct QueueTicketQuery final {
    QueueTicketQueryStatus status{QueueTicketQueryStatus::InvalidQueueNumber};
    std::uint64_t number{0};
    std::uint64_t position{0};
    std::uint64_t estimated_wait_seconds{0};
    std::optional<std::string> admission_grant;
    std::uint64_t admission_grant_expires_in_seconds{0};
};

class QueueTicketing final {
public:
    struct Progress {
        std::uint64_t released_number;
        std::uint64_t admit_rate;
    };

    QueueTicketing(
        QueueCore& core,
        QueueStateStore& store,
        common::QueueNumberV2Codec queue_numbers,
        common::AdmissionGrantIssuer admission_grants);

    [[nodiscard]] IssuedQueueTicket issue(
        const common::IdentityClaims& identity,
        std::chrono::system_clock::time_point now);

    [[nodiscard]] IssuedQueueTicket sign(
        const common::IdentityClaims& identity,
        const QueueIssueReceipt& receipt,
        std::chrono::system_clock::time_point now) const;

    [[nodiscard]] IssuedQueueTicket sign_with_progress(
        const common::IdentityClaims& identity,
        const QueueIssueReceipt& receipt,
        Progress current) const;

    [[nodiscard]] QueueTicketQuery query(
        std::string_view queue_number_token,
        std::chrono::system_clock::time_point now) const;

    [[nodiscard]] std::uint64_t released_number() const noexcept;
    [[nodiscard]] std::uint64_t admit_rate(
        std::chrono::system_clock::time_point now) const;
    [[nodiscard]] Progress progress(
        std::chrono::system_clock::time_point now) const;

private:
    QueueCore* core_;
    QueueStateStore* store_;
    common::QueueNumberV2Codec queue_numbers_;
    common::AdmissionGrantIssuer admission_grants_;
};

}
