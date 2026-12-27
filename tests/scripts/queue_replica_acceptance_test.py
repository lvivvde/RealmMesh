import importlib.util
import io
import json
import os
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest.mock import Mock, patch


ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "queue_replica_acceptance", ROOT / "scripts" / "run-queue-replica-acceptance.py")
driver = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(driver)
import queue_etcd_cluster as etcd
import queue_etcd_remote as remote


def reports(args, low=None):
    results = []
    for size in args.members:
        for tick in args.ticks:
            for number in range(1, args.rounds + 1):
                slow = tick == 20 or (size, tick, number) == low
                results.append({
                    "members": size, "ticks": tick, "round": number,
                    "measurement": {"confirmed_per_second": 1699.9 if slow else 1710.0},
                    "status": "below_target" if slow else "passed",
                })
    return results


class CapacityDecision(unittest.TestCase):
    def setUp(self):
        self.args = driver.arguments(["--profile", "capacity"])

    def test_capacity_uses_all_fresh_connections_in_both_reference_groups(self):
        self.assertEqual(self.args.members, [1, 3])
        self.assertEqual(self.args.ticks, [20, 25])
        self.assertEqual((self.args.rounds, self.args.connections, self.args.depth,
                          self.args.pipeline, self.args.target), (3, 160, 768, 1, 1700))
        groups, status = driver.summarize(self.args, reports(self.args))
        self.assertEqual(status, "passed")
        self.assertEqual([g["status"] for g in groups if g["ticks"] == 20],
                         ["below_target", "below_target"])
        self.assertEqual([(g["members"], g["ticks"]) for g in groups if g["primary"]],
                         [(3, 25)])

    def test_one_primary_miss_cannot_hide_behind_the_median(self):
        groups, status = driver.summarize(self.args, reports(self.args, (3, 25, 2)))
        primary = next(g for g in groups if g["primary"])
        self.assertGreater(primary["median_confirmed_per_second"], 1700)
        self.assertLess(primary["minimum_confirmed_per_second"], 1700)
        self.assertEqual(status, "below_target")

    def test_pausing_a_follower_is_not_a_capacity_baseline(self):
        args = driver.arguments(["--profile", "follower"])
        self.assertEqual((args.members, args.ticks, args.rounds, args.connections, args.depth),
                         ([3], [25], 3, 160, 768))
        self.assertEqual(driver.summarize(args, reports(args))[1], "control_only")

    def test_missing_round_or_broken_control_invalidates_comparison(self):
        runs = reports(self.args)
        self.assertEqual(driver.summarize(self.args, runs[1:])[1], "invalid")
        runs[0] = {"members": 1, "ticks": 20, "round": 1, "status": "invalid"}
        self.assertEqual(driver.summarize(self.args, runs)[1], "invalid")

    def test_pipeline_short_samples_and_smoke_cannot_claim_capacity(self):
        for flags, expected in [
            (["--pipeline", "16"], "control_only"),
            (["--connections", "96"], "control_only"),
            (["--depth", "96"], "sample_passed"),
            (["--rounds", "1"], "sample_passed"),
            (["--members", "3"], "sample_passed"),
        ]:
            args = driver.arguments(["--profile", "capacity", *flags])
            self.assertEqual(driver.summarize(args, reports(args))[1], expected)
        smoke = driver.arguments([])
        self.assertEqual(driver.summarize(smoke, reports(smoke))[1], "smoke_passed")

    def test_repeated_round_and_invalid_or_mislabeled_rate_cannot_pass(self):
        cases = reports(self.args)
        cases[1]["round"] = 1
        self.assertEqual(driver.summarize(self.args, cases)[1], "invalid")
        cases = reports(self.args)
        cases[-1]["measurement"]["confirmed_per_second"] = float("nan")
        self.assertEqual(driver.summarize(self.args, cases)[1], "invalid")
        cases[-1]["measurement"]["confirmed_per_second"] = 1699
        self.assertEqual(driver.summarize(self.args, cases)[1], "below_target")

    def test_full_windows_are_separate_from_the_tail_and_match_elapsed_time(self):
        data = {"verified": 42000, "connection": {"count": 42000}, "progress": {"count": 100},
                "seconds": 21.0, "confirmed_per_second": 2000, "released": 30000,
                "confirmed_by_10s": [21500, 18500, 2000]}
        driver.verify_measurement(data, 42000, 1)
        self.assertEqual(data["minimum_full_10s_rate"], 1850)
        for invalid in ({"seconds": 20.0}, {"confirmed_per_second": 2050},
                        {"confirmed_by_10s": [21000, 21000]}, {"released": 42001},
                        {"progress": {"count": 0}}, {"verified": 41000}):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                driver.verify_measurement({**data, **invalid}, 42000, 1)

    def test_rejects_memory_backed_data_directory(self):
        with tempfile.TemporaryDirectory() as folder, patch.object(sys, "platform", "linux"):
            with patch.object(subprocess, "check_output", side_effect=[
                    "Filesystem Blocks\ntmpfs 1024 0\n", "tmpfs\n"]):
                with self.assertRaisesRegex(ValueError, "disk storage"):
                    driver.data_storage(Path(folder))


