#include "character_worker_platform.hpp"
#include "character_worker_ipc.hpp"

#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cstddef>

namespace realm::game::common::character_worker {

std::string executable_path() {
    std::array<char, 4096> path{};
    const auto size = ::readlink("/proc/self/exe", path.data(), path.size());
    if (size <= 0 || static_cast<std::size_t>(size) == path.size())
        unavailable();
    return std::string(path.data(), static_cast<std::size_t>(size));
}

void open_channel(int (&sockets)[2]) {
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0)
        unavailable();
}

int send_flags() { return MSG_DONTWAIT | MSG_NOSIGNAL; }

void restrict_inheritance(
    posix_spawn_file_actions_t& actions, posix_spawnattr_t&, int worker_fd) {
    if (posix_spawn_file_actions_addclosefrom_np(&actions, worker_fd + 1) != 0)
        unavailable();
}

}
