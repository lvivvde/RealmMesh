#pragma once

#include "realmmesh/game/login_verify/login_verify_config.hpp"
#include "realmmesh/game/login_verify/login_verify_dispatcher.hpp"
#include "realmmesh/game/login_verify/login_verify_handler.hpp"
#include "realmmesh/network/transport/message_transport.hpp"

#include <memory>
#include <vector>

namespace realm::network {
class HttpServer;
}

namespace realm::observability {
class Logger;
class MetricsRegistry;
}

namespace realm::game::common {
class AccountStore;
class IdentityTokenCodec;
}

namespace realm::game::login_verify {

class LoginVerifyService final {
public:
    explicit LoginVerifyService(
        LoginVerifyConfig config,
        observability::MetricsRegistry* metrics = nullptr);
    ~LoginVerifyService();

    LoginVerifyService(const LoginVerifyService&) = delete;
    LoginVerifyService& operator=(const LoginVerifyService&) = delete;

    void start(observability::Logger* logger = nullptr);
    void stop();

    void tick();

    [[nodiscard]] bool running() const noexcept;
    [[nodiscard]] const std::vector<network::TransportEndpoint>&
    local_endpoints() const noexcept;

private:
    LoginVerifyConfig config_;
    observability::MetricsRegistry* metrics_{nullptr};
    std::unique_ptr<common::AccountStore> store_;
    std::unique_ptr<common::IdentityTokenCodec> codec_;
    std::unique_ptr<LoginVerifyHandler> handler_;
    std::unique_ptr<LoginVerifyDispatcher> dispatcher_;
    std::unique_ptr<network::HttpServer> server_;
    std::vector<network::TransportEndpoint> endpoints_;
};

}