class QueueReportReplay(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        voter = {"name": "voter0", "member": "11", "leader": "11", "term": 2,
                 "cluster": "12", "index": 5, "applied": 5, "revision": 3}
        endpoint = {"member": "voter0", "health_seconds": 0.5}

        def certificate(revision, count):
            row = dict(voter, revision=revision, mappings=count, hash_revision=revision, hash=123)
            return {"issued": count, "released": count - 1, "revision": revision, "voters": [row]}

        latency = {"p50_ms": 10, "p95_ms": 20, "p99_ms": 30, "max_ms": 40}
        measurement = {"verified": 2, "connection": dict(latency, count=2), "progress": dict(latency, count=1),
                       "cpu_seconds": {"queue": 0.04, "voter0": 0.01}, "client_cpu_seconds": 0.02,
                       "queue_cpu_ms_per_thousand": 20000, "voters_cpu_ms_per_thousand": 5000,
                       "seconds": 0.5, "confirmed_per_second": 4, "confirmed_by_10s": [2],
                       "released": 1, "minimum_full_10s_rate": None}
        args = driver.arguments(["--members", "1", "--connections", "1", "--depth", "2"])
        topology = {"location": "loopback", "mutual_tls": False}
        self.run_data = {"case": "round-1-1v-25hz", "status": "smoke_passed", "members": 1,
                         "ticks": 25, "round": 1, "connections": 1, "depth": 2, "pipeline": 1,
                         "topology": topology, "bootstrap": [voter], "measurement": measurement,
                         "active": endpoint, "after_kill": certificate(4, 2),
                         "cold": dict(endpoint, next=3, admitted=True, exact_replays=2, released=1),
                         "final": certificate(5, 3)}
        settings = {k: getattr(args, k) for k in (
            "members", "ticks", "rounds", "connections", "depth", "pipeline", "target")}
        groups, status = driver.summarize(args, [self.run_data])
        self.report = {"settings": settings, "topology": topology, "profile": args.profile,
                       "recovery_version": 2,
                       "sha256": {Path(driver.__file__).name: driver.digest(Path(driver.__file__))},
                       "storage": {"unsafe_no_fsync": False, "filesystem": "ext4", "device": "/dev/test"},
                       "runs": [self.run_data], "status": status, "groups": groups}
        self.case = self.root / self.run_data["case"]
        self.case.mkdir()

    def replay(self):
        driver.save(self.case / "result.json", self.run_data)
        driver.save(self.root / "summary.json", self.report)
        return driver.reconcile(self.root)

    def test_rebuilds_verdict_from_disk_without_launching_fixtures(self):
        result = self.replay()
        self.assertEqual(result["status"], "smoke_passed")
        with patch.object(driver, "selected_build", side_effect=AssertionError), \
                patch.object(driver, "Cluster", side_effect=AssertionError), \
                redirect_stdout(io.StringIO()) as output:
            self.assertEqual(driver.main(["--reconcile", str(self.root)]), 0)
            self.assertEqual(json.loads(output.getvalue()), result)
            (self.case / "result.json").unlink()
            self.assertEqual(driver.main(["--reconcile", str(self.root)]), 1)

    def test_rejects_edited_results_even_if_the_summary_was_updated(self):
        record = self.run_data
        for part, key, changed in (
                (record["measurement"], "confirmed_by_10s", [1]),
                (record["measurement"], "confirmed_per_second", 1700),
                (record["measurement"], "minimum_full_10s_rate", 4),
                (record["measurement"]["connection"], "p99_ms", 50),
                (record["measurement"], "queue_cpu_ms_per_thousand", 0),
                (record["measurement"]["cpu_seconds"], "voter0", -1),
                (record["after_kill"]["voters"][0], "mappings", 1),
                (record["final"]["voters"][0], "hash_revision", 4),
                (record["cold"], "exact_replays", 1),
                (record["cold"], "released", 0),
                (record, "case", "../another-run"),
                (self.report["settings"], "target", 1),
                (self.report, "status", "passed")):
            with self.subTest(key=key), patch.dict(part, {key: changed}), self.assertRaises(ValueError):
                self.replay()

    def measure_live(self):
        output = Path(tempfile.mkdtemp(dir=self.root))
        args = driver.arguments(["--members", "1", "--connections", "1", "--depth", "2",
                                 "--output-dir", str(output)])
        data = self.run_data

        def measure(result):
            result["measurement"] = data["measurement"]
            return {"samples": [{"token": "first"}, {"token": "second"}], "fresh": ["identity"]}

        with patch.object(driver, "Cluster") as backend, patch.object(driver, "Queue") as service, \
                redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            cluster = backend.return_value.__enter__.return_value
            cluster.members, cluster.topology = [Mock(member_id="11")], data["topology"]
            cluster.quorum.return_value = data["bootstrap"]
            cluster.certify.side_effect = [data["after_kill"], data["final"]]
            service.return_value.cluster = cluster
            service.return_value.start.side_effect = [data["active"], data["cold"]]
            service.return_value.measure.side_effect = measure
            service.return_value.released.return_value = 1
            service.return_value.replay.return_value = 2
            return driver.scenario(args, 1, 25, 1)

    def test_measurement_rejects_regressing_evidence_before_reporting_success(self):
        self.run_data["final"]["voters"][0]["term"] = 1
        result = self.measure_live()
        self.assertEqual(result["status"], "invalid")
        self.assertIn("term", result["error"])

    def test_measurement_checks_costs_before_reporting_success(self):
        self.assertEqual(self.measure_live()["status"], "smoke_passed")
        data = self.run_data["measurement"]
        for part, key, value, error in (
                (data["connection"], "p99_ms", 50, "latency"),
                (data["progress"], "p99_ms", None, "p99_ms"),
                (data, "queue_cpu_ms_per_thousand", 0, "CPU"),
                (data["cpu_seconds"], "voter0", -1, "CPU")):
            with self.subTest(key=key), patch.dict(part):
                if value is None:
                    del part[key]
                else:
                    part[key] = value
                result = self.measure_live()
                self.assertEqual(result["status"], "invalid")
                self.assertIn(error, result["error"])

    def test_a_new_number_requires_a_new_snapshot_revision(self):
        final = self.run_data["final"]
        for revision in (3, 4):
            final["revision"] = revision
            final["voters"][0].update(revision=revision, hash_revision=revision)
            with self.subTest(revision=revision), self.assertRaises(ValueError):
                self.replay()

    def test_rejects_an_inconsistent_round_file_and_unplanned_runs(self):
        self.replay()
        driver.save(self.case / "result.json", dict(self.run_data, status="invalid"))
        with self.assertRaises(ValueError):
            driver.reconcile(self.root)
        self.report["runs"].append(self.run_data)
        with self.assertRaises(ValueError):
            self.replay()

    def three_voters(self, count=2):
        base = self.run_data["bootstrap"][0]
        all_voters = [dict(base, name=f"voter{i}", member=str(11 + i)) for i in range(3)]
        pair = [dict(row, leader="12", term=3) for row in all_voters[1:]]
        recovered = [dict(row, leader="13", term=4) for row in all_voters]

        def certificate(rows, issued):
            return {"issued": issued, "released": 1, "revision": issued + 2,
                    "voters": [dict(v, mappings=issued, revision=issued + 2,
                                    hash_revision=issued + 2, hash=42) for v in rows]}

        self.run_data["measurement"]["verified"] = count
        self.run_data["cold"].update(member="voter1", next=count + 1, exact_replays=count)
        self.run_data.update(
            members=3, bootstrap=all_voters, after_kill=certificate(all_voters, count),
            majority=dict(membership=pair, stopped_leader="voter0", certificate=certificate(pair, count + 2)),
            minority=dict(survivor=dict(pair[0], leader="0"), issue_blocked=True, refused=2, released=1),
            restored=dict(membership=recovered, certificate=certificate(recovered, count + 2),
                          blocked_before_restart=True, released=1, exact_replays=count, next=count + 3,
                          cold={"member": "voter0"}),
            endpoint_loss=dict(stopped="voter0", membership=recovered[1:], rejoined=recovered, released=1,
                               cold={"member": "voter1"}, certificate=certificate(recovered[1:], count + 3),
                               issue_blocked=True, exact_replays=count, next=count + 4),
            final=certificate(recovered, count + 4))

    def test_followers_must_catch_up_before_the_certified_snapshot_without_release_regression(self):
        self.three_voters(4)
        leader, peer, follower = self.run_data["bootstrap"]
        pause = self.run_data["follower_pause"] = {
            "before": follower.copy(), "majority": [leader, peer],
            "paused": dict(revision=3, issued=1, released=0),
            "resuming": dict(revision=4, issued=2, released=1),
            "caught_up": dict(follower, revision=5),
            "after": dict(revision=5, issued=3, released=1),
            "paused_seconds": 0.2, "catchup_seconds": 0.1}
        self.assertEqual(driver.verify_recovery(self.run_data, True), "12")
        for field, key, value in (
                ("before", "revision", 4), ("paused", "released", -1),
                ("caught_up", "name", "voter1"), ("caught_up", "term", 1),
                ("after", "revision", 6), ("after", "released", 2)):
            with self.subTest(field=field, key=key), patch.dict(pause[field], {key: value}), \
                    self.assertRaises(ValueError):
                driver.verify_recovery(self.run_data, True)

    def test_three_voter_replay_checks_loss_of_majority_and_endpoint_recovery(self):
        self.three_voters()
        pair = self.run_data["majority"]["membership"]
        self.assertEqual(driver.verify_recovery(self.run_data, False), "12")
        for part, key, value in (
                ("minority", "refused", 1), ("minority", "issue_blocked", False),
                ("restored", "blocked_before_restart", False), ("endpoint_loss", "next", 5),
                ("endpoint_loss", "cold", {"member": "voter0"}), ("endpoint_loss", "rejoined", pair)):
            with self.subTest(key=key), patch.dict(self.run_data[part], {key: value}), \
                    self.assertRaises(ValueError):
                driver.verify_recovery(self.run_data, False)
        self.run_data["final"]["voters"][0]["hash"] += 1
        with self.assertRaisesRegex(ValueError, "certificate"):
            driver.verify_recovery(self.run_data, False)

    def test_recovery_rejects_term_regression_or_two_leaders_in_a_term(self):
        self.run_data["final"]["voters"][0]["term"] = 1
        with self.assertRaises(ValueError):
            self.replay()
        for change in ({"term": 2}, {"term": 3}, {"leader": "12"}):
            self.three_voters()
            for voter in self.run_data["restored"]["membership"]:
                voter.update(change)
            with self.subTest(change=change), self.assertRaises(ValueError):
                driver.verify_recovery(self.run_data, False)

    def test_leader_loss_uses_the_latest_quorum_even_if_leadership_changed_after_load(self):
        self.three_voters()
        majority = self.run_data["majority"]
        majority["before_stop"] = [dict(row, revision=5) for row in self.run_data["bootstrap"]]
        self.run_data["active"]["member"] = "voter2"
        for row in self.run_data["bootstrap"] + self.run_data["after_kill"]["voters"]:
            row.update(term=1, leader="13")
        self.assertEqual(driver.verify_recovery(self.run_data, False), "12")
        for row in majority["before_stop"]:
            row["leader"] = "13"
        with self.assertRaises(ValueError):
            driver.verify_recovery(self.run_data, False)
        majority.pop("before_stop")
        with self.assertRaises(ValueError):
            driver.verify_recovery(self.run_data, False)

    def test_only_legacy_reports_can_omit_the_last_quorum_before_leader_loss(self):
        self.three_voters()
        self.report["settings"]["members"] = [3]
        self.report["groups"][0]["members"] = 3
        self.run_data["measurement"]["cpu_seconds"].update(voter1=0, voter2=0)
        self.run_data["case"] = "round-1-3v-25hz"
        self.case = self.case.rename(self.root / self.run_data["case"])
        majority = self.run_data["majority"]
        majority["before_stop"] = [dict(row, revision=5) for row in self.run_data["bootstrap"]]
        majority["before_stop"][1]["revision"] = 4
        self.assertEqual(self.replay()["status"], "smoke_passed")
        for revision in (3, 4, 6):
            membership = [dict(row, revision=revision) for row in self.run_data["bootstrap"]]
            with self.subTest(revision=revision), patch.dict(majority, before_stop=membership), \
                    self.assertRaises(ValueError):
                self.replay()
        del majority["before_stop"]
        with self.assertRaises(ValueError):
            self.replay()
        del self.report["recovery_version"]
        with self.assertRaises(ValueError):
            self.replay()
        writer = "5bd0e227a45b481a239c271c67cd719c42101acb8d7b6870a6184523df166ff4"
        self.report["sha256"][Path(driver.__file__).name] = writer
        self.assertEqual(self.replay()["status"], "smoke_passed")

    def test_leaderless_survivor_can_change_term_but_must_rejoin_without_rollback(self):
        self.three_voters()
        survivor = self.run_data["minority"]["survivor"]
        survivor["term"] = 4
        self.assertEqual(driver.verify_recovery(self.run_data, False), "12")
        for term in (2, 5):
            survivor["term"] = term
            with self.subTest(term=term), self.assertRaises(ValueError):
                driver.verify_recovery(self.run_data, False)

    def test_restored_voters_must_agree_with_an_earlier_certificate_at_the_same_revision(self):
        self.three_voters()
        restored = self.run_data["restored"]
        certificate = restored["certificate"]
        for voter in certificate["voters"]:
            voter["hash"] = 43
        with self.assertRaises(ValueError):
            driver.verify_recovery(self.run_data, False)
        for voter in certificate["voters"]:
            voter["hash"] = 42
        outage = self.run_data["endpoint_loss"]
        for row in (certificate, restored, outage, outage["certificate"], self.run_data["final"]):
            row["released"] = 2
        with self.assertRaises(ValueError):
            driver.verify_recovery(self.run_data, False)


class DistributedCapacity(unittest.TestCase):
    def test_remote_verdict_requires_remote_endpoints_and_cleanup(self):
        args = driver.arguments(["--profile", "capacity"])
        args.voters = [{"host": str(i)} for i in range(3)]
        series = reports(args)
        self.assertEqual(driver.summarize(args, series)[1], "invalid")
        for run in series:
            run["topology"] = {
                "location": "remote", "mutual_tls": True, "cleanup_confirmed": True,
                "controller_boot": "a" * 64,
                "hosts": [{"boot": str(i) * 64} for i in range(run["members"])]}
        self.assertEqual(driver.summarize(args, series)[1], "passed")
        for missing in ("cleanup_confirmed", "location", "mutual_tls", "hosts", "controller_boot"):
            old = series[-1]["topology"].pop(missing)
            self.assertEqual(driver.summarize(args, series)[1], "invalid")
            series[-1]["topology"][missing] = old
        series[-1]["topology"]["controller_boot"] = "0" * 64
        self.assertEqual(driver.summarize(args, series)[1], "invalid")

    def test_client_and_raft_networks_can_use_separate_private_addresses(self):
        with tempfile.TemporaryDirectory() as folder:
            config = Path(folder) / "voters.json"
            nodes = [{"host": f"lab-{i}", "address": f"10.0.0.{i}",
                      "peer_address": f"172.18.0.{i}"} for i in range(1, 4)]
            config.write_text(json.dumps(nodes))
            self.assertEqual(remote.load_voters(config), nodes)
            nodes[1]["peer_address"] = nodes[0]["peer_address"]
            config.write_text(json.dumps(nodes))
            with self.assertRaises(ValueError):
                remote.load_voters(config)

    def test_different_addresses_cannot_hide_a_shared_linux_kernel(self):
        nodes = [{"boot": digit * 64, "filesystem": "ext4", "device": "/dev/root",
                  "etcd": "4" * 64, "worker": "5" * 64} for digit in "123"]
        remote.verify_nodes(nodes, "0" * 64, "4" * 64, "5" * 64)
        for change in ({"boot": "0" * 64}, {"boot": "2" * 64}, {"filesystem": "tmpfs"},
                       {"device": "/dev/zram1"}, {"etcd": "1" * 64}, {"worker": "1" * 64}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                remote.verify_nodes([{**nodes[0], **change}, *nodes[1:]],
                                    "0" * 64, "4" * 64, "5" * 64)

    def test_only_distinct_private_voters_can_be_selected(self):
        with tempfile.TemporaryDirectory() as folder:
            config = Path(folder) / "voters.json"
            nodes = [{"host": f"test-{i}", "address": f"10.1.2.{i}"} for i in range(1, 4)]
            config.write_text(json.dumps(nodes))
            args = driver.arguments(["--voters", str(config)])
            self.assertTrue(args.tls)
            self.assertEqual(args.voters, nodes)
            for invalid in (nodes[:2], [*nodes, nodes[0]],
                            [nodes[0], nodes[1], {**nodes[2], "host": "test-1"}],
                            [nodes[0], nodes[1], {**nodes[2], "host": "-V"}],
                            [nodes[0], nodes[1], {**nodes[2], "address": "10.1.2.1"}],
                            [nodes[0], nodes[1], {**nodes[2], "address": "127.0.0.1"}],
                            [nodes[0], nodes[1], {**nodes[2], "address": "192.0.2.1"}]):
                config.write_text(json.dumps(invalid))
                with self.subTest(nodes=invalid), self.assertRaises(ValueError):
                    driver.arguments(["--voters", str(config)])


class FollowerPause(unittest.TestCase):
    def setUp(self):
        self.cluster = Mock()
        self.leader = Mock(member_id="1")
        self.follower = Mock(member_id="2")
        self.peer = Mock(member_id="3")
        self.cluster.members = [self.leader, self.follower, self.peer]
        self.cluster.cluster_id = "9"
        self.follower.child.pid = 42
        self.follower.status.side_effect = [
            {"member": "2", "cluster": "9", "revision": rev, "leader": "1"}
            for rev in [18, 19, 25]]
        self.leader.snapshot.side_effect = [
            (rev, {"next_number": number + 1, "released_number": 50})
            for rev, number in [(18, 250), (19, 260), (25, 620), (26, 700)]]

    def execute(self):
        stopped = Mock(si_pid=42, si_code=os.CLD_STOPPED, si_status=signal.SIGSTOP)
        with patch.object(driver.select, "select", return_value=([], [], [])), \
                patch.object(os, "waitid", return_value=stopped):
            return driver.exercise_follower_pause(
                self.cluster, self.leader, 1000, Mock(), time.monotonic() + 2)

    def test_must_replicate_the_gap_while_issuance_continues(self):
        result = self.execute()
        self.cluster.quorum.assert_called_once_with([self.leader, self.peer])
        self.assertEqual(result["resuming"]["issued"] - result["paused"]["issued"], 360)
        self.assertEqual(result["caught_up"]["revision"], 25)
        self.assertLess(result["after"]["issued"], 1000)
        self.assert_resumed()

    def test_failed_observation_resumes_the_child(self):
        self.cluster.quorum.side_effect = RuntimeError("lost voter")
        with self.assertRaisesRegex(RuntimeError, "lost voter"):
            self.execute()
        self.assert_resumed()

    def test_catch_up_after_load_is_not_recovery_under_load(self):
        self.leader.snapshot.side_effect = [
            (rev, {"next_number": number + 1, "released_number": 50})
            for rev, number in [(18, 250), (19, 260), (25, 620), (26, 1000)]]
        with self.assertRaisesRegex(ValueError, "issuance finished"):
            self.execute()
        self.assert_resumed()

    def test_a_new_leader_must_not_be_suspended_as_a_follower(self):
        self.follower.status.side_effect = [
            {"member": "2", "cluster": "9", "revision": 18, "leader": "2"}]
        with self.assertRaisesRegex(ValueError, "unexpected follower"):
            self.execute()
        self.follower.child.send_signal.assert_not_called()

    def assert_resumed(self):
        signals = self.follower.child.send_signal.call_args_list
        self.assertEqual([args[0][0] for args in signals], [signal.SIGSTOP, signal.SIGCONT])


class QuorumContract(unittest.TestCase):
    def setUp(self):
        self.statuses = [{"member": str(i), "cluster": "9", "term": 2, "leader": "1",
                          "applied": 30, "index": 30, "revision": 19}
                         for i in range(1, 4)]
        self.ids = {"1", "2", "3"}

    def test_only_distinct_active_voters_in_one_term_count(self):
        etcd.verify_quorum(self.statuses[:2], self.ids)
        for key, invalid in [("leader", "2"), ("cluster", "8"), ("term", 3),
                             ("member", "1"), ("member", "4"), ("applied", 0),
                             ("applied", 31)]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                etcd.verify_quorum([self.statuses[0], {**self.statuses[1], key: invalid}],
                                   self.ids)
        with self.assertRaises(ValueError):
            etcd.verify_quorum(self.statuses[:1], self.ids)
        with self.assertRaises(ValueError):
            etcd.verify_quorum(self.statuses[1:], self.ids)

    def fail_after_leader_stop(self, new_leader):
        cluster = self.make_cluster(self.statuses)
        for index, member in enumerate(cluster.members):
            member.name = f"voter{index}"
            member.child.poll.return_value = None
        latest = [dict(row, leader=new_leader, term=3) for row in self.statuses]
        cluster.certify = Mock(return_value={"voters": self.statuses, "released": 1})
        queue = Mock(cluster=cluster)
        queue.start.return_value = {}
        queue.released.return_value = 1

        def quorum(members):
            if len(members) == 2:
                raise RuntimeError("end of election fixture")
            return latest

        def issue(identity, number):
            cluster.quorum.side_effect = quorum
            return "ticket"

        queue.issue.side_effect = issue
        checks = {"samples": [{"token": "ticket"}], "fresh": ["identity"]}
        result = {"measurement": {"verified": 1, "released": 1}}
        if new_leader == "2":
            with self.assertRaisesRegex(ValueError, "endpoint"):
                driver.exercise_faults(queue, result, checks)
            for member in cluster.members:
                member.child.send_signal.assert_not_called()
        else:
            with self.assertRaisesRegex(RuntimeError, "end of election fixture"):
                driver.exercise_faults(queue, result, checks)
            self.assertEqual(result["majority"]["stopped_leader"], "voter2")
            self.assertEqual(result["majority"]["before_stop"], latest)
            cluster.members[2].child.send_signal.assert_called_once_with(signal.SIGKILL)

    def test_leader_is_rechecked_after_cold_start_before_stopping_any_member(self):
        self.fail_after_leader_stop("3")
        self.fail_after_leader_stop("2")

    def make_cluster(self, statuses):
        members = []
        for status in statuses:
            member = Mock(member_id=status["member"])
            member.status.return_value = status.copy()
            member.snapshot.return_value = (19, {"next_number": 65, "released_number": 16})
            member.confirm.return_value = {"hash": 7}
            members.append(member)
        cluster = object.__new__(etcd.Cluster)
        cluster.members = members
        cluster.quorum = Mock(return_value=statuses)
        return cluster

    def test_certificate_reads_the_elected_leader_after_endpoint_loss(self):
        survivors = [dict(status, leader="3", term=4) for status in self.statuses[1:]]
        cluster = self.make_cluster(survivors)
        follower, leader = cluster.members
        cluster.members = [Mock(member_id="1"), follower, leader]
        follower.snapshot.side_effect = TimeoutError("follower read index timed out")
        result = cluster.certify([follower, leader], 64)
        cluster.quorum.assert_called_once_with([follower, leader])
        leader.snapshot.assert_called_once_with()
        follower.snapshot.assert_not_called()
        for member in (follower, leader):
            member.confirm.assert_called_once_with(19, 64)
        self.assertEqual({row["member"] for row in result["voters"]}, {"2", "3"})

    def test_leader_snapshot_timeout_is_fatal_without_follower_fallback(self):
        cluster = self.make_cluster([dict(status, leader="2") for status in self.statuses])
        first, leader, last = cluster.members
        leader.snapshot.side_effect = TimeoutError("leader timed out")
        with self.assertRaisesRegex(TimeoutError, "leader timed out"):
            cluster.certify(cluster.members, 64)
        leader.snapshot.assert_called_once_with()
        first.snapshot.assert_not_called()
        last.snapshot.assert_not_called()
        for member in cluster.members:
            member.confirm.assert_not_called()

    def test_snapshot_timeout_identifies_the_voter_and_operation(self):
        member = etcd.Member(1, [1, 2])
        member.child = Mock()
        member.child.poll.return_value = None
        with patch.object(etcd.http.client, "HTTPConnection") as factory:
            factory.return_value.getresponse.side_effect = TimeoutError("timed out")
            with self.assertRaisesRegex(TimeoutError, "voter1 kv/range timed out.*snapshot.*headers.*5s"):
                member.snapshot()
            factory.return_value.close.assert_called_once_with()
            factory.return_value.request.assert_called_once()

    def test_mapping_count_timeout_reports_response_phase_without_retry_or_payload(self):
        member = etcd.Member(1, [1, 2])
        member.child = Mock()
        member.child.poll.return_value = None
        with patch.object(etcd.http.client, "HTTPConnection") as factory:
            conn = factory.return_value
            conn.getresponse.return_value.read.side_effect = TimeoutError("private details")
            with self.assertRaisesRegex(TimeoutError, "voter1 kv/range timed out.*mapping count.*body.*30s") as caught:
                member.confirm(19, 64)
            self.assertNotIn("private", str(caught.exception))
            conn.close.assert_called_once_with()
            conn.request.assert_called_once()

    def test_hash_divergence_on_same_revision_is_fatal(self):
        cluster = self.make_cluster(self.statuses)
        members = cluster.members
        self.assertEqual(cluster.certify(members, 64)["revision"], 19)
        for member in members:
            member.confirm.assert_called_once_with(19, 64)
        members[-1].confirm.return_value = {"hash": 8}
        with self.assertRaisesRegex(ValueError, "different hashes"):
            cluster.certify(members, 64)

    def test_a_mismatched_revision_cannot_be_a_matching_hash(self):
        member = etcd.Member(0, [1, 2])
        member.member_id = "1"
        member.post = Mock(side_effect=[{"count": "64"}, {
            "header": {"member_id": "1"}, "hash_revision": "18", "hash": 7}])
        with self.assertRaisesRegex(ValueError, "revision"):
            member.confirm(19, 64)

    def test_minority_must_not_acknowledge_or_reveal_a_ticket(self):
        driver.queue_reply(503, {"code": 2002}, "1", None)
        for status, body, header in [
            (202, {"number": 1, "queue_number_token": "test"}, None),
            (503, {"code": 2002, "queue_number_token": "test"}, "1"),
            (503, {"code": 2002, "number": 1}, "1"),
            (503, {"code": 2002}, None),
            (503, {"code": 2001}, "1"),
        ]:
            with self.assertRaises(ValueError):
                driver.queue_reply(status, body, header, None)

    def test_fixture_stops_remaining_children_when_a_member_fails_to_start(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(
                etcd, "loopback_ports", return_value=list(range(10, 18))):
            cluster = etcd.Cluster("etcd", 3, Path(tmp), Path(tmp))
            child = Mock()
            child.poll.return_value = None
            with patch.object(subprocess, "Popen", side_effect=[child, OSError("start failure")]):
                with self.assertRaisesRegex(OSError, "start failure"):
                    with cluster:
                        self.fail("cluster should not have started")
            child.send_signal.assert_called_once_with(signal.SIGKILL)
            child.wait.assert_called_once()


if __name__ == "__main__":
    unittest.main()
