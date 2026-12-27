import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

from login_entry_fixture import (Services, budget_lease_revision, budget_publish_failures, configure,
                                 counter, gateway_overruns_at_entry, read_limits, verifier_pressure)
from queue_etcd_cluster import encoded


ROOT = Path(__file__).resolve().parents[2]


class LoginEntryFixtureTest(unittest.TestCase):
    @patch.dict("login_entry_fixture.METRICS", {"gateway": {}}, clear=True)
    @patch("http.client.HTTPConnection")
    def test_failed_scrape_reports_sample_status_and_readiness_without_raw_data(self, connect):
        services = Services.__new__(Services)
        services.children = {}
        services.metrics = {"gateway": 1}
        services.sample_number = 0
        ready = b'realmmesh_service_ready{service_name="gateway",service_instance="private"} '
        connection = connect.return_value
        response = connection.getresponse.return_value
        response.status = 200
        response.read.return_value = ready + b"1\nframe_overrun_total 0\n"
        self.assertEqual(services.sample(), {"gateway_overruns": 0})
        for sample, (status, body, expected) in enumerate((
                (200, ready + b"0", "0"), (200, b"private", "missing"),
                (200, ready + b"private", "invalid"), (503, ready + b"1", "1"),
                (200, ready + b"1\n" + ready + b"0", "invalid"),
                (200, b"\xff", "unavailable"),
                ("none", None, "unavailable")), 2):
            response.status = status
            response.read.return_value = body
            connection.getresponse.side_effect = TimeoutError("private") if body is None else None
            with self.subTest(sample=sample):
                with self.assertRaises(ValueError) as error:
                    services.sample()
                self.assertEqual(str(error.exception),
                                 f"gateway /metrics sample={sample} http={status} ready={expected}")
                self.assertEqual(connection.request.call_count, sample)
                self.assertEqual(connection.close.call_count, sample)

    def test_overruns_up_to_last_observed_entry_exclude_baseline_and_session_hold(self):
        with tempfile.TemporaryDirectory() as directory:
            logs = Path(directory)
            (logs / "gateway.before").write_text("frame_overrun_total 2\n")
            (logs / "gateway.after").write_text("frame_overrun_total 11\n")
            rows = [{"entries": n, "gateway_overruns": value}
                    for n, value in ((0, 2), (1, 4), (4, 7), (4, 11))]
            self.assertEqual(gateway_overruns_at_entry(logs, rows), 5)
            self.assertEqual(gateway_overruns_at_entry(logs, [dict(r, entries=0) for r in rows]), 0)
            for index, value in ((0, 1), (1, 8), (2, 1.5), (3, 10)):
                invalid = list(rows)
                invalid[index] = dict(rows[index], gateway_overruns=value)
                with self.subTest(index=index), self.assertRaises(ValueError):
                    gateway_overruns_at_entry(logs, invalid)

    def test_registration_and_budget_must_share_a_live_lease_in_one_revision(self):
        keys = [key for name in ("gateway", "realm") for key in (
            f"/realmmesh/services/{name}/{name}-dev-01",
            f"/realmmesh/budgets/service/{name}/{name}-dev-01/budget")]
        member = Mock()

        def reply(leases):
            return {"header": {"revision": "51"}, "responses": [
                {"response_range": {"kvs": [{"key": encoded(key), "lease": lease}]}}
                for key, lease in zip(keys, leases)]}

        member.post.return_value = reply(("11", "11", "12", "12"))
        self.assertEqual(budget_lease_revision(member), 51)
        member.post.assert_called_once_with("kv/txn", {"success": [
            {"requestRange": {"key": encoded(k)}} for k in keys]})
        for leases in (("11", "10", "12", "12"), ("11", "11", "0", "0"), ("11", "11", "12")):
            member.post.return_value = reply(leases)
            with self.subTest(leases=leases), self.assertRaises(ValueError):
                budget_lease_revision(member)

    def test_budget_failures_are_counted_by_service_and_missing_logs_are_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            logs = Path(directory)
            for service in ("gateway", "realm"):
                events = ["service_started"]
                if service == "realm":
                    events += ["instance_budget_publish_failed"] * 2
                events += ["service_stopped"]
                (logs / f"{service}.log").write_text("".join(
                    json.dumps({"event_name": name, "service_name": service}) + "\n" for name in events))
            self.assertEqual(budget_publish_failures(logs), {"gateway": 0, "realm": 2})
            (logs / "gateway.log").write_text("")
            with self.assertRaises(ValueError):
                budget_publish_failures(logs)

    def test_only_isolated_services_and_accounts_can_receive_traffic(self):
        with tempfile.TemporaryDirectory() as root:
            config = Path(root) / "configs"
            ports = {"gateway": 11000, "realm": 11001, "queue": 11002, "login_verify": 11003}
            metrics = {name: port + 100 for name, port in ports.items()}
            configure(config, "https://127.0.0.1:11300", ports, metrics, 11400, 3, "test")
            database = (config / "common/player_data.lua").read_text()
            self.assertNotIn("uri_environment", database)
            self.assertIn('uri = "mongodb://127.0.0.1:11400/?replicaSet=rs0"', database)
            self.assertIn('credential_hash_cost = "interactive"', database)
            self.assertEqual((config / "common/accounts.lua").read_text().count("robot-"), 3)
            for name in ports:
                service = (config / f"services/{name}.lua").read_text()
                self.assertNotIn("0.0.0.0", service)
                self.assertIn(f"listen_port = {ports[name]},", service)
                self.assertIn(f"metrics_port = {metrics[name]},", service)
            self.assertEqual(read_limits(config), read_limits(ROOT / "configs"))
            self.assertIn("https://127.0.0.1:11300", (config / "services/queue.lua").read_text())
            self.assertIn("https://127.0.0.1:11300", (config / "common/discovery.lua").read_text())

    def test_verifier_busy_delta_preserves_reports_from_before_the_metric(self):
        before = "verify_busy_total 3\n"
        after = "verify_busy_total 7\n"
        self.assertEqual(verifier_pressure(before, after), {"verify_busy": 4})
        self.assertEqual(verifier_pressure(before, before), {"verify_busy": 0})
        self.assertEqual(verifier_pressure("", ""), {})
        for first, last in (("", after), (before, ""), (after, before), (before, after + after)):
            with self.subTest(first=first, last=last), self.assertRaises(ValueError):
                verifier_pressure(first, last)

    def test_metrics_are_exact_and_cannot_mask_missing_or_duplicate_series(self):
        raw = "test 2\ntest_count 5\ntest_bucket{le=\"4\"} 3\n"
        self.assertEqual(counter(raw, "test"), 2)
        self.assertEqual(counter(raw, "test_count"), 5)
        self.assertEqual(counter(raw, "optional", optional=True), 0)
        for broken in ("", "test 1\ntest 1\n", "test nan", "test 1.5", "test -1"):
            with self.subTest(broken=broken), self.assertRaises(ValueError):
                counter(broken, "test")


if __name__ == "__main__":
    unittest.main()
