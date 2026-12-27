import base64
import importlib.util
import io
import json
import sys
import tempfile
import unittest
from copy import deepcopy
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest.mock import Mock, patch

from login_entry_fixture import Services
from queue_etcd_observer import observe


ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "login_entry_acceptance", ROOT / "scripts" / "run-login-entry-acceptance.py")
driver = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(driver)
BUILD = sys.argv.pop(1)


class LoginEntryAcceptanceTest(unittest.TestCase):
    def test_aborted_measurement_only_records_confirmed_remote_cleanup(self):
        for cleaned in (True, False):
            with self.subTest(cleaned=cleaned), tempfile.TemporaryDirectory(dir=BUILD) as folder, \
                    patch.object(driver, "Cluster") as backend, patch.object(driver, "Services") as services, \
                    patch.object(driver, "measure", side_effect=ValueError("gateway not ready")) as measure, \
                    redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
                args = driver.arguments(["--output-dir", folder])
                cluster = backend.return_value.__enter__.return_value
                cluster.members = [Mock(member_id="11")]
                cluster.quorum.return_value = [{"leader": "11"}]
                cluster.topology = {"location": "remote"}
                services.return_value.start.return_value = {}

                def close(*args):
                    if cleaned:
                        cluster.topology["cleanup_confirmed"] = True

                backend.return_value.__exit__.side_effect = close
                result = driver.scenario(args, 1)
                self.assertEqual(result, {"status": "invalid", "error": "gateway not ready"})
                measure.assert_called_once()
                proof = json.loads((Path(folder) / "round-1/proof.json").read_text())
                self.assertEqual(proof["topology"], cluster.topology)
                self.assertNotIn("store", proof)

    def test_record_configured_build_type_without_guessing_from_directory_names(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as directory:
            build = Path(directory)
            cache = build / "CMakeCache.txt"
            for value, expected in (("CMAKE_BUILD_TYPE:STRING=Debug", "Debug"),
                                    ("CMAKE_BUILD_TYPE:STRING=Release", "Release"),
                                    ("CMAKE_BUILD_TYPE:STRING=", "unknown"),
                                    ("CMAKE_CXX_FLAGS_RELEASE:STRING=-O3", "unknown")):
                with self.subTest(cache=value):
                    cache.write_text(value + "\n")
                    self.assertEqual(driver.cmake_build_type(build), expected)

    def test_pressure_uses_unique_accounts_and_the_reduced_m2_window(self):
        args = driver.arguments(["--profile", "pressure"])
        self.assertEqual((args.robots, args.shards * args.concurrency, args.duration, args.rounds),
                         (250, 64, 25, 3))
        self.assertEqual(len({driver.plan_for(args)["run_id"] for _ in range(2)}), 2)
        self.assertEqual(driver.plan_for(args)["shard_start_interval_ms"], 0)

    def test_staggered_shards_must_fit_inside_the_grant_lifetime(self):
        args = driver.arguments(["--shards", "3", "--shard-start-interval-ms", "850"])
        self.assertEqual(driver.plan_for(args)["shard_start_interval_ms"], 850)
        for count, interval in (("2", "-1"), ("1", "300"), ("3", "126500")):
            with self.subTest(shards=count, interval=interval), redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit):
                    driver.arguments(["--shards", count, "--shard-start-interval-ms", interval])

    def test_replay_checks_each_sample_against_launched_accounts(self):
        shards = [dict(robots=n, completed=n, realm_entered=n, last_realm_entry_ms=500)
                  for n in (2, 1)]
        plan = dict(shards=shards, shard_start_interval_ms=500, profile={"realm_hold_ms": 1000})
        proof = dict(shard_start_seconds=[0, 1], started_all_shards_seconds=1.1)
        timeline = [dict(seconds=0.9, issued=2, entries=2), dict(seconds=3, issued=3, entries=3)]
        result = driver.launch_metrics(plan, proof, shards, timeline)
        self.assertEqual(result["max_shard_start_delay_ms"], 500)
        for field in ("issued", "entries"):
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, "shard start"):
                driver.launch_metrics(plan, proof, shards, [{**timeline[0], field: 3}, timeline[1]])

    def test_replay_bounds_shard_entry_and_hold_by_global_elapsed_time(self):
        shard = dict(robots=2, realm_entered=2, completed=2, last_realm_entry_ms=1500)
        plan = dict(shards=[shard], shard_start_interval_ms=0, profile={"realm_hold_ms": 1000})
        proof = dict(shard_start_seconds=[1], started_all_shards_seconds=1.1)

        def replay(elapsed, completed):
            timeline = [dict(seconds=elapsed, issued=2, entries=2)]
            driver.launch_metrics(plan, proof, [dict(shard, completed=completed)], timeline)

        replay(3.4999, 2)
        replay(2.5, 1)
        replay(2.5, 0)
        for elapsed, completed in ((2.4, 0), (2.4, 1), (3.4, 2)):
            with self.subTest(n=completed), self.assertRaisesRegex(ValueError, "shard start"):
                replay(elapsed, completed)
        shard["last_realm_entry_ms"] = 100
        with self.assertRaisesRegex(ValueError, "shard start"):
            replay(1.9, 1)

    def test_replay_checks_elected_leader_voter_progress_and_remote_disks(self):
        hashes = {"etcd": "e" * 64, "worker": "f" * 64}
        plan = {"members": 3, "topology": "remote", "mutual_tls": True, "voter_sha256": hashes}
        hosts = [dict(hashes, boot=str(i) * 64, device="/dev/vda1", filesystem="ext4") for i in range(3)]
        nodes = [dict(name=f"voter{i}", member=str(i + 1), cluster="8", version="3.6.14",
                      leader="2", term=3, revision=5, applied=7, index=7) for i in range(3)]
        proof = {"topology": {"location": "remote", "mutual_tls": True, "hosts": hosts,
                              "cleanup_confirmed": True, "controller_boot": "c" * 64},
                 "bootstrap": nodes, "store": {"revision": 6, "voters": [
                    dict(n, term=4, leader="3", revision=6, applied=9, index=9) for n in nodes]}}
        driver.verify_cluster(plan, proof)
        for stage, changes in (("bootstrap", {"revision": 7}), ("bootstrap", {"term": 5}),
                               ("store", {"term": 3}), ("store", {"applied": 6})):
            changed = deepcopy(proof)
            records = changed["bootstrap"] if stage == "bootstrap" else changed["store"]["voters"]
            for record in records:
                record.update(changes)
            with self.subTest(stage=stage, changes=changes), self.assertRaises(ValueError):
                driver.verify_cluster(plan, changed)
        for key, value in (("leader", "0"), ("term", 3), ("revision", 5), ("applied", 10),
                           ("member", "99"), ("name", "voter0")):
            changed = deepcopy(proof)
            changed["store"]["voters"][1][key] = value
            with self.subTest(key=key), self.assertRaises(ValueError):
                driver.verify_cluster(plan, changed)
        for key, value in (("boot", "c" * 64), ("filesystem", "tmpfs"), ("device", "/dev/zram0"),
                           ("worker", "a" * 64), ("etcd", "b" * 64)):
            changed = deepcopy(proof)
            for node in changed["topology"]["hosts"]:
                node[key] = value
            with self.subTest(key=key), self.assertRaises(ValueError):
                driver.verify_cluster(plan, changed)

    def test_offline_recheck_returns_invalid_on_missing_data_without_starting_services(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as folder, redirect_stdout(io.StringIO()) as output:
            self.assertEqual(driver.main(["--reconcile", folder]), 2)
            self.assertEqual(json.loads(output.getvalue())["status"], "invalid")
            self.assertFalse(list(Path(folder).iterdir()))

    def test_lost_commit_response_uses_readback_without_resubmitting_the_write(self):
        events = []
        readback = []

        def deliver(path, request, response):
            if path != "/v3/kv/txn":
                return True
            if request.get("compare"):
                events.append(("write", response.get("succeeded")))
                readback.extend(request["failure"])
                return len(events) != 1
            events.append(("read", request == {"success": readback}))
            return True

        def observed_services(args, cluster, leader, stack):
            services = Services(args, cluster, leader, stack)
            proxy = observe(stack, leader, deliver)
            config = services.config / "services/queue.lua"
            endpoint = f"https://127.0.0.1:{proxy.server_address[1]}"
            config.write_text(config.read_text().replace(leader.client, endpoint))
            return services

        with tempfile.TemporaryDirectory(dir=BUILD) as folder, patch.object(driver, "Services", observed_services):
            self.assertEqual(driver.main(["--build-dir", BUILD, "--output-dir", folder,
                                          "--skip-build", "--tls", "--robots", "1",
                                          "--shards", "1", "--concurrency", "1"]), 0)
            self.assertEqual(events, [("write", True), ("read", True)])
            self.assertEqual(len(readback), 2)
            result = driver.reconcile(Path(folder) / "round-1")
            self.assertEqual((result["issued"], result["completed"]), (1, 1))
            self.assertEqual(result["phases"]["tickets"]["attempts"], 1)

    def run_observed_discovery(self, deliver):
        def observed_services(args, cluster, leader, stack):
            services = Services(args, cluster, leader, stack)
            proxy = observe(stack, leader, lambda *event: deliver(leader, *event))
            config = services.config / "common/discovery.lua"
            endpoint = f"https://127.0.0.1:{proxy.server_address[1]}"
            config.write_text(config.read_text().replace(leader.client, endpoint))
            return services

        with tempfile.TemporaryDirectory(dir=BUILD) as folder, patch.object(driver, "Services", observed_services):
            self.assertEqual(driver.main(["--build-dir", BUILD, "--output-dir", folder,
                                          "--skip-build", "--tls", "--robots", "2",
                                          "--shards", "1", "--concurrency", "1"]), 0)
            return driver.reconcile(Path(folder) / "round-1")

    def test_lost_renewal_response_preserves_the_registration_and_budget(self):
        instance = b"/realmmesh/services/gateway/gateway-dev-01"
        budget = b"/realmmesh/budgets/service/gateway/gateway-dev-01/budget"
        migrations = []
        confirmations = []
        revoked = []
        leases = []

        def deliver(voter, path, request, response):
            if path == "/v3/lease/revoke":
                revoked.append(str(request["ID"]))
                if migrations and str(request["ID"]) == str(migrations[0][0]):
                    leases.append(voter.post("lease/timetolive", request))
            if path != "/v3/kv/txn" or not request.get("compare"):
                return True
            guard = request["compare"][0]
            if guard["target"] != "LEASE" or base64.b64decode(guard["key"]) != instance:
                return True
            writes = [item["requestPut"] for item in request.get("success", [])]
            if not writes:
                confirmations.append((guard["lease"], response.get("succeeded"), tuple(revoked)))
                return True
            if len(writes) == 2:
                migrations.append((guard["lease"], writes, response.get("succeeded")))
                if len(migrations) == 1:
                    leases.append(voter.post("lease/timetolive", {"ID": writes[0]["lease"]}))
                return len(migrations) != 1
            return True

        result = self.run_observed_discovery(deliver)
        self.assertEqual(result["completed"], 2)
        self.assertEqual(result["budget_publish_failures"]["gateway"], 0)
        self.assertTrue(migrations)
        previous, writes, committed = migrations[0]
        self.assertIs(committed, True)
        self.assertEqual([base64.b64decode(item["key"]) for item in writes], [instance, budget])
        current = writes[0]["lease"]
        self.assertNotEqual(previous, current)
        self.assertEqual(writes[1]["lease"], current)
        (confirmed, matched, retired), = confirmations
        self.assertEqual(confirmed, current)
        self.assertIs(matched, True)
        self.assertNotIn(current, retired)
        self.assertNotIn(previous, retired)
        self.assertIn(previous, revoked)
        self.assertEqual(sum(item[0] == previous for item in migrations), 1)
        alive, removed = leases
        self.assertEqual(str(alive["ID"]), current)
        self.assertGreaterEqual(int(alive.get("TTL", 0)), 0)
        self.assertEqual(str(removed["ID"]), previous)
        self.assertEqual(int(removed["TTL"]), -1)

    def test_gateway_commits_the_reserved_value_and_lease_without_a_second_range(self):
        operations = []
        transactions = []
        conflicts = []

        def deliver(voter, path, request, response):
            if path == "/v3/kv/range":
                key = request["key"]
            elif path == "/v3/kv/txn" and request.get("compare"):
                key = request["compare"][0]["key"]
            else:
                return True
            if base64.b64decode(key).startswith(b"/realmmesh/admission/consumption/"):
                operations.append(path)
                if path == "/v3/kv/txn":
                    transactions.append((request, response.get("succeeded")))
                    if len(transactions) == 4:
                        replay = voter.post("kv/txn", request)
                        conflicts.append((response["header"]["revision"], replay))
                        response.clear()
                        response.update(replay)
            return True

        result = self.run_observed_discovery(deliver)
        self.assertEqual((result["completed"], result["handoffs"], result["reserved"]), (2, 2, 2))
        self.assertEqual(operations, ["/v3/kv/range", "/v3/kv/txn", "/v3/kv/txn"] * 2)
        for (reserve, reserved), (commit, committed) in (transactions[:2], transactions[2:]):
            self.assertIs(reserved, True)
            self.assertIs(committed, True)
            record = reserve["success"][0]["requestPut"]
            consumed = commit["success"][0]["requestPut"]
            self.assertEqual((record["key"], record["lease"]), (consumed["key"], consumed["lease"]))
            guards = {item["target"]: item for item in commit["compare"]}
            self.assertEqual(guards["VALUE"]["value"], record["value"])
            self.assertEqual(str(guards["LEASE"]["lease"]), str(record["lease"]))
        (revision, replay), = conflicts
        self.assertFalse(replay.get("succeeded", False))
        entry, = replay["responses"][0]["response_range"]["kvs"]
        self.assertEqual(entry["mod_revision"], revision)
        self.assertEqual(entry["value"], transactions[3][0]["success"][0]["requestPut"]["value"])

    def test_full_entry_reconciles_raw_reports_and_rejects_edited_evidence(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as folder:
            self.assertEqual(driver.main(["--build-dir", BUILD, "--output-dir", folder,
                                          "--skip-build", "--tls", "--robots", "6",
                                          "--shard-start-interval-ms", "1200", "--realm-hold-ms", "4000"]), 0)
            logs = Path(folder) / "round-1"
            result = driver.reconcile(logs)
            self.assertEqual(result["completed"], 6)
            self.assertEqual(json.loads((Path(folder) / "summary.json").read_text())["build_type"],
                             driver.cmake_build_type(Path(BUILD)))
            self.assertGreaterEqual(result["heartbeats"], 12)
            self.assertEqual(result["peak_active"], 6)
            self.assertGreater(result["frames"]["realm"]["ticks"], 0)
            self.assertEqual(result["verify_busy"], 0)
            self.assertEqual(result["fetch_failures"], 0)
            self.assertEqual(result["budget_publish_failures"], {"realm": 0, "gateway": 0})
            self.assertEqual(result, json.loads((logs / "result.json").read_text()))
            self.assertGreater(result["all_online_observed_s"], 0)
            self.assertLessEqual(result["maximum_sample_gap_ms"], 1000)
            self.assertGreaterEqual(result["last_shard_started_s"], 1.2)
            self.assertGreaterEqual(result["max_shard_start_delay_ms"], 0)
            self.assertLessEqual(result["gateway_overruns_by_last_entry"],
                                 result["frames"]["gateway"]["overruns"])
            with redirect_stdout(io.StringIO()) as output:
                self.assertEqual(driver.main(["--reconcile", str(logs)]), 0)
                self.assertEqual(result, json.loads(output.getvalue()))
            for name in ("plan.json", "queue.after", "realm.before", "shard-1.json", "timeline.jsonl"):
                path = logs / name
                data = path.read_bytes()
                path.write_bytes(data + b" ")
                with self.subTest(file=name), self.assertRaisesRegex(ValueError, "digest"):
                    driver.reconcile(logs)
                path.write_bytes(data)
            proof_path = logs / "proof.json"
            proof = json.loads(proof_path.read_text())
            for stage in ("bootstrap", "store"):
                damaged = deepcopy(proof)
                records = damaged["bootstrap"] if stage == "bootstrap" else damaged["store"]["voters"]
                records[0]["leader"] = "0"
                proof_path.write_text(json.dumps(damaged))
                with self.subTest(stage=stage), self.assertRaisesRegex(ValueError, "leader"):
                    driver.reconcile(logs)
            self.assertEqual(len(proof["shard_start_seconds"]), 2)
            for starts in ([0], [0, 0.5], [0, -1], [0, 1000], [1.4, 1.2], [0, float("nan")]):
                proof_path.write_text(json.dumps(dict(proof, shard_start_seconds=starts)))
                with self.subTest(starts=starts), self.assertRaisesRegex(ValueError, "shard start"):
                    driver.reconcile(logs)
            late = result["elapsed_seconds"]
            proof_path.write_text(json.dumps(dict(proof, shard_start_seconds=[0, late],
                                                  started_all_shards_seconds=late)))
            with self.assertRaisesRegex(ValueError, "shard start"):
                driver.reconcile(logs)
            self.assertGreaterEqual(proof["budget_lease_revision"], proof["store"]["revision"])
            proof_path.write_text(json.dumps(dict(proof, budget_lease_revision=0)))
            with self.assertRaisesRegex(ValueError, "lease"):
                driver.reconcile(logs)
            proof_path.write_text(json.dumps(proof))
            with (logs / "gateway.log").open("a") as log:
                print(json.dumps({"event_name": "instance_budget_publish_failed",
                                  "service_name": "gateway"}), file=log)
            with self.assertRaisesRegex(ValueError, "publish"):
                driver.reconcile(logs)
            proof["budget_publish_failures"]["gateway"] = 1
            path = logs / "realm.after"
            data = path.read_bytes()
            path.write_bytes(data.replace(b"realm_entries_total 6\n", b"realm_entries_total 5\n"))
            proof["sha256"] = driver.input_digests(logs)
            proof_path.write_text(json.dumps(proof))
            with self.assertRaisesRegex(ValueError, "snapshot"):
                driver.reconcile(logs)
            extra = logs / "shard-2.json"
            extra.write_bytes((logs / "shard-0.json").read_bytes())
            with self.assertRaisesRegex(ValueError, "unexpected shard"):
                driver.reconcile(logs)


if __name__ == "__main__":
    unittest.main()
