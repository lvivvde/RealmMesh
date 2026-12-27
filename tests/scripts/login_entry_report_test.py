import sys
import unittest
from pathlib import Path


sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "loadgen"))
import entry_report
import m5_plan


class EntryReportTest(unittest.TestCase):
    def setUp(self):
        profile = {"phase": "full", "polling": "client", "account_prefix": "robot",
                   "concurrency": 1, "ramp_seconds": 0, "duration_seconds": 20,
                   "realm_hold_ms": 1000, "heartbeat_interval_ms": 500}
        self.plan = {"run_id": "entry", "robots": 2, "profile": profile,
                     "shards": m5_plan.split_accounts(0, 2, 2),
                     "release_step": 3000, "gateway_fetch_capacity": 1000}
        self.shards = [
            {"schema_version": 1, "run_id": "entry", **profile, **shard,
             "completed": 1, "failed": 0, "skipped": 0, "realm_entered": 1,
             "peak_realm_sessions": 1, "last_realm_entry_ms": 1000,
             "unexpected_disconnects": 0, "phases": {
                 phase: {"attempts": 2 if phase == "heartbeat" else 1, "failures": 0,
                         "p50_ms": 5, "p99_ms": 10, "max_ms": 10, "by_kind": {}}
                 for phase in m5_plan.PHASES}} for shard in self.plan["shards"]]
        self.timeline = [
            dict(seconds=i / 2, verified=2 if i >= 1 else 0, issued=2 if i >= 1 else 0,
                 released=2 if i >= 2 else 0, batches=int(i >= 2), blocked=0,
                 reserved=2 if i >= 2 else 0, fetched=2 if i >= 2 else 0,
                 handoffs=2 if i >= 2 else 0, entries=2 if i >= 3 else 0,
                 active=int(3 <= i < 5), heartbeats=4 if i >= 5 else 0,
                 throttled=0, fetch_retries=0, pending=0, fetching=0, handed_off=0,
                 queued=2 if i == 1 else 0, in_flight=0)
            for i in range(7)]

    def summary(self):
        return entry_report.summarize(self.plan, self.shards, self.timeline)

    def test_rate_ends_at_observed_realm_entry_and_peak_comes_from_server(self):
        result = self.summary()
        self.assertEqual(result["status"], "complete")
        self.assertAlmostEqual(result["entries_per_second"], 2 / 1.5)
        self.assertEqual(result["released_per_second"], 2)
        self.assertEqual(result["issued_per_second"], 4)
        self.assertEqual(result["peak_active"], 1)
        self.assertEqual(result["completed"], 2)

    def test_missing_or_reused_shards_cannot_be_aggregated(self):
        self.shards.pop()
        with self.assertRaises(ValueError):
            self.summary()
        self.shards.append(self.shards[0])
        with self.assertRaises(ValueError):
            self.summary()

    def test_simultaneous_hold_counts_only_successive_full_samples(self):
        self.assertEqual(self.summary()["all_online_observed_s"], 0)
        self.timeline[3]["active"] = 2
        self.assertEqual(self.summary()["all_online_observed_s"], 0)
        self.timeline[4]["active"] = 2
        self.timeline.insert(3, {**self.timeline[3], "seconds": 1.25, "active": 1})
        self.timeline.insert(-1, {**self.timeline[-2], "seconds": 2.75, "active": 2})
        self.timeline[-1]["seconds"] = 3.5
        result = self.summary()
        self.assertEqual(result["all_online_observed_s"], 0.5)
        self.assertEqual(result["maximum_sample_gap_ms"], 750)

    def test_active_sessions_require_observed_realm_entries(self):
        self.timeline[2]["active"] = 1
        with self.assertRaisesRegex(ValueError, "active"):
            self.summary()

    def test_rejects_one_misaligned_queue_sample_even_when_all_clients_complete(self):
        self.timeline.insert(1, {**self.timeline[1], "seconds": 0.25, "issued": 1, "queued": 1})
        self.assertEqual(self.summary()["status"], "complete")
        for index, field, offset, error in (
                (2, "queued", -1, "inconsistent queue length"),
                (2, "batches", 1, "release batch does not match"),
                (3, "batches", -1, "release batch does not match")):
            with self.subTest(index=index, field=field, offset=offset):
                timeline = self.timeline.copy()
                timeline[index] = {**timeline[index], field: timeline[index + offset][field]}
                with self.assertRaisesRegex(ValueError, error):
                    entry_report.summarize(self.plan, self.shards, timeline)

    def test_rejects_false_success_from_missing_or_inconsistent_server_metrics(self):
        for change in ({"entries": 1}, {"verified": 1}, {"handoffs": 1},
                       {"heartbeats": 5}, {"active": 1}, {"fetching": 1},
                       {"in_flight": 1}, {"blocked": 1}, {"queued": 1},
                       {"batches": 2}, {"seconds": 2.5}, {"seconds": float("nan")}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                entry_report.summarize(self.plan, self.shards, [
                    *self.timeline[:-1], {**self.timeline[-1], **change}])
        del self.timeline[2]["entries"]
        with self.assertRaises(ValueError):
            self.summary()

    def test_rejects_wrong_batch_limit_counter_reset_and_gaps(self):
        self.plan["gateway_fetch_capacity"] = 1
        with self.assertRaises(ValueError):
            self.summary()
        self.plan["gateway_fetch_capacity"] = 1000
        self.timeline[3]["issued"] = 0
        with self.assertRaises(ValueError):
            self.summary()
        self.timeline[3]["issued"] = 2
        del self.timeline[1:4]
        with self.assertRaises(ValueError):
            self.summary()

    def test_incomplete_heartbeat_totals_allow_only_possible_lost_replies(self):
        second = self.shards[1]
        second.update(completed=0, failed=1, unexpected_disconnects=1)
        second["phases"]["heartbeat"].update(failures=1, by_kind={"realm_timeout": 1})
        for count in (3, 4, 2, 5):
            with self.subTest(heartbeats=count):
                for row in self.timeline[-2:]:
                    row["heartbeats"] = count
                if count in (3, 4):
                    self.assertEqual(self.summary()["status"], "incomplete")
                else:
                    with self.assertRaisesRegex(ValueError, "client/server discrepancy"):
                        self.summary()

    def test_server_entries_cannot_exceed_realm_attempts_after_timeout(self):
        second = self.shards[1]
        second.update(completed=0, failed=1, realm_entered=0,
                      peak_realm_sessions=0, last_realm_entry_ms=0)
        second["phases"]["heartbeat"].update(attempts=0, p50_ms=0, p99_ms=0, max_ms=0)
        for row in self.timeline[-2:]:
            row["heartbeats"] = 2
        realm = second["phases"]["realm"]
        realm.update(failures=1, by_kind={"realm_timeout": 1})
        self.assertEqual(self.summary()["status"], "incomplete")
        realm.update(attempts=0, failures=0, by_kind={}, p50_ms=0, p99_ms=0, max_ms=0)
        with self.assertRaisesRegex(ValueError, "client/server discrepancy"):
            self.summary()

    def test_shard_without_realm_entry_cannot_send_heartbeats(self):
        second = self.shards[1]
        second.update(completed=0, failed=1, realm_entered=0,
                      peak_realm_sessions=0, last_realm_entry_ms=0)
        second["phases"]["realm"].update(failures=1, by_kind={"realm_timeout": 1})
        with self.assertRaisesRegex(ValueError, "heartbeat count mismatch"):
            self.summary()

    def test_keeps_a_throttled_run_without_turning_it_into_a_pass(self):
        second = self.shards[1]
        second.update(completed=0, failed=1, realm_entered=0,
                      peak_realm_sessions=0, last_realm_entry_ms=0)
        second["phases"]["attach"].update(failures=1, by_kind={"attach_rejected": 1})
        for phase in ("handoff", "realm", "heartbeat"):
            second["phases"][phase].update(attempts=0, p50_ms=0, p99_ms=0, max_ms=0)
        for sample in self.timeline[2:]:
            sample.update(reserved=1, fetched=1, handoffs=1, throttled=1)
            sample["entries"] //= 2
            sample["heartbeats"] //= 2
        result = self.summary()
        self.assertEqual(result["status"], "incomplete")
        self.assertEqual(result["phases"]["attach"]["failures"], 1)
        self.assertEqual(result["peak_active"], 1)
        self.assertEqual(result["completed"], 1)

    def test_requires_real_account_budget_release_and_consumption_evidence(self):
        cpu = dict(login_verify=1.5, queue=0, gateway=1, realm=1, mongod=0.1)
        proof = {
            "cpu_seconds": cpu,
            "accounts": {"primary": True, "total": 2, "verified": 2, "distinct": 2},
            "budgets": {"gateway": {"conn_free": 3, "fetch_free": 1000}, "realm": {"conn_free": 5}},
            "bootstrap": [{"member": str(i), "cluster": "7"} for i in range(3)],
            "store": {"issued": 2, "released": 2, "revision": 7, "voters": [
                {"hash": 42, "hash_revision": 7, "mappings": 2, "member": str(i), "cluster": "7"}
                for i in range(3)]},
            "consumption": {"consumed": 2, "reserved": 0},
            "release_batches": [{"first_number": 1, "last_number": 2, "released_at": 123}],
        }
        plan = {**self.plan, "members": 3}
        entry_report.verify_evidence(plan, self.summary(), proof)
        for invalid in (None, {}, dict(cpu, extra=0), dict(cpu, realm=-1),
                        dict(cpu, login_verify=True), dict(cpu, queue=float("inf"))):
            with self.subTest(cpu=invalid), self.assertRaisesRegex(ValueError, "CPU"):
                entry_report.verify_evidence(plan, self.summary(), {**proof, "cpu_seconds": invalid})
        for change in ({"accounts": {**proof["accounts"], "distinct": 1}},
                       {"budgets": {"gateway": {"fetch_free": 1}}},
                       {"bootstrap": [{"member": str(i), "cluster": "8"} for i in range(3)]},
                       {"consumption": {"consumed": 1, "reserved": 1}},
                       {"consumption": {"consumed": 2, "reserved": -1}},
                       {"release_batches": []}, {"store": {**proof["store"], "revision": 8}}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                entry_report.verify_evidence(plan, self.summary(), {**proof, **change})
        proof["store"]["voters"][0]["hash"] = 43
        with self.assertRaises(ValueError):
            entry_report.verify_evidence(plan, self.summary(), proof)

    def test_exposes_pre_deadline_watermarks_and_rejects_inconsistent_queue_accounting(self):
        self.plan["profile"]["duration_seconds"] = 1
        for shard in self.shards:
            shard["duration_seconds"] = 1
        result = self.summary()
        self.assertEqual(result["by_deadline"]["handoffs"], 2)
        self.assertEqual(result["by_deadline"]["entries"], 0)
        self.timeline[1]["queued"] = 1
        with self.assertRaises(ValueError):
            self.summary()


if __name__ == "__main__":
    unittest.main()
