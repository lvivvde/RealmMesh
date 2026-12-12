#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <fstream>
#include <iostream>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace realm::service_host {
namespace {

#ifndef REALMMESH_SOURCE_DIR
#error "REALMMESH_SOURCE_DIR must be defined"
#endif

[[nodiscard]] std::string read_file(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        ADD_FAILURE() << "cannot open " << path;
        return {};
    }
    return std::string{std::istreambuf_iterator<char>(stream),
                       std::istreambuf_iterator<char>()};
}

[[nodiscard]] std::vector<std::string> extract_exprs(
    const std::string& text) {
    std::vector<std::string> exprs;
    std::istringstream stream{text};
    std::string line;
    std::size_t expr_indent = 0;
    bool in_block = false;
    while (std::getline(stream, line)) {
        const auto first = line.find_first_not_of(' ');
        if (first == std::string::npos) {
            continue;
        }
        if (in_block) {
            if (first > expr_indent) {
                exprs.back() += " " + line.substr(first);
                continue;
            }
            in_block = false;
        }
        std::size_t key_at = std::string::npos;
        std::size_t probe = first;
        if (line.compare(probe, 2, "- ") == 0) {
            probe += 2;
        }
        if (line.compare(probe, 5, "expr:") == 0) {
            key_at = probe;
        }
        if (key_at == std::string::npos) {
            continue;
        }
        expr_indent = key_at;
        const auto value = line.substr(key_at + 5);
        const auto trimmed = value.substr(value.find_first_not_of(" "));
        if (trimmed == ">-" || trimmed == ">" || trimmed == "|") {
            in_block = true;
            exprs.emplace_back();
        } else if (!trimmed.empty()) {
            exprs.push_back(trimmed);
        }
    }
    return exprs;
}

constexpr std::string_view kNonMetrics[] = {
    "abs",        "absent",       "absent_over_time", "avg",
    "avg_over_time", "bool",      "bottomk",          "by",
    "ceil",       "changes",      "clamp_max",        "clamp_min",
    "count",      "count_over_time", "delta",        "deriv",
    "exp",        "floor",        "group_left",       "group_right",
    "histogram_quantile", "idelta", "ignore",         "ignoring",
    "increase",   "irate",        "job",              "instance",
    "label_join", "label_replace", "le",              "ln",
    "log10",      "log2",         "max",              "max_over_time",
    "min",        "min_over_time", "offset",          "on",
    "or",         "and",          "unless",           "present_over_time",
    "quantile",   "rate",         "resets",           "round",
    "scalar",     "sort",         "sort_desc",        "sqrt",
    "stddev",     "stdvar",       "sum",              "sum_over_time",
    "time",       "topk",         "vector",           "without",
    "kind",       "reason",       "stage",            "service_name",
    "job_name",
};

