#include "realmmesh/game/realm/realm_frame.hpp"

#include "realmmesh/cluster/budget_publisher.hpp"
#include "realmmesh/edge/edge_runtime.hpp"
#include "realmmesh/game/realm/realm_sessions.hpp"
#include "realmmesh/observability/logger.hpp"
#include "realmmesh/observability/metrics_registry.hpp"

#include <cstdint>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <string_view>

namespace realm::game::realm {
namespace {

[[nodiscard]] common::SessionTicketKey load_ticket_key() {
    const char* value = std::getenv("REALMMESH_SESSION_TICKET_KEY");
    if (value == nullptr) {
        throw std::runtime_error("REALMMESH_SESSION_TICKET_KEY is not set");
    }
    return common::parse_ticket_key_hex(value);
}

void reject_enter_realm(
    edge::EdgeRuntime& runtime,
    edge::EdgeConnectionId session_id,
    bool established,
    std::uint64_t request_id,
    int code,
    std::string_view message) {
    common::EdgeError error;
    error.set_code(static_cast<std::uint32_t>(code));
    error.set_message(std::string{message});
    const auto response = common::encode(error, request_id);
    if (established) {
        static_cast<void>(runtime.try_send(session_id, response));
        static_cast<void>(runtime.try_close(session_id));
    } else {
        static_cast<void>(runtime.try_decline(session_id, response));
    }
}

void log_claim_mismatch(
    observability::Logger& logger,
    edge::EdgeConnectionId session_id,
    const common::SessionTicketClaims& claims) {
    static_cast<void>(logger.warn(
        "realm_enter_claim_mismatch",
        "enter realm claims do not match this realm",
        {observability::field(
             "session_id",
             session_id.value,
             observability::DataClass::Internal),
         observability::field(
             "account_id",
             claims.account_id,
             observability::DataClass::Pseudonymous),
         observability::field("realm_id", claims.realm_id)}));
}

}

RealmFrame::RealmFrame(
    std::size_t max_events_per_frame,
    std::uint64_t conn_capacity,
    RealmSessions& sessions,
    observability::MetricsRegistry* metrics)
    : max_events_per_frame_(max_events_per_frame),
      tickets_(load_ticket_key()),
      sessions_(&sessions),
      metrics_(metrics),
      conn_capacity_(conn_capacity) {}

RealmFrame::~RealmFrame() = default;

bool RealmFrame::absorb_lifecycle(const edge::EdgeEvent& event) {
    switch (event.kind) {
    case edge::EdgeEventKind::ConnectionOpened:
        ++conn_active_;
        return false;
    case edge::EdgeEventKind::ConnectionClosed:
        if (conn_active_ > 0) {
            --conn_active_;
        }
        authenticated_.erase(event.connection_id);
        sessions_->closed(event.connection_id);
        return false;
    default:
        return event.kind == edge::EdgeEventKind::MessageReceived;
    }
}

void RealmFrame::started(
    observability::Logger& logger,
    const edge::EdgeRuntime& runtime) const {
    static_cast<void>(logger.info(
        "service_started",
        "realm service started",
        {observability::field("listen_address", "0.0.0.0"),
         observability::field("listen_port", runtime.local_port())}));
}

void RealmFrame::stopped(observability::Logger& logger) const {
    static_cast<void>(
        logger.info("service_stopped", "realm service stopped"));
}

void RealmFrame::tick(
    observability::Logger& logger,
    edge::EdgeRuntime& runtime,
    cluster::InstanceBudgetReporter* budget_reporter) {
    for (auto& event : runtime.drain_events(max_events_per_frame_)) {
        if (!absorb_lifecycle(event)) {
            continue;
        }

        if (const auto request = common::decode_enter_realm(event.payload);
            request.has_value()) {
            handle_enter_realm(logger, runtime, event, *request);
            continue;
        }

        const auto request_id =
            common::edge_request_id(event.payload).value_or(0);
        const auto session = event.connection_id;
        if (!event.established) {
            common::EdgeError error;
            error.set_code(common::edge_error_not_authenticated);
            error.set_message("enter realm before any other message");
            static_cast<void>(runtime.try_decline(
                session, common::encode(error, request_id)));
            continue;
        }
        const bool authenticated = authenticated_.contains(session);
        if (authenticated && !sessions_->contains(session)) {
            continue;
        }
        if (authenticated &&
            common::decode_heartbeat_request(event.payload).has_value()) {
            ++heartbeats_;
            common::HeartbeatResponse heartbeat;
            static_cast<void>(runtime.try_send(
                session, common::encode(heartbeat, request_id)));
            continue;
        }
        if (authenticated && sessions_->handle(session, event.payload)) {
            continue;
        }
        common::EdgeError error;
        error.set_code(common::edge_error_not_authenticated);
        error.set_message("unsupported message");
        static_cast<void>(
            runtime.try_send(session, common::encode(error, request_id)));
        if (!authenticated) {
            static_cast<void>(runtime.try_close(session));
        }
    }
    sessions_->complete(max_events_per_frame_);
    if (metrics_ != nullptr) {
        metrics_->counter_set("realm_entries_total", static_cast<double>(entries_));
        metrics_->counter_set("realm_heartbeats_total", static_cast<double>(heartbeats_));
        metrics_->gauge_set("realm_sessions_active", static_cast<double>(sessions_->online()));
    }
    if (budget_reporter != nullptr) {
        const auto conn_free =
            conn_capacity_ > conn_active_ ? conn_capacity_ - conn_active_ : 0;
        static_cast<void>(budget_reporter->publish(
            cluster::InstanceBudgetSnapshot{conn_free, 0, false}));
    }
}

void RealmFrame::handle_enter_realm(
    observability::Logger& logger,
    edge::EdgeRuntime& runtime,
    const edge::EdgeEvent& event,
    const common::EnterRealm& request) {
    const auto request_id = common::edge_request_id(event.payload).value_or(0);
    if (authenticated_.contains(event.connection_id)) {
        reject_enter_realm(
            runtime,
            event.connection_id,
            event.established,
            request_id,
            common::edge_error_invalid_enter_realm_ticket,
            "invalid enter realm ticket");
        return;
    }
    const auto redeemed = tickets_.redeem(
        common::protobuf_bytes(request.enter_realm_ticket()),
        common::TicketPurpose::EnterRealm);
    const bool ticket_valid =
        redeemed.status == common::RedeemStatus::Accepted;
    if (!ticket_valid || redeemed.claims.realm_id != RealmSessions::realm_id) {
        reject_enter_realm(
            runtime,
            event.connection_id,
            event.established,
            request_id,
            common::edge_error_invalid_enter_realm_ticket,
            "invalid enter realm ticket");
        if (ticket_valid) {
            log_claim_mismatch(logger, event.connection_id, redeemed.claims);
        } else {
            static_cast<void>(logger.warn(
                "realm_enter_rejected",
                "enter realm ticket rejected",
                {observability::field(
                     "session_id",
                     event.connection_id.value,
                     observability::DataClass::Internal),
                 observability::field(
                     "redeem_status", static_cast<int>(redeemed.status))}));
        }
        return;
    }

    authenticated_[event.connection_id] = redeemed.claims;
    common::EnterRealmAccepted accepted;
    accepted.set_account_id(redeemed.claims.account_id);
    const auto response = common::encode(accepted, request_id);
    if (event.established) {
        static_cast<void>(runtime.try_send(event.connection_id, response));
    } else {
        static_cast<void>(runtime.try_accept(event.connection_id, response));
    }
    sessions_->enter(event.connection_id, redeemed.claims.account_id);
    ++entries_;
    static_cast<void>(logger.info(
        "player_session_established",
        "realm accepted direct entry",
        {observability::field(
            "account_id",
            redeemed.claims.account_id,
            observability::DataClass::Pseudonymous)},
        observability::EventContext{.request_id = request_id}));
}

}
