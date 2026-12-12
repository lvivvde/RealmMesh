#include "character_worker_ipc.hpp"
#include "character_worker_platform.hpp"
#include "realmmesh/game/common/player_data_store.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <stop_token>
#include <utility>

namespace realm::game::common::character_worker {

[[noreturn]] void unavailable() {
    throw PlayerDataError("isolated player data unavailable; outcome may be unknown");
}

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr std::size_t max_frame = 64 * 1024;
constexpr int worker_fd = 3;

struct Descriptor {
    int value{-1};
    ~Descriptor() { if (value >= 0) ::close(value); }
};

struct Child {
    pid_t pid{-1};
    ~Child() {
        if (pid <= 0) return;
        ::kill(pid, SIGKILL);
        while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
    }
    void finish(Clock::time_point deadline) {
        int status = 0;
        for (;;) {
            const auto result = ::waitpid(pid, &status, WNOHANG);
            if (result == pid) {
                pid = -1;
                if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) unavailable();
                return;
            }
            if (result < 0 && errno != EINTR) {
                if (errno == ECHILD) pid = -1;
                unavailable();
            }
            if (Clock::now() >= deadline) unavailable();
            std::this_thread::sleep_for(1ms);
        }
    }
};

void transfer(int fd, char* data, std::size_t size, bool sending, Clock::time_point deadline) {
    while (size != 0) {
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
        if (remaining <= 0ms) unavailable();
        pollfd poller{fd, static_cast<short>(sending ? POLLOUT : POLLIN), 0};
        const auto timeout = static_cast<int>(std::min<std::int64_t>(remaining.count(), 1000));
        const auto ready = ::poll(&poller, 1, timeout);
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0) unavailable();
        if (ready == 0) continue;
        const auto count = sending ? ::send(fd, data, size, send_flags())
                                   : ::recv(fd, data, size, MSG_DONTWAIT);
        if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        if (count <= 0) unavailable();
        data += count;
        size -= static_cast<std::size_t>(count);
    }
}

void send_frame(int fd, std::string bytes, Clock::time_point deadline) {
    if (bytes.empty() || bytes.size() > max_frame) unavailable();
    auto length = htonl(static_cast<std::uint32_t>(bytes.size()));
    transfer(fd, reinterpret_cast<char*>(&length), sizeof(length), true, deadline);
    transfer(fd, bytes.data(), bytes.size(), true, deadline);
}
std::string receive_frame(int fd, Clock::time_point deadline) {
    std::uint32_t length{};
    transfer(fd, reinterpret_cast<char*>(&length), sizeof(length), false, deadline);
    const auto size = ntohl(length);
    if (size == 0 || size > max_frame) unavailable();
    std::string bytes(size, '\0');
    transfer(fd, bytes.data(), bytes.size(), false, deadline);
    return bytes;
}

struct SpawnSetup {
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attributes;
    SpawnSetup() {
        if (posix_spawn_file_actions_init(&actions) != 0) unavailable();
        if (posix_spawnattr_init(&attributes) != 0) {
            posix_spawn_file_actions_destroy(&actions);
            unavailable();
        }
    }
    ~SpawnSetup() {
        posix_spawnattr_destroy(&attributes);
        posix_spawn_file_actions_destroy(&actions);
    }
};
void checked(int result) { if (result != 0) unavailable(); }

}

std::string exchange(std::string request, Deadline work_deadline) {
    if (request.empty() || request.size() > max_frame ||
        Clock::now() >= work_deadline)
        unavailable();
    static const auto executable = executable_path();
    int pair[2];
    open_channel(pair);
    Descriptor parent{pair[0]}, worker{pair[1]};
    SpawnSetup setup;
    checked(posix_spawn_file_actions_addclose(&setup.actions, parent.value));
    checked(posix_spawn_file_actions_adddup2(&setup.actions, worker.value, worker_fd));
    if (worker.value != worker_fd) checked(posix_spawn_file_actions_addclose(&setup.actions, worker.value));
    checked(posix_spawn_file_actions_addopen(&setup.actions, 0, "/dev/null", O_RDWR, 0));
    checked(posix_spawn_file_actions_adddup2(&setup.actions, 0, 1));
    checked(posix_spawn_file_actions_adddup2(&setup.actions, 0, 2));
    restrict_inheritance(setup.actions, setup.attributes, worker_fd);
    std::array<char*, 3> arguments{const_cast<char*>(executable.c_str()),
        const_cast<char*>("--player-data-worker"), nullptr};
    if (Clock::now() >= work_deadline) unavailable();
    pid_t pid = -1;
    std::array<char*, 1> environment{nullptr};
    checked(posix_spawn(&pid, executable.c_str(), &setup.actions,
                        &setup.attributes, arguments.data(), environment.data()));
    Child child{pid};
    ::close(worker.value);
    worker.value = -1;
    send_frame(parent.value, std::move(request), work_deadline);
    auto bytes = receive_frame(parent.value, work_deadline);
    child.finish(work_deadline);
    return bytes;
}

std::string receive_request() {
    return receive_frame(worker_fd, Clock::now() + 30s);
}

std::jthread monitor_parent(Deadline deadline) {
    return std::jthread([deadline](std::stop_token stop) {
        while (!stop.stop_requested()) {
            const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(
                deadline - Clock::now());
            if (remaining <= 0ms) std::_Exit(124);
            pollfd parent{worker_fd, POLLIN, 0};
            const auto result = ::poll(
                &parent, 1, static_cast<int>(std::min(remaining, 100ms).count()));
            if (result > 0 || (result < 0 && errno != EINTR)) std::_Exit(124);
        }
    });
}

[[noreturn]] void send_reply(std::string reply, Deadline deadline) {
    send_frame(worker_fd, std::move(reply), deadline);
    std::_Exit(0);
}

}
