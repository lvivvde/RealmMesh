#!/usr/bin/env python3
"""冻结 Chat C1–C5 阶段验收；缺证据、跳过或源码漂移均失败。"""

import datetime
import hashlib
import json
import math
from pathlib import Path
import platform
import re
import subprocess
import sys
import xml.etree.ElementTree as ET


GROUPS = (
    "ChatProtocolTest",
    "ChatChannelsTest",
    "ChatServiceTest",
    "RealmChatTest",
    "ChatSessionTest",
    "ChatJourneyTest",
    "DualSceneDualChatJourneyTest",
    "ChatAcceptanceReportTest",
)

LOGIN = "ChatJourneyTest.LoginSelectionAndTwoMembersObserveContinuousChatWithTrainingHeartbeatAndScene"
ORDERING = "ChatServiceTest.ProductionModuleOrdersTwoCharactersReplaysOnceAndPublishesFiniteMetrics"
CHAT_RESTART = "ChatJourneyTest.ChatCrashAndSameNameRestartDoNotBlockOtherRealmOperationsOrReplayOldUnknown"
REALM_RESTART = "ChatJourneyTest.RealmSigkillAndSameNameRestartInstallFreshLinkWithoutLosingSceneFacts"
SLOW_TLS = "ChatServiceTest.ProductionOneMiBSlowTlsBacklogClosesOnlyLinkAndKeepsChannelEpoch"
CLIENT_OVERFLOW = "ChatSessionTest.GapIsExplicitAndOverflowClosesOnlySlowSessionWhileHealthySessionContinues"
DUAL_OWNERS = "DualSceneDualChatJourneyTest.StaticOwnersIsolateTransfersAndOneChatFailureWhileRealmChannelContinues"
DRAIN = "DualSceneDualChatJourneyTest.SceneDrainMovesMembershipToTargetChatWithoutResettingRealmChannel"

MATRIX = {
    "登录选角、同频道排序与回执重放": [LOGIN, ORDERING],
    "Chat SIGKILL、同名重启与新 Epoch": [
        CHAT_RESTART,
        "ChatServiceTest.RealDiscoveryRegistrationCrashLeaseExpiryAndSameNameRestartGetFreshEpoch",
    ],
    "Realm SIGKILL 与同名重启": [REALM_RESTART],
    "链路断开与恢复": [
        "RealmChatTest.DispatchedDeadlineRemainsUnknownAndNewLinkUsesFreshQualification",
        "RealmChatTest.AcceptedReplySurvivesLinkClosingBeforeFrameCollectsIt",
    ],
    "JOIN/LEAVE/已受理 SEND 回执丢失": [
        "RealmChatTest.LostJoinReplyRetainsOriginalWatermarkAndBuffersInterveningMessage",
        "RealmChatTest.LostLeaveReplyFencesOldQualificationBeforeReplacementJoins",
        "RealmChatTest.LostSendReplyRetriesOriginalRequestWithoutRepeatingBroadcast",
    ],
    "资格代次重试、迟到清理与耗尽": [
        "ChatChannelsTest.LostJoinResponseRetryKeepsOriginalWatermarkAndLastReceipt",
        "ChatChannelsTest.LeaveBeforeJoinAndOldCleanupNeverResurrectOrDeleteReplacement",
        "ChatChannelsTest.ExhaustedGenerationsRequireFreshAuthenticatedLinkAndNeverWrap",
    ],
    "Unknown 同号重试": [
        "RealmChatTest.DispatchedDeadlineRemainsUnknownAndNewLinkUsesFreshQualification",
        "ChatSessionTest.UnknownRetryDoesNotBecomeRejectedWhenQualificationHasEnded",
    ],
    "旧资格、旧 Epoch 与迟到清理": [
        "ChatChannelsTest.NewLinkFencesOldRequestsAndLateCloseWithoutResettingChannelWatermark",
        "ChatChannelsTest.FreshEpochDoesNotReplayOldReceiptAndIdleChannelRetainsWatermark",
        "DualSceneDualChatJourneyTest.SameShardRebuildKeepsLogicalChannelAndInstallsNewBindingQualification",
    ],
    "单 Chat 故障隔离": [DUAL_OWNERS],
    "内部队列与截止": [
        "ChatChannelsTest.PendingRepliesStillOccupyBudgetAndQueueDeadlineDoesNotExecute",
        "ChatChannelsTest.GlobalAndPerPeerQueueAndConnectionBoundsReleaseAllOccupancy",
    ],
    "服务端真实 TLS 出站满额": [SLOW_TLS],
    "参考客户端通知缓存溢出": [CLIENT_OVERFLOW],
    "mTLS 身份、ALPN 与越权拒绝": [
        "ChatServiceTest.WrongCertificateCaServerIdentityAndAlpnNeverReachHello",
        "ChatServiceTest.AuthenticatedWrongRealmInstanceAndClientWireAreRejected",
    ],
    "双 Scene/双 Chat 转场与排空": [DRAIN],
}

