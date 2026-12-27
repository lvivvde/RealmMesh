#include "realmmesh/loadgen/loadgen.hpp"

#include <nlohmann/json.hpp>

#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace {

using realm::loadgen::LoadgenConfig;
using realm::loadgen::LoadgenLoginTarget;
using realm::loadgen::LoadgenPollingProfile;
using realm::loadgen::LoadgenReport;
using realm::loadgen::PhaseCounters;
using realm::loadgen::Profile;
using realm::loadgen::ServiceAddress;

[[nodiscard]] bool valid_public_id(std::string_view value, std::size_t limit) {
    constexpr std::string_view allowed =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-";
    return !value.empty() && value.size() <= limit &&
        value.find_first_not_of(allowed) == std::string_view::npos;
}

[[nodiscard]] nlohmann::json phase_json(const PhaseCounters& phase) {
    const auto latency = phase.latency.summary();
    auto kinds = nlohmann::json::object();
    for (const auto& [kind, count] : phase.by_kind) {
        kinds[realm::loadgen::failure_kind_name(kind)] = count;
    }
    return {{"attempts", phase.attempts},
            {"failures", phase.failures},
            {"p50_ms", latency.p50_ms},
            {"p99_ms", latency.p99_ms},
            {"max_ms", latency.max_ms},
            {"by_kind", std::move(kinds)}};
}

[[nodiscard]] std::string shard_json(
    const LoadgenConfig& config, const LoadgenReport& report,
    std::string_view run_id, std::uint64_t shard_id) {
    const bool client = config.polling == LoadgenPollingProfile::ClientRealistic;
    const nlohmann::json shard{
        {"schema_version", 1},
        {"run_id", run_id},
        {"shard_id", shard_id},
        {"phase", "full"},
        {"polling", client ? "client" : "pressure"},
        {"account_prefix", config.account_prefix},
        {"account_start", *config.account_start},
        {"robots", report.robots},
        {"concurrency", config.concurrency},
        {"ramp_seconds", config.ramp_seconds},
        {"duration_seconds", config.duration_seconds},
        {"realm_hold_ms", config.realm_hold.count()},
        {"heartbeat_interval_ms", config.heartbeat_interval.count()},
        {"completed", report.completed},
        {"failed", report.robots - report.completed - report.skipped},
        {"skipped", report.skipped},
        {"realm_entered", report.realm_entered},
        {"unexpected_disconnects", report.unexpected_disconnects},
        {"peak_realm_sessions", report.peak_realm_sessions},
        {"last_realm_entry_ms", report.last_realm_entry_ms},
        {"phases", {{"verify", phase_json(report.verify)},
                    {"tickets", phase_json(report.tickets)},
                    {"poll", phase_json(report.poll)},
                    {"attach", phase_json(report.attach)},
                    {"handoff", phase_json(report.handoff)},
                    {"realm", phase_json(report.realm)},
                    {"heartbeat", phase_json(report.heartbeat)}}}};
    return shard.dump();
}

