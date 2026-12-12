#pragma once

#include "realmmesh/game/client/login_chain.hpp"
#include "realmmesh/game/client/wire_login_transport.hpp"
#include "realmmesh/loadgen/stats.hpp"

#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace realm::loadgen {

namespace client = ::realm::game::client;

enum class LoadgenLoginTarget {
    Verify,
    Tickets,
    Poll,
    Gateway,
    GatewaySoak,
    Full,
};

[[nodiscard]] std::optional<LoadgenLoginTarget> parse_loadgen_login_target(
    std::string_view text);

enum class LoadgenPollingProfile {
    ClientRealistic,
    Pressure,
};

struct LoadgenEndpoints final {
    ServiceAddress login_verify;
    ServiceAddress queue;
    ServiceAddress gateway;
};

struct LoadgenLoginOptions final {
    LoadgenLoginTarget target{LoadgenLoginTarget::GatewaySoak};
    LoadgenPollingProfile polling{LoadgenPollingProfile::Pressure};
    LoadgenEndpoints endpoints;
    std::string account;
    std::string credential;
    std::chrono::milliseconds poll_interval{100};
    client::TimePoint deadline{client::TimePoint::max()};
    std::optional<client::TimePoint> hold_until;
};

enum class LoginRunConfigError {
    MissingSoakHorizon,
    UnexpectedSoakHorizon,
    SoakHorizonInPast,
    NonPositivePollInterval,
    MissingGatewayEndpoint,
};

struct AdaptedLoginRun final {
    client::LoginRun run;
    client::LoginChainConfig chain;
    client::WireEndpoints wire;
    client::WireTransportOptions transport;
};

using LoginRunAdaptation =
    std::variant<AdaptedLoginRun, LoginRunConfigError>;

[[nodiscard]] LoginRunAdaptation adapt_login_run(
    const LoadgenLoginOptions& options);

}