METRICS = {
    "chat_ingress_rejected_total",
    "chat_messages_accepted_total",
    "chat_receipt_replays_total",
    "chat_queue_rejected_total",
    "chat_deadline_expired_total",
    "chat_rate_rejected_total",
    "chat_stale_rejected_total",
    "chat_resource_rejected_total",
    "chat_members",
    "chat_pending_requests",
    "chat_pending_pushes",
    "chat_pending_push_bytes",
    "realm_chat_gap_total",
    "realm_chat_reconnect_total",
    "realm_chat_queue_rejections_total",
    "realm_chat_rate_rejections_total",
    "realm_chat_active_memberships",
    "realm_chat_pending_requests",
}
OUTCOME_METRICS = {"chat_send_total", "realm_chat_send_total"}
OUTCOMES = {"accepted", "rejected", "unknown"}
LATENCY_METRICS = {
    "chat_": ("chat_send_duration_seconds", "outcome"),
    "realm_chat_": ("realm_chat_operation_seconds", "operation"),
}
LATENCY_BOUNDS = (
    "0.005", "0.01", "0.025", "0.05", "0.075", "0.1", "0.25", "0.5",
    "0.75", "1", "2.5", "5", "7.5", "10", "+Inf",
)
HTTP_SAMPLES = {
    LOGIN: {"chat-dev-01", "realm-dev-01"},
    ORDERING: {"chat-dev-01"},
    CHAT_RESTART: {"chat-dev-01", "realm-dev-01"},
    REALM_RESTART: {"chat-dev-01", "realm-dev-01"},
    SLOW_TLS: {"chat-dev-01"},
    DUAL_OWNERS: {"chat-dev-01", "chat-dev-02"},
}
PROPERTIES = (
    "database_verification",
    "cleanup_verification",
    "fault_matrix_verification",
    "metrics_verification",
    "chat_topology_verification",
)
JOURNEY_GROUPS = {"ChatJourneyTest", "DualSceneDualChatJourneyTest"}
GTEST_GROUPS = set(GROUPS) - {"ChatAcceptanceReportTest"}
JOURNEY_LOGS = {
    "entry/gateway": "gateway-dev-01",
    "entry/login_verify": "login-verify-dev-01",
    "entry/queue": "queue-dev-01",
    "realm/realm": "realm-dev-01",
    "scene/scene": "scene-dev-01",
}
SERVICE_LOGS = {
    "ChatServiceTest": {"chat/structured/chat": "chat-dev-01"},
    "ChatJourneyTest": {**JOURNEY_LOGS, "chat/chat": "chat-dev-01"},
    "DualSceneDualChatJourneyTest": {
        **JOURNEY_LOGS,
        "scene-b/scene": "scene-dev-02",
        "chat-a/chat": "chat-dev-01",
        "chat-b/chat": "chat-dev-02",
    },
}


def git(root, *args):
    # 本机开发仓库把真实 git 目录放在 .realmmesh-git（根 .git 是空仓库），
    # CI 与常规克隆只有 .git。两种布局都要能用，不能写死其中一种。
    command = ["git"]
    local_git_dir = root / ".realmmesh-git"
    if local_git_dir.is_dir():
        command += ["--git-dir", str(local_git_dir), "--work-tree", str(root)]
    else:
        command += ["-C", str(root)]
    command += list(args)
    return subprocess.check_output(command).decode().rstrip("\n")


def workspace_sha256(root):
    digest = hashlib.sha256()
    names = git(root, "ls-files", "-z", "--cached", "--others", "--exclude-standard")
    for name in sorted(names.split("\0")):
        path = root / name
        if not path.is_file():
            continue
        digest.update(name.encode() + b"\0")
        digest.update(hashlib.sha256(path.read_bytes()).digest())
    return digest.hexdigest()


