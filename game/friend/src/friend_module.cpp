#include "realmmesh/game/friend/friend_module.hpp"
#include <algorithm>
#include <sol/sol.hpp>
#include "friend_store.hpp"
#include "realmmesh/concurrency/bounded_work_pool.hpp"
#include "realmmesh/edge/edge_runtime.hpp"
#include "realmmesh/game/common/player_data_config_lua.hpp"
#include "realmmesh/game/friend/friend_config.hpp"
#include "realmmesh/observability/metrics_registry.hpp"
#include "realmmesh/service_host/edge_service_module.hpp"
#include "realmmesh/service_host/layered_config_lua.hpp"

namespace realm::game::friends {
namespace {
namespace wire = common::friend_wire;
struct Response {
    std::uint64_t correlation;
    wire::FriendReply reply;
    bool established;
};
class FriendModule final : public service_host::EdgeServiceModule {
public:
    explicit FriendModule(const service_host::ServiceModuleContext& context)
        : EdgeServiceModule(context),
          settings_(load_friend_config(context.config)),
          metrics_(context.metrics),
          store_(common::parse_player_data_config(
              service_host::lua_root(context.config))) {
        metrics_.counter_set("friend_requests_total", 0);
        metrics_.counter_set("friend_ingress_rejected_total", 0);
    }

    void tick(const service_host::ServiceTickContext&) override {
        std::size_t submitted_this_round = 0;
        for (auto& event : runtime().drain_events(256)) {
            if (event.kind != edge::EdgeEventKind::MessageReceived) continue;
            auto decoded = common::decode_friend_request(event.payload);
            if (!decoded) {
                reject(event.connection_id);
                continue;
            }
            metrics_.counter_add("friend_requests_total");
            auto& [correlation, request] = *decoded;
            const auto scope =
                settings_.realm_ids.find(event.verified_client_identity);
            if (scope == settings_.realm_ids.end() ||
                scope->second != request.actor().realm_id()) {
                send(
                    event.connection_id,
                    {correlation,
                     common::friend_result(wire::FORBIDDEN),
                     event.established});
                continue;
            }
            if (submitted_this_round >= settings_.requests_per_round) {
                send(event.connection_id,
                     {correlation, common::friend_result(wire::BUSY), event.established});
                continue;
            }
            const auto latest_deadline =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch() +
                    common::friend_call_timeout)
                    .count();
            request.set_deadline_ms(
                std::min(request.deadline_ms(), latest_deadline));
            const auto submitted = workers_.try_submit(
                event.connection_id.value,
                [this,
                 correlation,
                 request = std::move(request),
                 established = event.established] {
                    return Response{
                        correlation, store_.handle(request, settings_), established};
                });
            if (submitted == concurrency::WorkSubmitResult::Submitted)
                ++submitted_this_round;
            else
                send(
                    event.connection_id,
                    {correlation,
                     common::friend_result(wire::BUSY),
                     event.established});
        }
        for (auto& completion : workers_.drain(64))
            send({completion.id}, completion.result);
    }

private:
    void reject(edge::EdgeConnectionId id) {
        metrics_.counter_add("friend_ingress_rejected_total");
        static_cast<void>(runtime().try_close(id));
    }

    void send(edge::EdgeConnectionId id, const Response& response) {
        const auto bytes =
            common::encode_friend_reply(response.reply, response.correlation);
        const auto result = response.established
                                ? runtime().try_send(id, bytes)
                                : runtime().try_accept(id, bytes);
        if (result != edge::QueueResult::Queued) reject(id);
    }
    const FriendConfig settings_;
    observability::MetricsRegistry& metrics_;
    FriendStore store_;
    concurrency::BoundedWorkPool<Response> workers_{4, 64};
};
}

std::unique_ptr<service_host::ServiceModule> make_friend_module(
    const service_host::ServiceModuleContext& context) {
    return std::make_unique<FriendModule>(context);
}
}
