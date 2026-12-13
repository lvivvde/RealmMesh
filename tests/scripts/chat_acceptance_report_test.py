#!/usr/bin/env python3
"""只验证 Chat C5 报告的 fail-closed 契约，不冒充业务证据。"""

import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import unittest
import xml.etree.ElementTree as ET


sys.dont_write_bytecode = True
ROOT = Path(sys.argv.pop(1))
spec = importlib.util.spec_from_file_location(
    "chat_report", ROOT / "scripts/lib/chat-acceptance-report.py"
)
report = importlib.util.module_from_spec(spec)
spec.loader.exec_module(report)


class ReportContract(unittest.TestCase):
    protocol = "ChatProtocolTest.RoundTrip"
    login = "ChatJourneyTest.LoginSelectionAndTwoMembersObserveContinuousChatWithTrainingHeartbeatAndScene"
    service = "ChatServiceTest.ProductionModuleOrdersTwoCharactersReplaysOnceAndPublishesFiniteMetrics"
    slow = "ChatServiceTest.ProductionOneMiBSlowTlsBacklogClosesOnlyLinkAndKeepsChannelEpoch"
    dual = "DualSceneDualChatJourneyTest.StaticOwnersIsolateTransfersAndOneChatFailureWhileRealmChannelContinues"
    chat_restart = "ChatJourneyTest.ChatCrashAndSameNameRestartDoNotBlockOtherRealmOperationsOrReplayOldUnknown"
    realm_restart = "ChatJourneyTest.RealmSigkillAndSameNameRestartInstallFreshLinkWithoutLosingSceneFacts"

    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.root = Path(temp.name)
        (cls.root / "configs").mkdir()
        (cls.root / "configs" / "main.config").write_text("return {}\n")
        subprocess.run(["git", "init", "-q"], cwd=cls.root, check=True)
        subprocess.run(["git", "add", "configs"], cwd=cls.root, check=True)
        subprocess.run(
            [
                "git", "-c", "user.name=Chat", "-c", "user.email=chat@example.invalid",
                "-c", "commit.gpgsign=false", "-c", "core.hooksPath=/dev/null",
                "commit", "-qm", "fixture",
            ],
            cwd=cls.root,
            check=True,
        )
        with tempfile.TemporaryDirectory() as output:
            report.freeze(cls.root, Path(output), "contract")
            cls.frozen = (Path(output) / "metadata.json").read_bytes()

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.output = Path(self.temp.name)
        (self.output / "metadata.json").write_bytes(self.frozen)
        self.names = {name for required in report.MATRIX.values() for name in required}
        self.names.update((self.protocol, "ChatAcceptanceReportTest.FailClosed"))
        self.names.update(("MongoCtestFixturePrepare", "MongoCtestFixtureCleanup"))
        self.props = {name: {} for name in self.names}
        for name, props in self.props.items():
            if "JourneyTest." in name:
                props.update(cleanup_verification="reaped", database_verification="verified")
            if name.startswith("DualSceneDualChatJourneyTest."):
                props["chat_topology_verification"] = "verified"
            if name in (self.login, self.chat_restart, self.realm_restart, self.slow):
                props["metrics_verification"] = "captured"
            if name in (self.chat_restart, self.realm_restart, self.slow) or name.startswith("ChatSessionTest."):
                props["fault_matrix_verification"] = "verified"
        self.skipped = set()
        for log in ("configure.log", "build.log", "ctest.log"):
            (self.output / log).write_text("run succeeded\n")
        (self.output / "gtest").mkdir()
        for name in self.names:
            self.write_service_logs(name)
        self.write_sample(self.login, "chat")
        self.write_sample(self.login, "realm")
        self.write_sample(self.service, "chat")
        self.write_sample(self.slow, "chat")
        self.write_sample(self.chat_restart, "chat-restarted")
        self.write_sample(self.chat_restart, "realm-chat-failure")
        self.write_sample(self.realm_restart, "chat-realm-restart")
        self.write_sample(self.realm_restart, "realm-restarted")
        self.write_sample(self.dual, "chat-52103")
        self.write_sample(self.dual, "chat-53546", "02")

    def write_sample(self, name, suffix, index="01"):
        service = suffix.partition("-")[0]
        prefix = "chat_" if service == "chat" else "realm_chat_"
        lines = [
            f'realmmesh_log_events_emitted_total{{service_name="{service}",service_instance="{service}-dev-{index}"}} 4'
        ]
        lines.extend(metric + " 0" for metric in sorted(report.METRICS) if metric.startswith(prefix))
        for outcome in ("accepted", "rejected", "unknown"):
            count = int(outcome == "accepted" or (service == "realm" and outcome == "rejected"))
            lines.append(f'{prefix}send_total{{outcome="{outcome}"}} {count}')
        if service == "chat":
            duration, label = "chat_send_duration_seconds", 'outcome="accepted"'
        else:
            duration, label = "realm_chat_operation_seconds", 'operation="send"'
        for bound in ("0.005", "0.01", "0.025", "0.05", "0.075", "0.1", "0.25", "0.5",
                      "0.75", "1", "2.5", "5", "7.5", "10", "+Inf"):
            lines.append(f'{duration}_bucket{{{label},le="{bound}"}} {int(float(bound) >= 0.01)}')
        lines.extend((f"{duration}_count{{{label}}} 1", f"{duration}_sum{{{label}}} 0.01"))
        path = self.case_dir(name) / f"metrics-{suffix}.prom"
        path.write_text("\n".join(lines) + "\n")

    def case_dir(self, name):
        return self.output / "services" / name.partition(".")[2]

    def write_service_logs(self, name):
        group, _, case = name.partition(".")
        root = self.case_dir(name)
        roles = []
        if group == "ChatServiceTest":
            roles = ["chat/structured/chat"]
            (root / "chat").mkdir(parents=True)
            (root / "chat/process.log").write_text("running\n")
        if group in ("ChatJourneyTest", "DualSceneDualChatJourneyTest"):
            roles = ["entry/gateway", "entry/queue", "entry/login_verify", "realm/realm", "scene/scene"]
            if group == "ChatJourneyTest":
                roles.append("chat/chat")
            else:
                roles.extend(["chat-a/chat", "chat-b/chat", "scene-b/scene"])
        for role in roles:
            service = role.split("/")[-1]
            index = "02" if "-b/" in role else "01"
            instance = service.replace("_", "-") + "-dev-" + index
            event = dict(service_name=service, service_instance=instance, event_name="started")
            if name == self.slow:
                event["event_name"] = "outbound_queue_rejected"
                event["attributes"] = dict(
                    has_pending_output=True, max_pending_output_bytes=1048576, payload_bytes=681
                )
            path = root / role / f"{service}-{instance}.jsonl"
            path.parent.mkdir(parents=True)
            path.write_text(json.dumps(event) + "\n")
        if case.startswith("SceneDrain"):
            (root / "scene/control-0.log").write_text('{"phase":"complete"}\n')

    def write_evidence(self, expected=None):
        expected = self.names if expected is None else expected
        (self.output / "expected-cases.json").write_text(
            json.dumps({"tests": [{"name": name} for name in expected]})
        )
        junit = ET.Element("testsuite")
        for name in sorted(self.names):
            case = ET.SubElement(junit, "testcase", name=name, time="0", status="run")
            if name in self.skipped:
                ET.SubElement(case, "skipped")
            suite, _, test = name.partition(".")
            if not test or suite == "ChatAcceptanceReportTest":
                continue
            raw = ET.Element("testsuite")
            case = ET.SubElement(
                raw, "testcase", classname=suite, name=test, status="run", result="completed"
            )
            properties = ET.SubElement(case, "properties")
            for key, value in self.props[name].items():
                ET.SubElement(properties, "property", name=key, value=value)
            ET.ElementTree(raw).write(self.output / "gtest" / (name + ".xml"))
        ET.ElementTree(junit).write(self.output / "results.xml")

    def finish(self):
        result = report.finish(self.root, self.output, "0")
        self.metadata = json.loads((self.output / "metadata.json").read_text())
        self.errors = self.metadata["evidence_errors"]
        return result

    def run_report(self, expected=None):
        self.write_evidence(expected)
        return self.finish()

    def test_complete_evidence_passes(self):
        self.assertEqual(self.run_report(), 0)
        self.assertEqual(self.errors, [])

    def test_report_lists_verified_send_latency_for_each_http_sample(self):
        self.assertEqual(self.run_report(), 0)
        metrics = self.metadata["metrics_evidence"]
        latency = metrics["send_latency"]
        self.assertEqual(latency.keys(), set(metrics["samples"]))
        summary = (self.output / "report.md").read_text()
        for service, key in (("chat", "accepted"), ("realm", "send")):
            path = self.case_dir(self.login) / f"metrics-{service}.prom"
            relative = str(path.relative_to(self.output))
            self.assertEqual(latency[relative][key], {"count": 1, "sum_seconds": 0.01})
            self.assertIn(f"| {relative} | {key} | 1 | 0.01 |", summary)

    def test_duplicate_discovery_fails_even_when_all_results_pass(self):
        expected = sorted(self.names)
        self.assertEqual(self.run_report(expected + expected[:1]), 1)
        self.assertTrue(any("发现清单" in error for error in self.errors))

    def test_missing_raw_gtest_without_properties_fails(self):
        self.write_evidence()
        (self.output / "gtest" / (self.protocol + ".xml")).unlink()
        self.assertEqual(self.finish(), 1)
        self.assertTrue(any(self.protocol in error for error in self.errors))

    def test_raw_gtest_must_match_one_junit_case_once(self):
        self.write_evidence()
        raw = self.output / "gtest" / (self.protocol + ".xml")
        for test in ("RoundTrip", "Undiscovered"):
            with self.subTest(test=test):
                document = ET.parse(raw)
                document.find("testcase").set("name", test)
                document.write(self.output / "gtest" / "extra.xml")
                self.assertEqual(self.finish(), 1)
                self.assertTrue(any(f"ChatProtocolTest.{test}" in error for error in self.errors))

    def test_raw_gtest_failure_overrides_junit_success(self):
        self.write_evidence()
        raw = self.output / "gtest" / (self.protocol + ".xml")
        original = raw.read_bytes()
        for outcome in ("failure", "error", "skipped", "notrun", "suppressed"):
            with self.subTest(outcome=outcome):
                document = ET.fromstring(original)
                case = document.find("testcase")
                if outcome == "notrun":
                    case.set("status", outcome)
                elif outcome == "suppressed":
                    case.set("result", outcome)
                else:
                    ET.SubElement(case, outcome)
                ET.ElementTree(document).write(raw)
                self.assertEqual(self.finish(), 1)
                result = next(c for c in self.metadata["cases"] if c["name"] == self.protocol)
                self.assertNotEqual(result["outcome"], "passed")
                self.assertIn(str(raw.relative_to(self.output)), result["properties"].values())

    def test_invalid_xml_retains_other_cases_and_identifies_the_file(self):
        self.write_evidence()
        path = self.output / "gtest" / (self.protocol + ".xml")
        for invalid in ("<broken", "<testsuite/>", '<?xml version="1.0" encoding="bad"?><x/>'):
            with self.subTest(invalid=invalid):
                path.write_text(invalid)
                self.assertEqual(self.finish(), 1)
                self.assertEqual(len(self.metadata["cases"]), len(self.names))
                self.assertIn(path.name, (self.output / "report.md").read_text())
                self.assertEqual(path.read_text(), invalid)

    def test_inconsistent_xml_summary_fails(self):
        for field in ("skipped", "failures", "errors", "disabled", "tests"):
            with self.subTest(field=field):
                self.write_evidence()
                path = self.output / "results.xml"
                tree = ET.parse(path)
                tree.getroot().set(field, "1")
                tree.write(path)
                self.assertEqual(self.finish(), 1)
                self.assertTrue(any("results.xml" in error for error in self.errors))

    def test_missing_matrix_case_fails(self):
        expected = set(self.names)
        missing = report.MATRIX["服务端真实 TLS 出站满额"][0]
        self.names.remove(missing)
        self.assertEqual(self.run_report(expected), 1)
        self.assertTrue(any("发现清单" in error for error in self.errors))
        self.assertTrue(any("服务端真实 TLS 出站满额" in error for error in self.errors))

    def test_generation_races_are_required_even_if_ctest_loses_them(self):
        for test in (
            "LostJoinResponseRetryKeepsOriginalWatermarkAndLastReceipt",
            "LeaveBeforeJoinAndOldCleanupNeverResurrectOrDeleteReplacement",
            "ExhaustedGenerationsRequireFreshAuthenticatedLinkAndNeverWrap",
        ):
            with self.subTest(test=test):
                name = "ChatChannelsTest." + test
                self.names.remove(name)
                (self.output / "gtest" / (name + ".xml")).unlink(missing_ok=True)
                self.assertEqual(self.run_report(), 1)
                self.assertTrue(any("代次" in error for error in self.errors))
                self.names.add(name)

    def test_missing_zero_value_metric_fails(self):
        sample = self.case_dir(self.slow) / "metrics-chat.prom"
        sample.write_text(sample.read_text().replace("chat_queue_rejected_total 0\n", ""))
        self.assertEqual(self.run_report(), 1)
        self.assertTrue(any("chat_queue_rejected_total" in error for error in self.errors))

    def test_missing_outcome_series_fails(self):
        sample = self.case_dir(self.login) / "metrics-realm.prom"
        sample.write_text(sample.read_text().replace('realm_chat_send_total{outcome="unknown"} 0\n', ""))
        self.assertEqual(self.run_report(), 1)
        self.assertTrue(any("unknown" in error for error in self.errors))

    def test_each_positive_chat_outcome_needs_its_own_latency(self):
        sample = self.case_dir(self.service) / "metrics-chat.prom"
        sample.write_text(sample.read_text().replace(
            'chat_send_total{outcome="rejected"} 0', 'chat_send_total{outcome="rejected"} 1'
        ))
        self.assertEqual(self.run_report(), 1)
        self.assertTrue(any("chat_send_duration_seconds" in error and "rejected" in error
                            for error in self.errors))

    def test_send_latency_requires_complete_consistent_histograms(self):
        for service, metric in (
            ("chat", "chat_send_duration_seconds"),
            ("realm", "realm_chat_operation_seconds"),
        ):
            sample = self.case_dir(self.login) / f"metrics-{service}.prom"
            original = sample.read_text()
            lines = [line for line in original.splitlines() if line.startswith(metric)]
            for component in ("_count", "_sum", 'le="0.005"', 'le="+Inf"'):
                line = next(row for row in lines if component in row)
                for replacement in ("", line + "\n" + line, line.split()[0] + " -1"):
                    with self.subTest(service=service, component=component, replacement=replacement):
                        sample.write_text(original.replace(line, replacement))
                        errors = []
                        report.metric_evidence(self.output, errors)
                        self.assertTrue(any(metric in error for error in errors), errors)
            for needle, value in (('le="+Inf"', "2"), ('le="0.005"', "2"), ("_count", "1.5")):
                with self.subTest(service=service, needle=needle, value=value):
                    line = next(row for row in lines if needle in row)
                    sample.write_text(original.replace(line, line.split()[0] + " " + value))
                    errors = []
                    report.metric_evidence(self.output, errors)
                    self.assertTrue(any(metric in error for error in errors), errors)
            sample.write_text(original)

    def test_histogram_bucket_cannot_replace_count_or_sum(self):
        sample = self.case_dir(self.service) / "metrics-chat.prom"
        original = sample.read_text()
        metric = "chat_send_duration_seconds"
        for component in ("count", "sum"):
            with self.subTest(component=component):
                line = next(row for row in original.splitlines() if row.startswith(f"{metric}_{component}"))
                bucket = f'{metric}_bucket{{outcome="accepted",le="{component}"}} 1'
                sample.write_text(original.replace(line, bucket))
                errors = []
                report.metric_evidence(self.output, errors)
                self.assertTrue(any(metric in error for error in errors), errors)

    def test_other_cases_cannot_fill_in_for_missing_http_samples(self):
        self.write_evidence()
        for name, filename in (
            (self.login, "metrics-chat.prom"),
            (self.service, "metrics-chat.prom"),
            (self.chat_restart, "metrics-realm-chat-failure.prom"),
            (self.realm_restart, "metrics-chat-realm-restart.prom"),
            (self.dual, "metrics-chat-52103.prom"),
        ):
            with self.subTest(name=name):
                sample = self.case_dir(name) / filename
                original = sample.read_bytes()
                sample.unlink()
                self.assertEqual(self.finish(), 1)
                self.assertTrue(any(sample.parent.name in error for error in self.errors))
                sample.write_bytes(original)

    def test_two_ports_must_capture_different_chat_instances(self):
        root = self.case_dir(self.dual)
        (root / "metrics-chat-53546.prom").write_bytes((root / "metrics-chat-52103.prom").read_bytes())
        self.assertEqual(self.run_report(), 1)
        self.assertTrue(any("chat-dev-02" in error for error in self.errors))

    def test_missing_raw_service_log_fails(self):
        (self.case_dir(self.service) / "chat/process.log").unlink()
        self.assertEqual(self.run_report(), 1)
        self.assertTrue(any("原始服务日志" in error for error in self.errors))

    def test_success_requires_configure_build_and_ctest_logs(self):
        self.write_evidence()
        for log in ("configure.log", "build.log", "ctest.log"):
            with self.subTest(log=log):
                path = self.output / log
                path.unlink()
                self.assertEqual(self.finish(), 1)
                self.assertTrue(any(log in error for error in self.errors))
                path.write_text("complete\n")

    def test_each_service_needs_its_own_nonempty_log(self):
        self.write_evidence()
        root = self.case_dir(self.dual)
        for role in ("entry/queue", "realm/realm", "scene-b/scene", "chat-b/chat"):
            with self.subTest(role=role):
                path = next((root / role).glob("*.jsonl"))
                raw = path.read_bytes()
                path.write_bytes(b"")
                self.assertEqual(self.finish(), 1)
                self.assertTrue(any(role in error for error in self.errors))
                path.write_bytes(raw)

    def test_service_log_requires_events_from_the_named_process(self):
        self.write_evidence()
        root = self.case_dir(self.dual)
        path = next((root / "chat-b/chat").glob("*.jsonl"))
        other = next((root / "chat-a/chat").glob("*.jsonl"))
        for invalid in (b"{", b"null", b"\xff", other.read_bytes()):
            with self.subTest(invalid=invalid):
                path.write_bytes(invalid)
                self.assertEqual(self.finish(), 1)
                self.assertTrue(any("chat-b" in error for error in self.errors))

    def test_tls_saturation_requires_backlog_at_the_production_limit(self):
        self.write_evidence()
        path = next(self.case_dir(self.slow).rglob("*.jsonl"))
        raw = path.read_text()
        for change in (
            {"has_pending_output": False},
            {"max_pending_output_bytes": 4096},
            {"payload_bytes": 1048576},
        ):
            with self.subTest(change=change):
                event = json.loads(raw)
                event["attributes"].update(change)
                path.write_text(json.dumps(event))
                self.assertEqual(self.finish(), 1)
                self.assertTrue(any("outbound_queue_rejected" in error for error in self.errors))

    def test_missing_cleanup_property_fails(self):
        name = report.MATRIX["Realm SIGKILL 与同名重启"][0]
        del self.props[name]["cleanup_verification"]
        self.assertEqual(self.run_report(), 1)
        self.assertTrue(any("回收证明" in error for error in self.errors))

    def test_raw_properties_cannot_be_blank_or_replaced_by_junit(self):
        for name, key in (
            (self.login, "database_verification"),
            (self.chat_restart, "fault_matrix_verification"),
            (self.realm_restart, "metrics_verification"),
            (self.dual, "chat_topology_verification"),
            (self.slow, "fault_matrix_verification"),
        ):
            with self.subTest(name=name, key=key):
                self.props[name][key] = " "
                self.write_evidence()
                junit = self.output / "results.xml"
                document = ET.parse(junit)
                case = document.find(f"testcase[@name='{name}']")
                props = ET.SubElement(case, "properties")
                ET.SubElement(props, "property", name=key, value="passed")
                document.write(junit)
                self.assertEqual(self.finish(), 1)
                self.assertTrue(any(name in error for error in self.errors))
                self.props[name][key] = "verified"

    def test_skipped_case_fails(self):
        self.skipped.add(report.MATRIX["参考客户端通知缓存溢出"][0])
        self.assertEqual(self.run_report(), 1)
        self.assertTrue(any("失败或跳过" in error for error in self.errors))

    def test_source_change_fails(self):
        metadata = self.output / "metadata.json"
        value = json.loads(metadata.read_text())
        value["revision"] = "stale"
        metadata.write_text(json.dumps(value))
        self.assertEqual(self.run_report(), 1)
        self.assertTrue(any("源码或工作树变化" in error for error in self.errors))

    def test_content_change_in_untracked_non_ascii_source_fails(self):
        source = self.root / "聊天用例.cpp"
        self.addCleanup(source.unlink)
        source.write_text("int before;\n")
        report.freeze(self.root, self.output, "contract")
        source.write_text("int after;\n")
        self.assertEqual(self.run_report(), 1)
        self.assertIn("验收期间源码或工作树变化", self.errors)

    def test_frozen_configuration_must_be_complete(self):
        metadata = self.output / "metadata.json"
        value = json.loads(metadata.read_text())
        del value["configuration_sha256"]["configs/main.config"]
        metadata.write_text(json.dumps(value))
        self.assertEqual(self.run_report(), 1)
        self.assertTrue(any("配置" in error for error in self.errors))

    def test_broken_freeze_yields_failure_report_and_preserves_invalid_bytes(self):
        self.write_evidence()
        metadata = self.output / "metadata.json"
        invalid = b'{"revision":"bad\xff'
        metadata.write_bytes(invalid)
        self.assertEqual(self.finish(), 1)
        self.assertEqual(self.metadata["result"], "failed")
        self.assertIn("metadata.json", (self.output / "report.md").read_text())
        self.assertEqual((self.output / "metadata.invalid.json").read_bytes(), invalid)

    def test_configure_failure_is_archived(self):
        fallback = self.output / "configure-failure"
        environment = os.environ.copy()
        environment.pop("COPYFILE_DISABLE", None)
        environment["REALMMESH_CHAT_ACCEPTANCE_FALLBACK_DIRECTORY"] = str(
            fallback
        )
        result = subprocess.run(
            [
                str(ROOT / "scripts/run-chat-acceptance.sh"),
                "--preset",
                "chat-contract-missing-preset",
                "--jobs",
                "1",
            ],
            cwd=ROOT,
            env=environment,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=False,
        )
        self.assertNotEqual(result.returncode, 0)
        archives = list(fallback.glob("*.tar.gz"))
        self.assertEqual(len(archives), 1)
        archive = archives[0]
        checksum = Path(str(archive) + ".sha256")
        self.assertEqual(
            checksum.read_text().split(),
            [hashlib.sha256(archive.read_bytes()).hexdigest(), archive.name],
        )
        reports = list(fallback.glob("*/report.md"))
        self.assertEqual(len(reports), 1)
        self.assertIn("configure-failed", reports[0].read_text())
        run = reports[0].parent
        files = ("metadata.json", "report.md", "configure.log")
        with tarfile.open(archive) as evidence:
            self.assertCountEqual(
                evidence.getnames(),
                [run.name, *(f"{run.name}/{name}" for name in files)],
            )
            self.assertTrue(evidence.getmember(run.name).isdir())
            for name in files:
                member = evidence.getmember(f"{run.name}/{name}")
                self.assertTrue(member.isfile())
                self.assertEqual(evidence.extractfile(member).read(), (run / name).read_bytes())


if __name__ == "__main__":
    unittest.main()
