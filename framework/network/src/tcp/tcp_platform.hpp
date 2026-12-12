#pragma once

#include <csignal>

namespace realm::network::detail {

struct IgnoreSigpipeOnStartup {
    IgnoreSigpipeOnStartup() noexcept {
        static_cast<void>(std::signal(SIGPIPE, SIG_IGN));
    }
};

[[nodiscard]] int create_stream_socket(bool ipv6);

[[nodiscard]] int accept_nonblocking(int listener);

}