void print_usage() {
    std::cout <<
        "realm_mesh_loadgen — RealmMesh 全链路机器人负载发生器\n"
        "\n"
        "用法: realm_mesh_loadgen --phase <p> [选项]\n"
        "\n"
        "  --phase verify|tickets|poll|gateway|gateway_soak|full|all\n"
        "                                    登录链路停止点\n"
        "      verify   登录验证一次\n"
        "      tickets  验证 + 取号\n"
        "      poll     验证 + 取号 + progress 轮询到放行兑换\n"
        "      gateway  单趟链路到 handed-off(1303)\n"
        "      gateway_soak  handed-off 后保持连接到 --duration\n"
        "                    (soak 水位；all 是兼容别名)\n"
        "      full     继续直连 Realm 并完成 EnterRealm\n"
        "  --robots N            机器人数(默认 1)\n"
        "  --ramp-seconds F      爬坡时长,按序错峰(默认 0)\n"
        "  --duration F          登录截止,秒(默认 10),不含额外保持时间\n"
        "  --concurrency N       登录并发上限(默认 32),不含已保持的会话\n"
        "  --polling client|pressure   分档轮询或定间隔轮询(默认 pressure)\n"
        "  --poll-interval-ms N  pressure 的 progress 轮询间隔(默认 100)\n"
        "  --realm-hold-ms N     full 等本分片登录结束再保持 N 毫秒(默认 0)\n"
        "  --heartbeat-interval-ms N  保持期间心跳间隔(默认 10000)\n"
        "  --report-json         full 分片报告,须指定 --account-start、\n"
        "                        --run-id ID 和 --shard-id N\n"
        "  --login-verify H:P    健全服地址\n"
        "  --queue H:P           排队服地址\n"
        "  --gateway H:P         网关地址\n"
        "  --metrics-endpoint H:P  结束后抓取 /metrics 进报告\n"
        "  --accounts N          账号数(机器人按 i%N 取号命名)\n"
        "  --account-start N     分片起始后缀,连续使用 robots 个账号,禁止复用\n"
        "  --account-prefix S    账号名前缀(默认 robot)\n"
        "  --credential-env NAME 从环境变量读取凭据\n"
        "  --credential S        本地测试凭据,与 --credential-env 互斥\n"
        "  --profile soak|m2     内置档:soak=10万机器人/30 分钟,\n"
        "                        m2=10万机器人/60s(显式参数覆盖)\n"
        "\n"
        "soak/m2 全量档建议专用大内存机器执行;CI 只跑缩减档。\n";
}

template <typename Integer>
[[nodiscard]] std::optional<Integer> parse_integer(std::string_view text) {
    Integer value{};
    const auto result = std::from_chars(
        text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
}

[[nodiscard]] std::optional<double> parse_double(std::string_view text) {
    const std::string buffer{text};
    char* end = nullptr;
    const double value = std::strtod(buffer.c_str(), &end);
    if (buffer.empty() || end != buffer.c_str() + buffer.size() ||
        !std::isfinite(value) || value < 0) {
        return std::nullopt;
    }
    return value;
}

[[nodiscard]] std::optional<ServiceAddress> parse_address(
    std::string_view text) {
    const auto colon = text.rfind(':');
    if (colon == std::string_view::npos || colon == 0 ||
        colon + 1 == text.size()) {
        return std::nullopt;
    }
    const auto port = parse_integer<std::uint64_t>(text.substr(colon + 1));
    if (!port.has_value() || *port == 0 || *port > 65535) {
        return std::nullopt;
    }
    ServiceAddress address;
    address.host = std::string{text.substr(0, colon)};
    address.port = static_cast<std::uint16_t>(*port);
    return address;
}

}

