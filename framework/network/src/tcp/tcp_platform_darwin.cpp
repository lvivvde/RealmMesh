#include "tcp_platform.hpp"

#include <cerrno>
#include <fcntl.h>
#include <sys/socket.h>
#include <system_error>
#include <unistd.h>

namespace realm::network::detail {
namespace {

[[maybe_unused]] const IgnoreSigpipeOnStartup ignore_sigpipe_on_startup{};

void disable_sigpipe_on_socket(int descriptor) {
    const int enabled = 1;
    if (::setsockopt(
            descriptor, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) <
        0) {
        throw std::system_error(
            errno, std::generic_category(), "setsockopt(SO_NOSIGPIPE)");
    }
}

void make_nonblocking_and_cloexec(int descriptor) {
    const int status_flags = ::fcntl(descriptor, F_GETFL, 0);
    if (status_flags < 0 ||
        ::fcntl(descriptor, F_SETFL, status_flags | O_NONBLOCK) < 0) {
        throw std::system_error(
            errno, std::generic_category(), "fcntl(F_SETFL)");
    }

    const int descriptor_flags = ::fcntl(descriptor, F_GETFD, 0);
    if (descriptor_flags < 0 ||
        ::fcntl(descriptor, F_SETFD, descriptor_flags | FD_CLOEXEC) < 0) {
        throw std::system_error(
            errno, std::generic_category(), "fcntl(F_SETFD)");
    }
}

}

int create_stream_socket(bool ipv6) {
    const int descriptor = ::socket(ipv6 ? AF_INET6 : AF_INET, SOCK_STREAM, 0);
    if (descriptor < 0) {
        throw std::system_error(errno, std::generic_category(), "socket");
    }

    try {
        make_nonblocking_and_cloexec(descriptor);
        disable_sigpipe_on_socket(descriptor);
    } catch (...) {
        ::close(descriptor);
        throw;
    }
    return descriptor;
}

int accept_nonblocking(int listener) {
    while (true) {
        const int client = ::accept(listener, nullptr, nullptr);
        if (client >= 0) {
            try {
                make_nonblocking_and_cloexec(client);
                disable_sigpipe_on_socket(client);
            } catch (const std::system_error& error) {
                ::close(client);
                if (error.code() == std::errc::invalid_argument) {
                    continue;
                }
                throw;
            }
            return client;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == ECONNABORTED) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return -1;
        }
        throw std::system_error(errno, std::generic_category(), "accept");
    }
}

}
