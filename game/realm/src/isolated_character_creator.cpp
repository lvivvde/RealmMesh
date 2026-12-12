#include "realmmesh/game/realm/isolated_character_creator.hpp"
#include "realmmesh/player_data_internal/v1/player_data_internal.pb.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <limits>
#include <thread>
#include <utility>

namespace realm::game::realm {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using common::CreateCharacterOutcome;
namespace wire = realmmesh::protocol::player_data_internal::v1;
constexpr std::size_t max_frame = 64 * 1024;
constexpr int worker_fd = 3;

[[noreturn]] void unavailable() {
    throw common::PlayerDataError("isolated character creation unavailable; outcome may be unknown");
}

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
        int flags = MSG_DONTWAIT;
#ifdef MSG_NOSIGNAL
        flags |= MSG_NOSIGNAL;
#endif
        const auto count = sending ? ::send(fd, data, size, flags)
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

std::string executable_path() {
    std::array<char, 4096> path{};
#ifdef __APPLE__
    auto size = static_cast<std::uint32_t>(path.size());
    if (_NSGetExecutablePath(path.data(), &size) != 0) unavailable();
    return std::filesystem::canonical(path.data()).string();
#else
    const auto size = ::readlink("/proc/self/exe", path.data(), path.size());
    if (size <= 0 || static_cast<std::size_t>(size) == path.size()) unavailable();
    return std::string(path.data(), static_cast<std::size_t>(size));
#endif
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

std::uint32_t milliseconds(std::chrono::milliseconds value) {
    if (value <= 0ms || value.count() > std::numeric_limits<std::int32_t>::max()) unavailable();
    return static_cast<std::uint32_t>(value.count());
}
}

IsolatedCharacterCreator::IsolatedCharacterCreator(
    common::PlayerDataConfig config, std::chrono::milliseconds cleanup_reserve)
    : config_(std::move(config)), cleanup_reserve_(cleanup_reserve), executable_(executable_path()) {
    if (cleanup_reserve <= 0ms) throw std::invalid_argument("invalid character cleanup reserve");
}

common::CreateCharacterResult IsolatedCharacterCreator::create(
    std::uint64_t account_id, std::uint32_t realm_id, std::string_view name,
    std::size_t max_characters, Clock::time_point deadline) const {
    const auto work_deadline = deadline - cleanup_reserve_;
    if (Clock::now() >= work_deadline || max_characters > 1000) unavailable();
    wire::CreateRequest request;
    request.set_version(1);
    request.set_uri(config_.uri);
    request.set_database(config_.database);
    request.set_server_selection_ms(milliseconds(config_.options.server_selection_timeout));
    request.set_socket_ms(milliseconds(config_.options.socket_timeout));
    request.set_write_concern_ms(milliseconds(config_.options.write_concern_timeout));
    request.set_transaction_ms(milliseconds(config_.options.transaction_timeout));
    request.set_pool_wait_ms(milliseconds(config_.options.pool_wait_timeout));
    request.set_account_id(account_id);
    request.set_realm_id(realm_id);
    request.set_name(std::string(name));
    request.set_max_characters(static_cast<std::uint32_t>(max_characters));
    request.set_lifetime_ms(milliseconds(std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now())));
    int pair[2];
#ifdef __APPLE__
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) unavailable();
#else
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) unavailable();
#endif
    Descriptor parent{pair[0]}, worker{pair[1]};
    if (::fcntl(parent.value, F_SETFD, FD_CLOEXEC) < 0 ||
        ::fcntl(worker.value, F_SETFD, FD_CLOEXEC) < 0) unavailable();
#ifdef __APPLE__
    const int enabled = 1;
    if (::setsockopt(parent.value, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) != 0 ||
        ::setsockopt(worker.value, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) != 0) unavailable();
#endif
    SpawnSetup setup;
    checked(posix_spawn_file_actions_addclose(&setup.actions, parent.value));
    checked(posix_spawn_file_actions_adddup2(&setup.actions, worker.value, worker_fd));
    if (worker.value != worker_fd) checked(posix_spawn_file_actions_addclose(&setup.actions, worker.value));
    checked(posix_spawn_file_actions_addopen(&setup.actions, 0, "/dev/null", O_RDWR, 0));
    checked(posix_spawn_file_actions_adddup2(&setup.actions, 0, 1));
    checked(posix_spawn_file_actions_adddup2(&setup.actions, 0, 2));
