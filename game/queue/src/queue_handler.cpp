#include "realmmesh/game/queue/queue_handler.hpp"

#include "realmmesh/game/common/json.hpp"
#include "realmmesh/observability/metrics_registry.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace realm::game::queue {
namespace {

using common::JsonObject;
using common::JsonValue;

[[nodiscard]] network::Http1Response json_response(
    int status, const JsonObject& payload) {
    network::Http1Response response;
    response.status = status;
    response.headers.emplace_back("Content-Type", "application/json");
    response.body = common::JsonCodec::encode(payload);
    return response;
}

[[nodiscard]] network::Http1Response error_response(
    int status, int code, std::string_view message) {
    return json_response(
        status,
        {{"code", static_cast<std::int64_t>(code)},
         {"message", JsonValue(std::string(message))}});
}

[[nodiscard]] network::Http1Response plain_response(
    int status, std::string_view body) {
    network::Http1Response response;
    response.status = status;
    response.headers.emplace_back("Content-Type", "text/plain");
    response.body = std::string(body);
    return response;
}

[[nodiscard]] std::string_view request_path(std::string_view target) {
    const std::size_t query = target.find('?');
    return query == std::string_view::npos ? target : target.substr(0, query);
}

[[nodiscard]] std::optional<std::string_view> bearer_token(
    const network::Http1Request& request) {
    const std::string* authorization = request.header("Authorization");
    if (authorization == nullptr) return std::nullopt;
    static constexpr std::string_view scheme = "Bearer ";
    const std::string_view value{*authorization};
    if (!value.starts_with(scheme)) {
        return std::nullopt;
    }
    const auto credential = value.substr(scheme.size());
    return credential.empty() ? std::nullopt
                              : std::optional<std::string_view>{credential};
}

[[nodiscard]] network::Http1Response admitted_response(
    std::string_view grant_token,
    std::uint64_t number,
    std::uint64_t expires_in_seconds) {
    const std::string grant = common::JsonCodec::encode(
        {{"admission_grant", JsonValue(std::string(grant_token))},
         {"number", static_cast<std::int64_t>(number)},
         {"expires_in", static_cast<std::int64_t>(expires_in_seconds)}});
    network::Http1Response response = json_response(
        200,
        {{"status", std::string{"admitted"}},
         {"position", std::int64_t{0}},
         {"estimated_wait_seconds", std::int64_t{0}}});
    response.body.insert(1, "\"admit_grant\":" + grant + ",");
    return response;
}

}

QueueHandler::QueueHandler(
    QueueTicketing& ticketing,
    const common::IdentityTokenCodec& identity_codec,
    Clock clock,
    std::string_view identity_issuer,
    observability::MetricsRegistry* metrics)
    : ticketing_(&ticketing),
      identity_codec_(&identity_codec),
      clock_(std::move(clock)),
      identity_issuer_(identity_issuer),
      metrics_(metrics) {}

network::Http1Response QueueHandler::handle(
    const network::Http1Request& request) const {
    auto result = prepare(request);
    if (auto* response = std::get_if<network::Http1Response>(&result)) {
        return std::move(*response);
    }
    const auto& identity = std::get<common::IdentityClaims>(result);
    const auto now = clock_();
    if (now >= identity.expires_at) return invalid_identity();
    return issue_response(ticketing_->issue(identity, now));
}

network::Http1Response QueueHandler::issue_response(
    const IssuedQueueTicket& issued) {
    if (issued.status == QueueIssueStatus::Unavailable) {
        auto response = error_response(
            503,
            error_issuance_unavailable,
            "queue issuance temporarily unavailable");
        response.headers.emplace_back("Retry-After", "1");
        return response;
    }
    return json_response(
        202,
        {{"queue_number_token", JsonValue(issued.queue_number_token)},
         {"number", static_cast<std::int64_t>(issued.number)},
         {"estimated_wait_seconds",
          static_cast<std::int64_t>(issued.estimated_wait_seconds)}});
}

network::Http1Response QueueHandler::invalid_identity() {
    return error_response(401, error_invalid_credentials, "invalid credentials");
}

QueueHandler::Prepared QueueHandler::prepare(
    const network::Http1Request& request) const {
    const std::string_view path = request_path(request.target);

    if (path == "/v1/queue/tickets") {
        if (request.method != "POST") {
            return error_response(
                405, error_invalid_request, "method not allowed");
        }
        const auto now = clock_();
        const auto credential = bearer_token(request);
        if (!credential.has_value()) {
            return error_response(
                401, error_invalid_credentials, "missing bearer credential");
        }
        auto identity = identity_codec_->validate(
            *credential, identity_issuer_, now);
        if (!identity || now >= identity->expires_at) {
            return invalid_identity();
        }
        return std::move(*identity);
    }

    if (path == "/v1/queue/progress") {
        if (request.method != "GET") {
            return error_response(
                405, error_invalid_request, "method not allowed");
        }
        if (metrics_ != nullptr) {
            metrics_->counter_add("progress_requests_total");
        }
        const auto now = clock_();
        const auto progress = ticketing_->progress(now);
        network::Http1Response response = json_response(
            200,
            {{"released_number", static_cast<std::int64_t>(progress.released_number)},
             {"admit_rate", static_cast<std::int64_t>(progress.admit_rate)},
             {"server_time",
              std::chrono::duration_cast<std::chrono::seconds>(
                  now.time_since_epoch())
                  .count()}});
        response.headers.emplace_back("Cache-Control", "public, max-age=1");
        return response;
    }

    if (path == "/v1/queue/tickets/me") {
        if (request.method != "GET") {
            return error_response(
                405, error_invalid_request, "method not allowed");
        }
        const auto now = clock_();
        const auto credential = bearer_token(request);
        if (!credential.has_value()) {
            return error_response(
                401, error_invalid_number, "missing bearer number");
        }
        const auto result = ticketing_->query(*credential, now);
        if (result.status == QueueTicketQueryStatus::InvalidQueueNumber) {
            return error_response(
                401, error_invalid_number, "invalid or expired queue number");
        }
        if (result.status == QueueTicketQueryStatus::ReleaseExpired) {
            return error_response(
                401, error_invalid_number, "queue release window expired");
        }
        if (result.status == QueueTicketQueryStatus::Admitted) {
            return admitted_response(
                *result.admission_grant,
                result.number,
                result.admission_grant_expires_in_seconds);
        }
        return json_response(
            200,
            {{"status", std::string{"queued"}},
             {"position", static_cast<std::int64_t>(result.position)},
             {"estimated_wait_seconds", static_cast<std::int64_t>(
                  result.estimated_wait_seconds)}});
    }

    if (path == "/healthz") {
        if (request.method != "GET") {
            return error_response(
                405, error_invalid_request, "method not allowed");
        }
        return plain_response(200, "ok");
    }

    return error_response(404, error_invalid_request, "not found");
}

}
