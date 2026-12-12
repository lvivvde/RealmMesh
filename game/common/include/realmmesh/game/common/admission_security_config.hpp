#pragma once

#include "realmmesh/game/common/admission_grant.hpp"
#include "realmmesh/game/common/queue_number_v2.hpp"

#include <chrono>
#include <optional>
#include <vector>

namespace realm::game::common {

struct QueueAdmissionSecurityConfig final {
    std::optional<QueueNumberV2SigningKey> active_queue_number_key;
    std::vector<QueueNumberV2VerificationKey> queue_number_verification_keys;
    std::optional<AdmissionGrantSigningKey> active_admission_grant_key;
    std::vector<AdmissionGrantVerificationKey>
        admission_grant_verification_keys;
    std::chrono::seconds queue_number_ttl{3600};
    AdmissionGrantPolicy admission_grant;

    void validate() const;
};

}
