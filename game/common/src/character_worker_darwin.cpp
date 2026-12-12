#include "character_worker_platform.hpp"
#include "character_worker_ipc.hpp"

#include <fcntl.h>
#include <mach-o/dyld.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cstdint>
#include <filesystem>

namespace realm::game::common::character_worker {

std::string executable_path() {
    std::array<char, 4096> path{};
    auto size = static_cast<std::uint32_t>(path.size());
    if (_NSGetExecutablePath(path.data(), &size) != 0) unavailable();
    return std::filesystem::canonical(path.data()).string();
}

void open_channel(int (&sockets)[2]) {
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) unavailable();
    const int enabled = 1;
    for (const auto fd : sockets) {
        if (::fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 ||
            ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) != 0) {
            ::close(sockets[0]);
            ::close(sockets[1]);
            unavailable();
        }
    }
}

int send_flags() { return MSG_DONTWAIT; }

void restrict_inheritance(
    posix_spawn_file_actions_t&, posix_spawnattr_t& attributes, int) {
    if (posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT) != 0)
        unavailable();
}

}