def source_state(root):
    configs = sorted((root / "configs").rglob("*.lua")) + [
        root / "configs" / "main.config",
        root / "CMakePresets.json",
        root / "CMakeUserPresets.json",
    ]
    return {
        "revision": git(root, "rev-parse", "HEAD"),
        "status": git(root, "status", "--porcelain"),
        "workspace_sha256": workspace_sha256(root),
        "configuration_sha256": {
            str(path.relative_to(root)): hashlib.sha256(path.read_bytes()).hexdigest()
            for path in configs
            if path.is_file()
        },
    }


def freeze(root, output, preset):
    output.mkdir(parents=True, exist_ok=True)
    metadata = {
        **source_state(root),
        "started_at": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "preset": preset,
        "platform": platform.platform(),
        "architecture": platform.machine(),
        "python": platform.python_version(),
        "transports": {
            "client_realm": "TLS/TCP, realmmesh-edge/1",
            "realm_chat": "TLS/TCP, mutual TLS, realmmesh-chat/1",
            "realm_scene": "TLS/TCP, mutual TLS, realmmesh-scene/1",
        },
        "scope": "C1-C5 local multi-process; no Chat history/offline/cross-host/capacity claim",
    }
    (output / "metadata.json").write_text(
        json.dumps(metadata, ensure_ascii=False, indent=2) + "\n"
    )


def case_outcome(case):
    if case.find("failure") is not None or case.find("error") is not None:
        return "failed"
    if (
        case.find("skipped") is not None
        or case.get("status") != "run"
        or case.get("result", "completed") != "completed"
    ):
        return "skipped"
    return "passed"


def xml_cases(path, errors):
    try:
        document = ET.parse(path).getroot()
    except (OSError, ET.ParseError, LookupError, ValueError) as error:
        errors.append(f"原始测试证据不可读取：{path.name}（{error}）")
        return []
    cases = list(document.iter("testcase"))
    if document.tag not in {"testsuite", "testsuites"} or not cases:
        errors.append("无有效测试用例：" + path.name)
    for suite in document.iter():
        if suite.tag not in {"testsuite", "testsuites"}:
            continue
        count = str(len(list(suite.iter("testcase"))))
        if suite.get("tests", count) != count or any(
            suite.get(field, "0") != "0"
            for field in ("failures", "errors", "disabled", "skipped")
        ):
            errors.append("测试汇总有失败、跳过或数量不符：" + path.name)
            break
    return cases


def read_cases(output, errors):
    cases = [
        {
            "name": case.get("name", ""),
            "seconds": case.get("time"),
            "outcome": case_outcome(case),
            "properties": {},
        }
        for case in xml_cases(output / "results.xml", errors)
    ]
    seen = set()
    expected = {
        case["name"]: case
        for case in cases
        if case["name"].partition(".")[0] in GTEST_GROUPS
    }
    for raw_xml in sorted((output / "gtest").glob("*.xml")):
        for case in xml_cases(raw_xml, errors):
            name = f"{case.get('classname')}.{case.get('name')}"
            if name in seen:
                errors.append("原始 GTest 用例重复：" + name)
                continue
            if name not in expected:
                errors.append("原始 GTest 用例没有对应的 JUnit 结果：" + name)
                continue
            seen.add(name)
            result = expected[name]
            if result["outcome"] == "passed":
                result["outcome"] = case_outcome(case)
            properties = {
                item.get("name"): item.get("value", "").strip()
                for item in case.findall("./properties/property")
            }
            properties.update(
                {key: case.attrib[key].strip() for key in PROPERTIES if key in case.attrib}
            )
            result["properties"] = {
                **properties,
                "raw_gtest": str(raw_xml.relative_to(output)),
            }
    for name in sorted(expected.keys() - seen):
        errors.append("缺少原始 GTest 用例：" + name)
    return cases