#ifdef __APPLE__
    checked(posix_spawnattr_setflags(&setup.attributes, POSIX_SPAWN_CLOEXEC_DEFAULT));
#else
    checked(posix_spawn_file_actions_addclosefrom_np(&setup.actions, worker_fd + 1));
#endif
    std::array<char*, 3> arguments{const_cast<char*>(executable_.c_str()),
        const_cast<char*>("--player-data-worker"), nullptr};
    if (Clock::now() >= work_deadline) unavailable();
    pid_t pid = -1;
    std::array<char*, 1> environment{nullptr};
    checked(posix_spawn(&pid, executable_.c_str(), &setup.actions,
                        &setup.attributes, arguments.data(), environment.data()));
    Child child{pid};
    ::close(worker.value);
    worker.value = -1;
    send_frame(parent.value, request.SerializeAsString(), work_deadline);
    const auto bytes = receive_frame(parent.value, work_deadline);
    child.finish(deadline);
    if (Clock::now() >= deadline) unavailable();
    wire::CreateReply reply;
    if (!reply.ParseFromString(bytes) || reply.version() != 1 || !reply.ok())
        unavailable();
    switch (reply.outcome()) {
    case wire::CREATED:
        if (reply.character_id() == 0 || reply.name() != name) unavailable();
        return {CreateCharacterOutcome::Created,
                {reply.character_id(), reply.name(), reply.exp(), reply.last_training_seq()}};
    case wire::NAME_TAKEN:
        return {CreateCharacterOutcome::NameTaken, {}};
    case wire::LIMIT_REACHED:
        return {CreateCharacterOutcome::LimitReached, {}};
    default:
        unavailable();
    }
}

int run_character_worker() noexcept {
    try {
        wire::CreateRequest request;
        if (!request.ParseFromString(receive_frame(worker_fd, Clock::now() + 30s)) ||
            request.version() != 1 || request.lifetime_ms() == 0 ||
            request.lifetime_ms() > 60'000 || request.account_id() == 0 ||
            request.realm_id() == 0 || request.name().empty() ||
            request.max_characters() == 0 || request.max_characters() > 1000 ||
            request.uri().empty() || request.database().empty() ||
            !request.server_selection_ms() || !request.socket_ms() ||
            !request.write_concern_ms() || !request.transaction_ms() ||
            !request.pool_wait_ms())
            return 2;
        const auto deadline = Clock::now() + std::chrono::milliseconds(request.lifetime_ms());
        std::thread([deadline] {
            for (;;) {
                char byte;
                const auto result = ::recv(worker_fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
                if (result == 0 || Clock::now() >= deadline) std::_Exit(124);
                if (result < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
                    std::_Exit(124);
                std::this_thread::sleep_for(10ms);
            }
        }).detach();
        wire::CreateReply reply;
        reply.set_version(1);
        std::optional<common::MongoPlayerDataStore> store;
        try {
            common::MongoPlayerDataOptions options;
            options.server_selection_timeout = std::chrono::milliseconds(request.server_selection_ms());
            options.socket_timeout = std::chrono::milliseconds(request.socket_ms());
            options.write_concern_timeout = std::chrono::milliseconds(request.write_concern_ms());
            options.transaction_timeout = std::chrono::milliseconds(request.transaction_ms());
            options.pool_wait_timeout = std::chrono::milliseconds(request.pool_wait_ms());
            store.emplace(request.uri(), request.database(), options);
            const auto result = store->create_character(
                request.account_id(), request.realm_id(),
                request.name(), request.max_characters());
            switch (result.outcome) {
            case CreateCharacterOutcome::Created:
                reply.set_outcome(wire::CREATED);
                break;
            case CreateCharacterOutcome::NameTaken:
                reply.set_outcome(wire::NAME_TAKEN);
                break;
            case CreateCharacterOutcome::LimitReached:
                reply.set_outcome(wire::LIMIT_REACHED);
                break;
            }
            reply.set_character_id(result.character.character_id);
            reply.set_name(result.character.name);
            reply.set_exp(result.character.exp);
            reply.set_last_training_seq(result.character.last_training_seq);
            reply.set_ok(true);
        } catch (...) {
            reply.set_ok(false);
        }
        send_frame(worker_fd, reply.SerializeAsString(), deadline);
        std::_Exit(0);
    } catch (...) { return 2; }
}
}
