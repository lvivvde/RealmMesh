#pragma once

#include "realmmesh/concurrency/bounded_work_pool.hpp"
#include "realmmesh/game/login_verify/login_verify_handler.hpp"
#include "realmmesh/network/http/http_server.hpp"

#include <chrono>
#include <cstddef>
#include <vector>

namespace realm::game::login_verify {

inline constexpr std::chrono::seconds verifier_busy_retry_after{1};

class LoginVerifyDispatcher final {
public:
    struct Limits final {
        std::size_t workers{4};
        std::size_t capacity{64};
    };

    struct Completion final {
        network::HttpResponseToken token{0};
        network::Http1Response response;
    };

    LoginVerifyDispatcher(const LoginVerifyHandler& handler, Limits limits);

    LoginVerifyDispatcher(const LoginVerifyDispatcher&) = delete;
    LoginVerifyDispatcher& operator=(const LoginVerifyDispatcher&) = delete;

    [[nodiscard]] network::HttpHandlerResult dispatch(
        const network::Http1Request& request,
        network::HttpResponseToken token);

    [[nodiscard]] std::vector<Completion> drain(std::size_t max_items);

private:
    const LoginVerifyHandler* handler_;
    concurrency::BoundedWorkPool<network::Http1Response> pool_;
};

}
