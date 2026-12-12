#pragma once

#include <string_view>

namespace realm::game::client {

enum class LoginStage {
    Idle,
    Verifying,
    Queued,
    Admitted,
    GatewayConnecting,
    HandoffReceived,
    RealmConnecting,
    InGame,
};

[[nodiscard]] std::string_view login_stage_name(LoginStage stage) noexcept;

enum class ChainFailure {
    None,
    VerifyRejected,
    TicketRejected,
    ProgressFailed,
    AdmitTimeout,
    GatewayConnectFailed,
    AttachRejected,
    HandoffTimeout,
    HandoffRejected,
    RealmConnectFailed,
    EnterRealmRejected,
    DeadlineExceeded,
};

[[nodiscard]] std::string_view chain_failure_name(
    ChainFailure failure) noexcept;

}
