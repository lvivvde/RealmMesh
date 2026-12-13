#pragma once

#include <spawn.h>
#include <string>

namespace realm::game::common::character_worker {

[[nodiscard]] std::string executable_path();
void open_channel(int (&sockets)[2]);
[[nodiscard]] int send_flags();
void restrict_inheritance(
    posix_spawn_file_actions_t& actions, posix_spawnattr_t& attributes,
    int worker_fd);

}