def send_latency(prefix, counts, samples, relative, errors):
    metric, label = LATENCY_METRICS[prefix]
    expected = {"send": None} if prefix == "realm_chat_" else counts
    series = {}
    for name, labels, value in samples:
        if not name.startswith(metric + "_"):
            continue
        part = name[len(metric) + 1:]
        match = re.fullmatch(label + r'="([^"]+)"(?:,le="([^"]+)")?', labels)
        if not match:
            errors.append(f"{relative} 无效的延迟标签 {name}")
            continue
        key, bound = match.groups()
        if prefix == "realm_chat_" and key != "send":
            continue
        fields = series.setdefault(key, {})
        field = bound if part == "bucket" else part
        if (key not in expected or part not in {"bucket", "count", "sum"}
                or (part == "bucket" and bound not in LATENCY_BOUNDS)
                or (part != "bucket" and bound is not None)
                or field in fields or value < 0 or (part != "sum" and not value.is_integer())):
            errors.append(f"{relative} 无效或重复的延迟样本 {name} {key}")
            continue
        fields[field] = value

    evidence = {}
    for key, total in sorted(expected.items()):
        if total == 0 and key not in series:
            continue
        fields = series.get(key, {})
        if fields.keys() != {"count", "sum", *LATENCY_BOUNDS}:
            errors.append(f"{relative} 延迟直方图不完整 {metric} {key}")
            continue
        count = fields["count"]
        buckets = [fields[bound] for bound in LATENCY_BOUNDS]
        if (buckets != sorted(buckets) or buckets[-1] != count
                or (total is None and count == 0)
                or (total is not None and count != total)
                or (count == 0 and fields["sum"] != 0)):
            errors.append(f"{relative} 延迟直方图与计数不符 {metric} {key}")
            continue
        evidence[key] = {"count": int(count), "sum_seconds": fields["sum"]}
    return evidence


def metric_evidence(output, errors):
    observed = set()
    outcomes = {name: set() for name in OUTCOME_METRICS}
    required = {name.partition(".")[2]: instances for name, instances in HTTP_SAMPLES.items()}
    samples = {}
    latency = {}
    metric_pattern = re.compile(
        r"([a-zA-Z_:][a-zA-Z0-9_:]*)(?:\{([^}]*)\})?\s+([^\s]+)$"
    )
    services = output / "services"
    for path in sorted(services.glob("*/*.prom")):
        relative = str(path.relative_to(output))
        instances = set()
        metrics = set()
        results = {name: {} for name in OUTCOME_METRICS}
        durations = []
        for line in require_log(path, output, errors, "HTTP 指标样本").splitlines():
            if not line or line.startswith("#"):
                continue
            match = metric_pattern.match(line)
            try:
                value = float(match[3]) if match else math.nan
                valid = math.isfinite(value)
            except ValueError:
                valid = False
            if not valid:
                errors.append("无效指标样本：" + relative)
                continue
            name = match[1]
            metrics.add(name)
            instances.update(re.findall(r'\bservice_instance="([^"]+)"', line))
            if name in results:
                outcome = re.fullmatch(r'outcome="([^"]+)"', match[2] or "")
                if (not outcome or outcome[1] not in OUTCOMES or outcome[1] in results[name]
                        or value < 0 or not value.is_integer()):
                    errors.append(f"{relative} 无效或重复的结果计数 {name}")
                else:
                    results[name][outcome[1]] = int(value)
            if any(name.startswith(metric + "_") for metric, _ in LATENCY_METRICS.values()):
                durations.append((name, match[2] or "", value))
        if len(instances) != 1 or not instances <= required.get(path.parent.name, set()):
            errors.append("HTTP 指标样本没有对应的服务实例：" + relative)
            continue
        instance = instances.pop()
        captured = samples.setdefault(path.parent.name, {})
        if instance in captured:
            errors.append(f"HTTP 指标样本重复：{relative}（{instance}）")
        captured[instance] = relative
        prefix = "realm_chat_" if instance.startswith("realm-") else "chat_"
        missing = {key for key in METRICS if key.startswith(prefix)} - metrics
        if missing:
            errors.append(f"{relative} 缺少实际 HTTP 指标（含零值）：" + ", ".join(sorted(missing)))
        send = prefix + "send_total"
        missing = OUTCOMES - results[send].keys()
        if missing:
            errors.append(f"{relative} 缺少实际结果指标 {send}：" + ", ".join(sorted(missing)))
        latency[relative] = send_latency(prefix, results[send], durations, relative, errors)
        outcomes[send].update(results[send])
        observed.update(metrics)
    for test, instances in required.items():
        for instance in sorted(instances - samples.get(test, {}).keys()):
            errors.append(f"缺少实际 HTTP 指标样本：{test}（{instance}）")
    return {
        "samples": sorted(path for values in samples.values() for path in values.values()),
        "samples_by_instance": samples,
        "send_latency": latency,
        "observed_names": sorted(observed),
        "outcomes": {name: sorted(values) for name, values in outcomes.items()},
        "required_names": sorted(METRICS | OUTCOME_METRICS | {
            f"{metric}_{part}" for metric, _ in LATENCY_METRICS.values()
            for part in ("bucket", "sum", "count")
        }),
    }