int main(int argc, char** argv) {
    using realm::loadgen::parse_loadgen_login_target;

    LoadgenConfig config;
    bool report_json = false;
    bool credential_given = false;
    std::optional<std::string_view> run_id;
    std::optional<std::uint64_t> shard_id;
    bool phase_given = false;
    bool robots_given = false;
    bool ramp_given = false;
    bool duration_given = false;
    bool login_verify_given = false;
    bool queue_given = false;
    bool gateway_given = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view argument{argv[i]};
        const auto value_of = [&]() -> std::optional<std::string_view> {
            if (i + 1 >= argc) return std::nullopt;
            return std::string_view{argv[++i]};
        };

        if (argument == "--phase") {
            const auto value = value_of();
            const auto target = value.has_value()
                ? parse_loadgen_login_target(*value)
                : std::nullopt;
            if (!target.has_value()) {
                std::cerr << "invalid --phase\n";
                return 2;
            }
            config.target = *target;
            phase_given = true;
        } else if (argument == "--profile") {
            const auto value = value_of();
            if (!value.has_value()) {
                std::cerr << "missing --profile value\n";
                return 2;
            }
            if (*value == "soak") {
                config.profile = Profile::Soak;
            } else if (*value == "m2") {
                config.profile = Profile::M2;
            } else {
                std::cerr << "invalid --profile (soak|m2)\n";
                return 2;
            }
        } else if (argument == "--robots") {
            const auto value = value_of();
            const auto robots =
                value.has_value() ? parse_integer<std::uint64_t>(*value)
                                  : std::nullopt;
            if (!robots.has_value()) {
                std::cerr << "invalid --robots\n";
                return 2;
            }
            config.robots = *robots;
            robots_given = true;
        } else if (argument == "--ramp-seconds") {
            const auto value = value_of();
            const auto seconds =
                value.has_value() ? parse_double(*value) : std::nullopt;
            if (!seconds.has_value()) {
                std::cerr << "invalid --ramp-seconds\n";
                return 2;
            }
            config.ramp_seconds = *seconds;
            ramp_given = true;
        } else if (argument == "--duration" ||
                   argument == "--duration-seconds") {
            const auto value = value_of();
            const auto seconds =
                value.has_value() ? parse_double(*value) : std::nullopt;
            if (!seconds.has_value()) {
                std::cerr << "invalid --duration\n";
                return 2;
            }
            config.duration_seconds = *seconds;
            duration_given = true;
        } else if (argument == "--concurrency") {
            const auto value = value_of();
            const auto concurrency =
                value.has_value() ? parse_integer<std::uint64_t>(*value)
                                  : std::nullopt;
            if (!concurrency.has_value() || *concurrency == 0) {
                std::cerr << "invalid --concurrency\n";
                return 2;
            }
            config.concurrency = *concurrency;
        } else if (argument == "--polling") {
            const auto value = value_of();
            if (value == "client") {
                config.polling = LoadgenPollingProfile::ClientRealistic;
            } else if (value == "pressure") {
                config.polling = LoadgenPollingProfile::Pressure;
            } else {
                std::cerr << "invalid --polling (client|pressure)\n";
                return 2;
            }
        } else if (argument == "--realm-hold-ms" ||
                   argument == "--heartbeat-interval-ms") {
            const auto value = value_of();
            const auto milliseconds =
                value ? parse_integer<std::int64_t>(*value) : std::nullopt;
            if (!milliseconds) {
                std::cerr << "invalid " << argument << "\n";
                return 2;
            }
            const auto interval = std::chrono::milliseconds{*milliseconds};
            if (argument == "--realm-hold-ms") {
                config.realm_hold = interval;
            } else {
                config.heartbeat_interval = interval;
            }
        } else if (argument == "--report-json") {
            report_json = true;
        } else if (argument == "--run-id") {
            run_id = value_of();
            if (!run_id || !valid_public_id(*run_id, 64)) {
                std::cerr << "invalid --run-id\n";
                return 2;
            }
        } else if (argument == "--shard-id") {
            const auto value = value_of();
            shard_id = value ? parse_integer<std::uint64_t>(*value) : std::nullopt;
            if (!shard_id) {
                std::cerr << "invalid --shard-id\n";
                return 2;
            }
        } else if (argument == "--poll-interval-ms") {
            const auto value = value_of();
            const auto milliseconds =
                value.has_value() ? parse_integer<std::int64_t>(*value)
                                  : std::nullopt;
            if (!milliseconds.has_value() || *milliseconds <= 0) {
                std::cerr << "invalid --poll-interval-ms\n";
                return 2;
            }
            config.poll_interval = std::chrono::milliseconds{*milliseconds};
        } else if (argument == "--login-verify") {
            const auto value = value_of();
            const auto address =
                value.has_value() ? parse_address(*value) : std::nullopt;
            if (!address.has_value()) {
                std::cerr << "invalid --login-verify (H:P)\n";
                return 2;
            }
            config.endpoints.login_verify = *address;
            login_verify_given = true;
        } else if (argument == "--queue") {
            const auto value = value_of();
            const auto address =
                value.has_value() ? parse_address(*value) : std::nullopt;
            if (!address.has_value()) {
                std::cerr << "invalid --queue (H:P)\n";
                return 2;
            }
            config.endpoints.queue = *address;
            queue_given = true;
        } else if (argument == "--gateway") {
            const auto value = value_of();
            const auto address =
                value.has_value() ? parse_address(*value) : std::nullopt;
            if (!address.has_value()) {
                std::cerr << "invalid --gateway (H:P)\n";
                return 2;
            }
            config.endpoints.gateway = *address;
            gateway_given = true;
        } else if (argument == "--metrics-endpoint") {
            const auto value = value_of();
            const auto address =
                value.has_value() ? parse_address(*value) : std::nullopt;
            if (!address.has_value()) {
                std::cerr << "invalid --metrics-endpoint (H:P)\n";
                return 2;
            }
            config.metrics_endpoint = *address;
        } else if (argument == "--accounts") {
            const auto value = value_of();
            const auto accounts =
                value.has_value() ? parse_integer<std::uint64_t>(*value)
                                  : std::nullopt;
            if (!accounts.has_value()) {
                std::cerr << "invalid --accounts\n";
                return 2;
            }
            config.accounts = *accounts;
        } else if (argument == "--account-start") {
            const auto value = value_of();
            config.account_start = value ? parse_integer<std::uint64_t>(*value)
                                         : std::nullopt;
            if (!config.account_start) {
                std::cerr << "invalid --account-start\n";
                return 2;
            }
        } else if (argument == "--account-prefix") {
            const auto value = value_of();
            if (!value.has_value()) {
                std::cerr << "missing --account-prefix value\n";
                return 2;
            }
            config.account_prefix = std::string{*value};
        } else if (argument == "--credential" || argument == "--credential-env") {
            const auto value = value_of();
            if (credential_given || !value || value->empty()) {
                std::cerr << "missing or duplicate loadgen credential\n";
                return 2;
            }
            credential_given = true;
            if (argument == "--credential-env") {
                const auto* secret = std::getenv(std::string{*value}.c_str());
                if (secret == nullptr || *secret == '\0') {
                    std::cerr << "missing loadgen credential in environment\n";
                    return 2;
                }
                config.credential = secret;
            } else {
                config.credential = *value;
            }
        } else if (argument == "--help") {
            print_usage();
            return 0;
        } else {
            std::cerr << "unknown argument (see --help)\n";
            return 2;
        }
    }

    if (config.profile == Profile::Soak) {
        if (!robots_given) config.robots = 100000;
        if (!ramp_given) config.ramp_seconds = 300;
        if (!duration_given) config.duration_seconds = 1800;
        if (!phase_given) {
            config.target = LoadgenLoginTarget::GatewaySoak;
        }
    } else if (config.profile == Profile::M2) {
        if (!robots_given) config.robots = 100000;
        if (!ramp_given) config.ramp_seconds = 30;
        if (!duration_given) config.duration_seconds = 60;
        if (!phase_given) config.target = LoadgenLoginTarget::Gateway;
    }

    if (!phase_given) {
        std::cerr << "--phase is required\n";
        return 2;
    }
    if (!login_verify_given) {
        std::cerr << "--login-verify is required\n";
        return 2;
    }
    if (config.target != LoadgenLoginTarget::Verify && !queue_given) {
        std::cerr << "--queue is required\n";
        return 2;
    }
    if ((config.target == LoadgenLoginTarget::Gateway ||
         config.target == LoadgenLoginTarget::GatewaySoak ||
         config.target == LoadgenLoginTarget::Full) &&
        !gateway_given) {
        std::cerr << "--gateway is required\n";
        return 2;
    }
    if (config.robots == 0) {
        std::cerr << "--robots must be positive\n";
        return 2;
    }

    if (report_json &&
        (config.target != LoadgenLoginTarget::Full || !config.account_start ||
         !run_id || !shard_id)) {
        std::cerr << "--report-json requires --phase full, --account-start, "
                     "--run-id and --shard-id\n";
        return 2;
    }
    if (report_json && !valid_public_id(config.account_prefix, 32)) {
        std::cerr << "invalid --account-prefix for shard report\n";
        return 2;
    }
    if (!report_json && (run_id || shard_id)) {
        std::cerr << "--run-id and --shard-id require --report-json\n";
        return 2;
    }
    try {
        const auto report = realm::loadgen::run_loadgen(config);
        if (report_json) {
            std::cout << shard_json(config, report, *run_id, *shard_id) << '\n';
        } else {
            std::cout << report.render();
        }
        return report.completed == report.robots ? 0 : 1;
    } catch (const std::invalid_argument& error) {
        std::cerr << error.what() << '\n';
        return 2;
    } catch (...) {
        std::cerr << "loadgen could not complete the run\n";
        return 1;
    }
}