[[nodiscard]] bool is_known(
    const std::string& name,
    const std::set<std::string>& known) {
    static constexpr std::string_view histogram_suffixes[] = {
        "_bucket", "_count", "_sum"};
    if (known.count(name) != 0U) {
        return true;
    }
    for (const auto suffix : histogram_suffixes) {
        if (name.ends_with(suffix) &&
            known.count(name.substr(0, name.size() - suffix.size())) != 0U) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] std::set<std::string> exposed_metrics() {
    return {
        "verify_requests_total",
        "verify_reject_total",
        "verify_issue_duration_seconds",
        "tickets_issued_total",
        "released_number",
        "admit_rate",
        "queue_length_est",
        "progress_requests_total",
        "admit_batches_total",
        "edge_sessions",
        "edge_budget",
        "edge_fetch_retry_total",
        "edge_fetch_duration_seconds",
        "edge_jti_replay_rejected_total",
        "scene_commands_total",
        "scene_command_duration_seconds",
        "scene_active_bindings",
        "scene_queue_rejections_total",
        "scene_stale_rejections_total",
        "scene_write_uncertain_total",
        "scene_pending_readbacks",
        "scene_snapshot_resync_total",
        "scene_shard_members",
        "scene_prepared_members",
        "scene_draining",
        "frame_work_duration_seconds",
        "service_tick_duration_seconds",
        "frame_overrun_total",
        "frame_budget_seconds",
        "scene_owned_shards",
        "scene_ready_instances",
        "scene_drain_remaining_members",
        "scene_drain_pending_transfers",
        "scene_drain_failed",
        "scene_drain_attempts_total",
        "scene_drain_transfers_total",
        "scene_drain_retries_total",
        "scene_drain_failures_total",
        "scene_shard_assignments_total",
        "scene_shard_reconcile_errors_total",
        "realmmesh_service_ready",
        "realmmesh_log_events_accepted_total",
        "realmmesh_log_events_emitted_total",
        "realmmesh_log_events_dropped_total",
        "realmmesh_log_events_rejected_total",
        "realmmesh_log_events_truncated_total",
        "realmmesh_log_write_errors_total",
        "realmmesh_log_events_sampled_out_total",
        "realmmesh_log_queue_dropped_total",
        "realmmesh_log_normal_queue_size",
    };
}

[[nodiscard]] std::set<std::string> allowlisted_metrics() {
    return {
        "up",
        "enter_realm_total",
        "enter_realm_rejected_total",
        "sessions_current",
    };
}

void assert_refs_known(
    const std::vector<std::string>& exprs,
    std::string_view origin) {
    const auto known = exposed_metrics();
    const auto allowlist = allowlisted_metrics();
    static const std::regex quoted{"\"[^\"]*\""};
    static const std::regex selector{"\\[[^\\]]*\\]"};
    static const std::regex matcher{"\\{[^}]*\\}"};
    static const std::regex identifier{
        "[a-zA-Z_:][a-zA-Z0-9_:]*"};
    for (const auto& expr : exprs) {
        const auto bare = std::regex_replace(
            std::regex_replace(std::regex_replace(expr, quoted, ""),
                               matcher, ""),
            selector, "");
        for (std::sregex_iterator it{
                 bare.begin(), bare.end(), identifier};
             it != std::sregex_iterator{}; ++it) {
            const std::string name = it->str();
            bool non_metric = false;
            for (const auto keyword : kNonMetrics) {
                if (name == keyword) {
                    non_metric = true;
                    break;
                }
            }
            if (non_metric) {
                continue;
            }
            if (!is_known(name, known) && allowlist.count(name) == 0U) {
                ADD_FAILURE()
                    << origin << ": expr 引用了未暴露的指标名 \"" << name
                    << "\"\n  expr: " << expr;
            }
        }
    }
}

constexpr std::string_view kDashboards[] = {
    "login-verify.json",
    "queue.json",
    "gateway.json",
    "realm.json",
    "platform.json",
    "surge-overview.json",
    "scene.json",
};

TEST(ObservabilityArtifactsTest, AlertRulesReferenceExposedMetrics) {
    const std::string rules = read_file(
        std::string{REALMMESH_SOURCE_DIR} +
        "/deploy/observability/prometheus/rules/realmmesh.yaml");
    ASSERT_FALSE(rules.empty());
    static const std::regex alert{"alert:\\s*([A-Za-z0-9_]+)"};
    std::set<std::string> alerts;
    for (std::sregex_iterator it{rules.begin(), rules.end(), alert};
         it != std::sregex_iterator{}; ++it) {
        alerts.insert((*it)[1].str());
    }
    ASSERT_EQ(alerts.size(), 10U)
        << "expected 6 v1 + 4 Scene alerts, got " << alerts.size();
    assert_refs_known(extract_exprs(rules), "rules/realmmesh.yaml");
}

TEST(ObservabilityArtifactsTest, DashboardsReferenceExposedMetrics) {
    const auto known = exposed_metrics();
    const auto allowlist = allowlisted_metrics();
    for (const auto name : kDashboards) {
        const std::string path =
            std::string{REALMMESH_SOURCE_DIR} +
            "/deploy/observability/grafana/dashboards/" + std::string{name};
        const std::string text = read_file(path);
        ASSERT_FALSE(text.empty());
        const auto document = nlohmann::json::parse(
            text, nullptr, /*allow_exceptions=*/false);
        ASSERT_FALSE(document.is_discarded()) << path << " is not valid JSON";
        ASSERT_TRUE(document.contains("panels"));
        std::vector<std::string> exprs;
        for (const auto& panel : document["panels"]) {
            if (!panel.contains("targets")) {
                continue;
            }
            for (const auto& target : panel["targets"]) {
                if (target.contains("expr")) {
                    exprs.push_back(target["expr"].get<std::string>());
                }
            }
        }
        assert_refs_known(exprs, std::string{name});
    }
}

TEST(ObservabilityArtifactsTest, DashboardsPinPrometheusDatasource) {
    for (const auto name : kDashboards) {
        const auto document = nlohmann::json::parse(
            read_file(
                std::string{REALMMESH_SOURCE_DIR} +
                "/deploy/observability/grafana/dashboards/" +
                std::string{name}),
            nullptr, /*allow_exceptions=*/false);
        ASSERT_FALSE(document.is_discarded());
        for (const auto& panel : document["panels"]) {
            for (const auto& target : panel["targets"]) {
                ASSERT_EQ(
                    target["datasource"]["uid"].get<std::string>(),
                    "realmmesh-prometheus")
                    << name << " panel " << panel["title"].get<std::string>();
            }
        }
    }
}

}
}