def tls_backlog_rejected(event):
    fields = event.get("attributes")
    if event.get("event_name") != "outbound_queue_rejected" or not isinstance(fields, dict):
        return False
    size = fields.get("payload_bytes")
    return (
        fields.get("has_pending_output") is True
        and fields.get("max_pending_output_bytes") == 1024 * 1024
        and type(size) is int
        and 0 < size < 1024 * 1024
    )


def service_logs(output, names, errors):
    services = output / "services"
    for name in sorted(names):
        group, _, test = name.partition(".")
        if group not in SERVICE_LOGS:
            continue
        if not test.isidentifier():
            errors.append("无效的服务用例名：" + name)
            continue
        directory = services / test
        if group == "ChatServiceTest":
            require_log(directory / "chat/process.log", output, errors)
        if name == DRAIN:
            require_log(directory / "scene/control-0.log", output, errors)
        for role, instance in SERVICE_LOGS[group].items():
            service = Path(role).name
            path = directory / role / f"{service}-{instance}.jsonl"
            content = require_log(path, output, errors)
            rejected = False
            for line in content.splitlines():
                try:
                    event = json.loads(line)
                except ValueError:
                    event = None
                if (
                    not isinstance(event, dict)
                    or event.get("service_name") != service
                    or event.get("service_instance") != instance
                    or not event.get("event_name")
                ):
                    errors.append("无效的原始服务日志：" + str(path.relative_to(output)))
                    break
                rejected = rejected or tls_backlog_rejected(event)
            if name == SLOW_TLS and not rejected:
                errors.append(f"{name} 缺少 1MiB TLS 积压的 outbound_queue_rejected 日志")
    return sorted(
        str(path.relative_to(output))
        for path in services.rglob("*")
        if path.suffix in {".log", ".jsonl"} and path.is_file()
    )


def require_log(path, output, errors, kind="原始服务日志"):
    try:
        content = path.read_text()
        if content.strip():
            return content
    except (OSError, UnicodeError):
        pass
    errors.append(f"缺少非空{kind}：{path.relative_to(output)}")
    return ""


def evidence_errors(output, cases):
    errors = []
    for log in ("configure.log", "build.log", "ctest.log"):
        require_log(output / log, output, errors, "构建或测试日志")
    names = {case["name"] for case in cases}
    try:
        expected = [
            item["name"]
            for item in json.loads((output / "expected-cases.json").read_text())[
                "tests"
            ]
        ]
        if not all(isinstance(name, str) and name for name in expected):
            expected = []
    except (OSError, ValueError, KeyError, TypeError):
        expected = []
    if not expected or names != set(expected) or len(names) != len(cases) or len(names) != len(expected):
        errors.append("CTest 发现清单与实际结果不一致、缺失或重复")
    for group in GROUPS:
        if not any(name.startswith(group + ".") for name in names):
            errors.append("缺少测试分组：" + group)
    for axis, required in MATRIX.items():
        if not set(required) <= names:
            errors.append("缺少故障边界：" + axis)
    for case in cases:
        name = case["name"]
        group = name.split(".")[0]
        properties = case["properties"]
        if case["outcome"] != "passed":
            errors.append("失败或跳过：" + name)
        if group in JOURNEY_GROUPS:
            if not properties.get("cleanup_verification"):
                errors.append("缺少进程/监听回收证明：" + name)
            if not properties.get("database_verification"):
                errors.append("缺少数据库核对：" + name)
        if group == "DualSceneDualChatJourneyTest" and not properties.get("chat_topology_verification"):
            errors.append("缺少双承载核对：" + name)
        if name in {LOGIN, CHAT_RESTART, REALM_RESTART, SLOW_TLS} and not properties.get("metrics_verification"):
            errors.append("缺少指标核对：" + name)
        if name in {CHAT_RESTART, REALM_RESTART, SLOW_TLS, CLIENT_OVERFLOW} and not properties.get("fault_matrix_verification"):
            errors.append("缺少独立故障边界证明：" + name)
    if not {"MongoCtestFixturePrepare", "MongoCtestFixtureCleanup"} <= names:
        errors.append("缺少共享 MongoDB 准备/回收结果")
    metrics = metric_evidence(output, errors)
    metrics["raw_logs"] = service_logs(output, names, errors)
    return errors, metrics


