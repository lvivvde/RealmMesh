#include "realmmesh/game/common/isolated_character_data.hpp"
#include "realmmesh/game/common/player_data_store.hpp"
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
#include <limits>
#include <optional>
#include <stop_token>
#include <thread>
#include <utility>

namespace realm::game::common {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
namespace wire = realmmesh::protocol::player_data_internal::v1;
constexpr std::size_t max_frame = 64 * 1024;
constexpr int worker_fd = 3;

[[noreturn]] void unavailable() {
    throw PlayerDataError("isolated player data unavailable; outcome may be unknown");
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

constexpr std::uint32_t version = 2;
constexpr std::size_t max_character_limit = 1000;

bool valid_request(const wire::DataRequest& request) {
    if (request.version() != version || request.account_id() == 0 || request.realm_id() == 0 ||
        request.uri().empty() || request.database().empty() || !request.server_selection_ms() ||
        !request.socket_ms() || !request.write_concern_ms() || !request.transaction_ms() ||
        !request.pool_wait_ms() || request.write_concern_ms() > request.socket_ms())
        return false;
    const bool has_character = request.character_id() != 0;
    switch (request.command_case()) {
        case wire::DataRequest::kList:
            return !has_character && request.list();
        case wire::DataRequest::kCreate:
            return !has_character && !request.create().name().empty() &&
                   request.create().max_characters() > 0 &&
                   request.create().max_characters() <= max_character_limit;
        case wire::DataRequest::kSelectCharacter:
            return has_character && request.select_character();
        case wire::DataRequest::kTrain:
            return has_character && request.train().seq() != 0;
        case wire::DataRequest::kDeliverLetter:
        case wire::DataRequest::kEquipTrainingToken:
        case wire::DataRequest::kEquipStarChartRubbing:
            return has_character;
        case wire::DataRequest::kRedeemSupply:
            return has_character && request.redeem_supply() != 0;
        default:
            return false;
    }
}

void encode_character(const RealmCharacter& character, wire::Character& encoded) {
    encoded.set_character_id(character.character_id);
    encoded.set_name(character.name);
    encoded.set_exp(character.exp);
    encoded.set_last_training_seq(character.last_training_seq);
    encoded.set_training_tokens(character.training_tokens);
    encoded.set_expedition_letter_stage(character.expedition_letter_stage);
    encoded.set_training_token_equipped(character.training_token_equipped);
    encoded.set_star_chart_rubbing_equipped(character.star_chart_rubbing_equipped);
    encoded.set_supply_packs(character.supply_packs);
}

RealmCharacter decode_character(const wire::Character& character) {
    if (character.character_id() == 0 || character.name().empty()) unavailable();
    return {
        .character_id = character.character_id(),
        .name = character.name(),
        .exp = character.exp(),
        .last_training_seq = character.last_training_seq(),
        .training_tokens = character.training_tokens(),
        .expedition_letter_stage = character.expedition_letter_stage(),
        .training_token_equipped = character.training_token_equipped(),
        .star_chart_rubbing_equipped = character.star_chart_rubbing_equipped(),
        .supply_packs = character.supply_packs()};
}

wire::DataReply exchange(
    const PlayerDataConfig& config, Clock::time_point work_deadline,
    wire::DataRequest& request) {
    static const auto executable = executable_path();
    if (Clock::now() >= work_deadline) unavailable();
    request.set_version(version);
    request.set_uri(config.uri);
    request.set_database(config.database);
    request.set_server_selection_ms(milliseconds(config.options.server_selection_timeout));
    request.set_socket_ms(milliseconds(config.options.socket_timeout));
    request.set_write_concern_ms(milliseconds(config.options.write_concern_timeout));
    request.set_transaction_ms(milliseconds(config.options.transaction_timeout));
    request.set_pool_wait_ms(milliseconds(config.options.pool_wait_timeout));
    request.set_work_deadline_ns(std::chrono::duration_cast<std::chrono::nanoseconds>(
        work_deadline.time_since_epoch()).count());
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
    send_frame(parent.value, request.SerializeAsString(), work_deadline);
    const auto bytes = receive_frame(parent.value, work_deadline);
    child.finish(work_deadline);
    wire::DataReply reply;
    if (!reply.ParseFromString(bytes) || reply.version() != version || !reply.ok())
        unavailable();
    return reply;
}

void execute(RealmCharacterStore& store, const wire::DataRequest& request,
             wire::DataReply& reply) {
    const auto account = request.account_id();
    const auto realm = request.realm_id();
    const auto character = request.character_id();
    const auto report = [&](const std::optional<RealmCharacter>& result) {
        if (result) encode_character(*result, *reply.add_characters());
    };
    switch (request.command_case()) {
        case wire::DataRequest::kList: {
            const auto roster = store.list_characters(account, realm);
            for (const auto& character : roster.characters)
                encode_character(character, *reply.add_characters());
            reply.set_last_selected_character_id(roster.last_selected_character_id);
            break;
        }
        case wire::DataRequest::kCreate: {
            const auto& create = request.create();
            const auto result = store.create_character(
                account, realm, create.name(), create.max_characters());
            switch (result.outcome) {
                case CreateCharacterOutcome::Created:
                    reply.set_create_outcome(wire::CREATED);
                    encode_character(result.character, *reply.add_characters());
                    break;
                case CreateCharacterOutcome::NameTaken:
                    reply.set_create_outcome(wire::NAME_TAKEN);
                    break;
                case CreateCharacterOutcome::LimitReached:
                    reply.set_create_outcome(wire::LIMIT_REACHED);
                    break;
            }
            break;
        }
        case wire::DataRequest::kSelectCharacter:
            report(store.choose_character(account, realm, character));
            break;
        case wire::DataRequest::kTrain: {
            const auto result = store.record_training({
                account, realm, character, request.train().seq(), request.train().exp()});
            if (result) {
                reply.set_training_committed(result->committed);
                encode_character(result->character, *reply.add_characters());
            }
            break;
        }
        case wire::DataRequest::kDeliverLetter:
            report(store.update_expedition_letter(account, realm, character, request.deliver_letter()));
            break;
        case wire::DataRequest::kEquipTrainingToken:
            report(store.set_training_token_equipped(
                account, realm, character, request.equip_training_token()));
            break;
        case wire::DataRequest::kEquipStarChartRubbing:
            report(store.set_star_chart_rubbing_equipped(
                account, realm, character, request.equip_star_chart_rubbing()));
            break;
        case wire::DataRequest::kRedeemSupply:
            report(store.redeem_camp_supply(account, realm, character, request.redeem_supply()));
            break;
        default:
            unavailable();
    }
}

wire::DataRequest for_character(
    std::uint64_t account, std::uint32_t realm, std::uint64_t character = 0) {
    wire::DataRequest request;
    request.set_account_id(account);
    request.set_realm_id(realm);
    request.set_character_id(character);
    return request;
}

std::optional<RealmCharacter> single_character(const wire::DataReply& reply) {
    if (reply.characters_size() == 0) return std::nullopt;
    if (reply.characters_size() != 1) unavailable();
    return decode_character(reply.characters(0));
}

class IsolatedCharacterStore final : public RealmCharacterStore {
public:
    IsolatedCharacterStore(PlayerDataConfig config, Clock::time_point deadline)
        : config_(std::move(config)), deadline_(deadline) {}

    CharacterRoster list_characters(std::uint64_t account, std::uint32_t realm) const override {
        auto request = for_character(account, realm);
        request.set_list(true);
        const auto reply = exchange(config_, deadline_, request);
        CharacterRoster roster;
        for (const auto& character : reply.characters())
            roster.characters.push_back(decode_character(character));
        roster.last_selected_character_id = reply.last_selected_character_id();
        return roster;
    }

    CreateCharacterResult create_character(
        std::uint64_t account, std::uint32_t realm, std::string_view name,
        std::size_t max_characters) override {
        if (max_characters > max_character_limit) unavailable();
        auto request = for_character(account, realm);
        request.mutable_create()->set_name(std::string(name));
        request.mutable_create()->set_max_characters(static_cast<std::uint32_t>(max_characters));
        const auto reply = exchange(config_, deadline_, request);
        switch (reply.create_outcome()) {
            case wire::CREATED:
                if (reply.characters_size() != 1 || reply.characters(0).name() != name)
                    unavailable();
                return {CreateCharacterOutcome::Created, decode_character(reply.characters(0))};
            case wire::NAME_TAKEN:
                if (reply.characters_size() != 0) unavailable();
                return {CreateCharacterOutcome::NameTaken, {}};
            case wire::LIMIT_REACHED:
                if (reply.characters_size() != 0) unavailable();
                return {CreateCharacterOutcome::LimitReached, {}};
            default:
                unavailable();
        }
    }

    std::optional<RealmCharacter> choose_character(
        std::uint64_t account, std::uint32_t realm, std::uint64_t character) override {
        auto request = for_character(account, realm, character);
        request.set_select_character(true);
        return single_character(exchange(config_, deadline_, request));
    }

    std::optional<TrainingWriteResult> record_training(const TrainingWrite& write) override {
        auto request = for_character(write.account_id, write.realm_id, write.character_id);
        request.mutable_train()->set_seq(write.seq);
        request.mutable_train()->set_exp(write.exp);
        const auto reply = exchange(config_, deadline_, request);
        auto character = single_character(reply);
        if (!character) return std::nullopt;
        return TrainingWriteResult{reply.training_committed(), std::move(*character)};
    }

    std::optional<RealmCharacter> update_expedition_letter(
        std::uint64_t account, std::uint32_t realm, std::uint64_t character, bool deliver) override {
        auto request = for_character(account, realm, character);
        request.set_deliver_letter(deliver);
        return single_character(exchange(config_, deadline_, request));
    }

    std::optional<RealmCharacter> set_training_token_equipped(
        std::uint64_t account, std::uint32_t realm, std::uint64_t character, bool equipped) override {
        auto request = for_character(account, realm, character);
        request.set_equip_training_token(equipped);
        return single_character(exchange(config_, deadline_, request));
    }

    std::optional<RealmCharacter> set_star_chart_rubbing_equipped(
        std::uint64_t account, std::uint32_t realm, std::uint64_t character, bool equipped) override {
        auto request = for_character(account, realm, character);
        request.set_equip_star_chart_rubbing(equipped);
        return single_character(exchange(config_, deadline_, request));
    }

    std::optional<RealmCharacter> redeem_camp_supply(
        std::uint64_t account, std::uint32_t realm, std::uint64_t character,
        std::uint64_t target_count) override {
        auto request = for_character(account, realm, character);
        request.set_redeem_supply(target_count);
        return single_character(exchange(config_, deadline_, request));
    }

private:
    PlayerDataConfig config_;
    Clock::time_point deadline_;
};
}

std::unique_ptr<RealmCharacterStore> isolated_character_store(
    PlayerDataConfig config, Clock::time_point work_deadline) {
    return std::make_unique<IsolatedCharacterStore>(std::move(config), work_deadline);
}

int run_character_worker() noexcept {
    try {
        wire::DataRequest request;
        if (!request.ParseFromString(receive_frame(worker_fd, Clock::now() + 30s)) ||
            !valid_request(request))
            return 2;
        const auto deadline = Clock::time_point{
            std::chrono::duration_cast<Clock::duration>(
                std::chrono::nanoseconds(request.work_deadline_ns()))};
        const auto now = Clock::now();
        if (deadline <= now || deadline > now + 60s) return 2;
        std::jthread monitor([deadline](std::stop_token stop) {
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
        wire::DataReply reply;
        reply.set_version(version);
        std::optional<MongoPlayerDataStore> store;
        try {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - Clock::now());
            if (remaining <= 0ms) unavailable();
            const auto bound = [&](std::uint32_t configured) {
                return std::min(std::chrono::milliseconds(configured), remaining);
            };
            MongoPlayerDataOptions options;
            options.server_selection_timeout = bound(request.server_selection_ms());
            options.socket_timeout = bound(request.socket_ms());
            options.write_concern_timeout = bound(request.write_concern_ms());
            options.transaction_timeout = bound(request.transaction_ms());
            options.pool_wait_timeout = bound(request.pool_wait_ms());
            store.emplace(PlayerDataConfig{request.uri(), request.database(), options}, deadline);
            if (Clock::now() >= deadline) unavailable();
            execute(*store, request, reply);
            reply.set_ok(true);
        } catch (...) {
            reply.set_ok(false);
        }
        send_frame(worker_fd, reply.SerializeAsString(), deadline);
        std::_Exit(0);
    } catch (...) { return 2; }
}
}
