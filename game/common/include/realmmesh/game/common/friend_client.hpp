#pragma once

#include "realmmesh/game/common/friend_rpc.hpp"

#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>

namespace realm::cluster {
class IServiceRegistry;
class ServiceResolver;
}

namespace realm::game::common {

struct FriendClientOptions {
    std::string ca_file;
    std::string certificate_chain_file;
    std::string private_key_file;
    std::map<std::string, std::string> server_identities;
    std::size_t max_in_flight{16};
};

enum class FriendCallState {
    Replied,
    NoInstance,
    IdentityRejected,
    Unavailable,
    Busy,
    TimedOut,
    Stopped
};

struct FriendCallResult {
    friend_wire::FriendReply reply;
    std::string instance_id;
    std::size_t attempts{};
    FriendCallState state{FriendCallState::NoInstance};
    bool outcome_unknown{false};
};

class FriendClient final {
public:
    FriendClient(
        cluster::IServiceRegistry& registry, FriendClientOptions options);
    ~FriendClient();
    void stop();

    [[nodiscard]] FriendCallResult call(
        const friend_wire::FriendRequest& request,
        std::chrono::steady_clock::time_point deadline);

private:
    [[nodiscard]] FriendCallResult try_instances(
        const friend_wire::FriendRequest& request,
        std::chrono::steady_clock::time_point deadline,
        std::size_t sequence);

    FriendClientOptions options_;
    std::unique_ptr<cluster::ServiceResolver> resolver_;
    std::mutex mutex_;
    std::condition_variable drained_;
    std::stop_source stopping_;
    std::size_t active_{};
    std::size_t next_{};
};

}
