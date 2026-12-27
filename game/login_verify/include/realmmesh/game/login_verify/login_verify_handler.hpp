#pragma once

#include "realmmesh/game/common/account_store.hpp"
#include "realmmesh/game/common/identity_token.hpp"
#include "realmmesh/network/http/http1_response.hpp"

#include <chrono>
#include <functional>
#include <string>
#include <string_view>

namespace realm::observability {
class MetricsRegistry;
}

namespace realm::game::login_verify {

inline constexpr std::string_view identity_token_issuer =
    "realmmesh/login-verify";
inline constexpr std::chrono::seconds identity_token_ttl{1800};

inline constexpr int error_invalid_request{1000};
inline constexpr int error_invalid_credentials{1001};
inline constexpr int error_account_banned{1002};
inline constexpr int error_not_whitelisted{1003};
inline constexpr int error_data_unavailable{1004};
inline constexpr int error_verifier_busy{1005};

class LoginVerifyHandler final {
public:
    using Clock = std::function<std::chrono::system_clock::time_point()>;

    LoginVerifyHandler(
        const common::AccountStore& store,
        const common::IdentityTokenCodec& codec,
        Clock clock,
        std::string_view issuer = identity_token_issuer,
        std::chrono::seconds ttl = identity_token_ttl,
        observability::MetricsRegistry* metrics = nullptr);

    [[nodiscard]] static bool is_verification(
        std::string_view method, std::string_view target);

    [[nodiscard]] network::Http1Response busy_response(
        std::chrono::seconds retry_after) const;

    [[nodiscard]] network::Http1Response handle(
        std::string_view method,
        std::string_view target,
        std::string_view body) const;

private:
    const common::AccountStore* store_;
    const common::IdentityTokenCodec* codec_;
    Clock clock_;
    std::string issuer_;
    std::chrono::seconds ttl_;
    observability::MetricsRegistry* metrics_{nullptr};
};

}