def read_freeze(output, errors):
    path = output / "metadata.json"
    try:
        metadata = json.loads(path.read_text())
    except (OSError, ValueError):
        metadata = None
    fields = ("revision", "workspace_sha256", "platform", "architecture", "preset", "started_at", "transports")
    if isinstance(metadata, dict) and all(metadata.get(field) for field in fields):
        return metadata
    errors.append("冻结记录 metadata.json 缺失或格式无效")
    if path.is_file():
        path.rename(output / "metadata.invalid.json")
    return {field: "未知" for field in fields}


def finish(root, output, value):
    errors = []
    metadata = read_freeze(output, errors)
    cases = read_cases(output, errors)
    missing, metrics = evidence_errors(output, cases)
    errors.extend(missing)
    final = source_state(root)
    if any(
        final[key] != metadata.get(key)
        for key in ("revision", "status", "workspace_sha256")
    ):
        errors.append("验收期间源码或工作树变化")
    if (
        "configs/main.config" not in final["configuration_sha256"]
        or final["configuration_sha256"] != metadata.get("configuration_sha256")
    ):
        errors.append("验收配置缺失或 SHA256 变化")
    if value != "0":
        errors.append("构建/测试退出非零：" + value)
    passed = not errors
    metadata.update(
        {
            "result": "passed" if passed else "failed",
            "exit_status": value,
            "finished_at": datetime.datetime.now(datetime.timezone.utc).isoformat(),
            "final_source": final,
            "cases": cases,
            "evidence_errors": errors,
            "fault_matrix": MATRIX,
            "metrics_evidence": metrics,
        }
    )
    (output / "metadata.json").write_text(
        json.dumps(metadata, ensure_ascii=False, indent=2) + "\n"
    )
    lines = [
        "# Chat C1–C5 本机多进程阶段总验收",
        "",
        f"- 结果：{metadata['result']}",
        f"- 版本：`{metadata['revision']}`；冻结工作区 SHA256：`{metadata['workspace_sha256']}`",
        f"- 环境：{metadata['platform']}；预设：`{metadata['preset']}`",
        "- 传输：客户端到 Realm 为 TLS/TCP；Realm–Chat/Scene 为双向 TLS/TCP；不代表 Chat QUIC、跨机、历史、离线或容量验收。",
        "- 数据：Chat Accepted 仅为内存在线受理；数据库只核对角色、Scene Binding 与 Confirmed Location 等既有事实。",
        "- 原始证据：`results.xml`、`expected-cases.json`、`ctest.log`、`build.log`、`configure.log`、`gtest/`、`services/`。",
        "- 归档：运行入口在本目录旁生成同名 `.tar.gz` 与 `.tar.gz.sha256`；失败目录同样保留；CI 以 `chat-c1-c5-<OS>-<run>-<attempt>` artifact 持久上传。",
        "- 缺测试/指标/核对属性/日志、跳过、失败或运行中改源码均判失败。",
        "",
    ]
    if errors:
        lines += ["## 证据缺口", ""] + ["- " + error for error in errors] + [""]
    lines += ["## 故障矩阵", "", "| 边界 | 必须通过的用例 |", "|---|---|"]
    lines += [
        f"| {axis} | {'、'.join(required)} |" for axis, required in MATRIX.items()
    ]
    lines += [
        "", "## 发送延迟", "",
        "Chat 按结果统计。Realm 的 send 只计入已入队的发送操作。",
        "", "| HTTP 样本 | 结果或操作 | 次数 | 总耗时（秒） |", "|---|---|---:|---:|",
    ]
    lines += [
        f"| {path} | {key} | {series['count']} | {series['sum_seconds']} |"
        for path, latencies in metrics["send_latency"].items()
        for key, series in latencies.items()
    ]
    lines += ["", "## 逐例结果", "", "| 用例 | 秒 | 结果 |", "|---|---:|---|"]
    lines += [
        f"| {case['name']} | {case['seconds']} | {case['outcome']} |"
        for case in cases
    ]
    (output / "report.md").write_text("\n".join(lines) + "\n")
    return 0 if passed else 1


if __name__ == "__main__":
    mode, root_arg, output_arg, value = sys.argv[1:]
    root, output = Path(root_arg), Path(output_arg)
    if mode == "freeze":
        freeze(root, output, value)
    else:
        raise SystemExit(finish(root, output, value))
