import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


TOOL = Path(sys.argv.pop(1)) / "tools/loadgen/m5_plan.py"


class M5PlanTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.work = Path(temp.name)
        self.tool = self.work / "tools/loadgen/m5_plan.py"
        self.tool.parent.mkdir(parents=True)
        shutil.copyfile(TOOL, self.tool)
        for args in [["init", "-q"], ["add", "tools"],
                     ["-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid",
                      "-c", "commit.gpgSign=false", "commit", "-qm", "fixture"]]:
            subprocess.run(["git", "-C", self.work, *args], check=True, timeout=10)
        self.plan = self.work / "plan.json"
        self.config = self.work / "config.json"
        self.config.write_text('{"opaque_field": "not_reported"}')
        self.inputs = ["--input", f"config={self.config}"]

    def invoke(self, *args, expected=0):
        result = subprocess.run([sys.executable, self.tool, *args], text=True,
                                capture_output=True, timeout=10)
        self.assertEqual(result.returncode, expected, result.stderr or result.stdout)
        return result.stdout.strip()

    def freeze(self, *args, expected=0):
        return self.invoke("freeze", "--run-id", "local-1", "--robots", "7",
                           "--shards", "3", "--account-start", "100",
                           "--output", self.plan, *self.inputs, *args, expected=expected)

    def test_freeze_balances_disjoint_account_ranges_without_copying_inputs(self):
        digest = self.freeze()
        raw = self.plan.read_bytes()
        self.assertEqual(digest, hashlib.sha256(raw).hexdigest())
        self.assertNotIn(b"not_reported", raw)
        self.assertNotIn(str(self.work).encode(), raw)
        plan = json.loads(raw)
        self.assertEqual(plan["scope"], "offline-preparation")
        self.assertEqual(plan["shards"], [
            {"shard_id": 0, "account_start": 100, "robots": 3},
            {"shard_id": 1, "account_start": 103, "robots": 2},
            {"shard_id": 2, "account_start": 105, "robots": 2},
        ])
        self.assertEqual(plan["inputs"]["config"],
                         hashlib.sha256(self.config.read_bytes()).hexdigest())
        self.freeze(expected=2)
        self.assertEqual(self.plan.read_bytes(), raw)

    def test_rejects_invalid_identity_ranges_and_hold_parameters(self):
        for field, value in [("robots", "0"), ("shards", "0"), ("shards", "8"),
                             ("account-start", "-1"), ("account-start", str(2**64-5)),
                             ("run-id", "mix/two"), ("account-prefix", "mix/two"),
                             ("input", "config=x"),
                             ("ramp-seconds", "20"), ("duration", "0"),
                             ("heartbeat-interval-ms", "0"), ("realm-hold-ms", "-1"),
                             ("concurrency", "0"), ("concurrency", "257"),
                             ("robots", "300001"), ("heartbeat-interval-ms", "10001")]:
            with self.subTest(field=field, value=value):
                self.freeze("--" + field, value, expected=2)
                self.assertFalse(self.plan.exists())
        self.freeze("--concurrency", "2", "--realm-hold-ms", "1200",
                    "--heartbeat-interval-ms", "300")
        self.assertEqual(json.loads(self.plan.read_text())["profile"], {
            "phase": "full", "polling": "client", "concurrency": 2, "account_prefix": "robot",
            "duration_seconds": 20, "ramp_seconds": 0,
            "heartbeat_interval_ms": 300, "realm_hold_ms": 1200})

    def reports(self):
        plan = json.loads(self.plan.read_text())
        paths = []
        for shard in plan["shards"]:
            size = shard["robots"]
            phases = {}
            for name in ("verify", "tickets", "poll", "attach", "handoff",
                         "realm", "heartbeat"):
                phases[name] = {"attempts": size, "failures": 0, "by_kind": {},
                                "p50_ms": 0.25, "p99_ms": 3, "max_ms": 5}
            phases["heartbeat"]["attempts"] = size * 4
            row = {**plan["profile"], **shard, "schema_version": 1,
                   "run_id": "local-1", "completed": size, "failed": 0,
                   "skipped": 0, "realm_entered": size, "unexpected_disconnects": 0,
                   "peak_realm_sessions": size, "last_realm_entry_ms": 421.5,
                   "phases": phases}
            path = self.work / f'{shard["shard_id"]}.json'
            path.write_text(json.dumps(row))
            paths.append(path)
        return paths

    def reconcile(self, digest, reports, expected=0):
        return self.invoke("reconcile", "--manifest", self.plan, "--sha256",
                           digest, *self.inputs, *reports, expected=expected)

    def test_reconciles_shards_in_any_order_and_keeps_the_result_local(self):
        digest = self.freeze()
        reports = self.reports()
        summary = json.loads(self.reconcile(digest, reports[::-1]))
        self.assertEqual(summary["result"], "local_complete")
        self.assertEqual(summary["manifest_sha256"], digest)
        self.assertEqual(summary["shard_sha256"], {
            str(index): hashlib.sha256(report.read_bytes()).hexdigest()
            for index, report in enumerate(reports)})
        self.assertEqual(summary["completed"], 7)
        self.assertEqual(summary["phases"]["heartbeat"]["attempts"], 28)
        self.assertNotIn("p99_ms", summary["phases"]["realm"])
        self.assertNotIn("peak_realm_sessions", summary)
        self.reconcile(digest, reports[:-1], expected=2)
        self.reconcile(digest, [reports[0], *reports[:-1]], expected=2)
        self.reconcile("0" * 64, reports, expected=2)
        self.config.write_text("{}")
        self.reconcile(digest, reports, expected=2)

    def test_million_account_plan_is_offline_and_tracks_its_own_tree(self):
        digest = self.freeze("--robots", "1000000", "--shards", "40",
                             "--duration", "600", "--ramp-seconds", "300",
                             "--realm-hold-ms", "1800000", "--heartbeat-interval-ms", "10000")
        plan = json.loads(self.plan.read_text())
        self.assertEqual(len(plan["shards"]), 40)
        self.assertEqual([row["account_start"] for row in plan["shards"]],
                         list(range(100, 1000100, 25000)))
        self.assertTrue(all(row["robots"] == 25000 for row in plan["shards"]))
        reports = self.reports()
        self.reconcile(digest, reports)
        self.tool.write_text(self.tool.read_text() + "\n")
        self.reconcile(digest, reports, expected=2)

    def test_rejects_invalid_manifest_even_with_matching_digest(self):
        self.freeze()
        reports = self.reports()
        original = self.plan.read_text()
        for case in ("polling", "phase", "robots", "shard_id", "schema_version", "run_id"):
            with self.subTest(case=case):
                plan = json.loads(original)
                if case in ("polling", "phase"):
                    del plan["profile"][case]
                elif case == "shard_id":
                    plan["shards"][0][case] = False
                elif case == "robots":
                    plan[case] = 7.0
                elif case == "schema_version":
                    plan[case] = True
                else:
                    plan["profile"]["run_id"] = plan["run_id"]
                    plan["run_id"] = "not a run id"
                self.plan.write_text(json.dumps(plan))
                digest = hashlib.sha256(self.plan.read_bytes()).hexdigest()
                self.reconcile(digest, reports, expected=2)

    def test_rejects_cross_run_ranges_and_inconsistent_telemetry(self):
        digest = self.freeze()
        paths = self.reports()
        original = paths[0].read_text()
        for field, value in [
            ("run_id", "another"), ("account_prefix", "other"), ("account_start", 99), ("robots", 2),
            ("polling", "pressure"), ("realm_hold_ms", 1), ("completed", 4),
            ("failed", -1), ("skipped", False), ("realm_entered", 1),
            ("unexpected_disconnects", 1), ("peak_realm_sessions", 1),
            ("unknown", "not-reported"), ("phases.extra", {}),
            ("phases.realm.unknown", {}), ("phases.heartbeat.by_kind", []),
            ("last_realm_entry_ms", float("nan")), ("last_realm_entry_ms", 24000),
            ("phases.verify.attempts", 0), ("phases.heartbeat.attempts", 3),
            ("phases.heartbeat.attempts", 0), ("phases.realm.by_kind", {"bad": 0}),
            ("phases.realm.failures", 1), ("phases.poll.by_kind", {"rejected": 1}),
            ("phases.handoff.max_ms", 0), ("phases.attach.p99_ms", float("inf")),
        ]:
            with self.subTest(field=field):
                row = json.loads(original)
                target = row
                *parents, key = field.split(".")
                for parent in parents:
                    target = target[parent]
                target[key] = value
                paths[0].write_text(json.dumps(row))
                self.reconcile(digest, paths, expected=2)
        paths[0].write_text('{"shard_id": 2,' + original[1:])
        self.reconcile(digest, paths, expected=2)

    def test_skipped_account_cannot_be_counted_as_disconnected(self):
        digest = self.freeze()
        paths = self.reports()
        row = json.loads(paths[0].read_text())
        row.update(completed=2, skipped=1, unexpected_disconnects=1)
        row["phases"]["heartbeat"].update(failures=1, by_kind={"realm_timeout": 1})
        paths[0].write_text(json.dumps(row))
        self.reconcile(digest, paths, expected=2)

    def test_fully_skipped_shard_has_no_phase_attempts(self):
        digest = self.freeze()
        paths = self.reports()
        row = json.loads(paths[0].read_text())
        row.update(completed=0, skipped=3, realm_entered=0,
                   peak_realm_sessions=0, last_realm_entry_ms=0)
        for phase in row["phases"].values():
            phase.update(attempts=0, p50_ms=0, p99_ms=0, max_ms=0)
        paths[0].write_text(json.dumps(row))
        summary = json.loads(self.reconcile(digest, paths, expected=1))
        self.assertEqual(summary["skipped"], 3)
        row["phases"]["verify"].update(attempts=1, p50_ms=1, p99_ms=1, max_ms=1)
        paths[0].write_text(json.dumps(row))
        self.reconcile(digest, paths, expected=2)

    def test_reports_disconnections_and_skips_without_claiming_complete(self):
        digest = self.freeze()
        paths = self.reports()
        row = json.loads(paths[0].read_text())
        row.update(completed=1, failed=1, skipped=1, realm_entered=2,
                   peak_realm_sessions=2, unexpected_disconnects=1)
        row["phases"]["realm"]["attempts"] = 2
        row["phases"]["heartbeat"].update(failures=1, by_kind={"realm_timeout": 1})
        paths[0].write_text(json.dumps(row))
        summary = json.loads(self.reconcile(digest, paths, expected=1))
        self.assertEqual(summary["result"], "local_incomplete")
        self.assertEqual(summary["completed"], 5)
        self.assertEqual(summary["skipped"], 1)
        self.assertEqual(summary["unexpected_disconnects"], 1)
        self.assertEqual(summary["phases"]["heartbeat"]["failures"], 1)
        self.assertEqual(summary["phases"]["heartbeat"]["by_kind"], {"realm_timeout": 1})


if __name__ == "__main__":
    unittest.main()
