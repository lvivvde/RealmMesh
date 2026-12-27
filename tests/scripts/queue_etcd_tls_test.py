import importlib.util
import os
import sys
import tempfile
import unittest
from contextlib import ExitStack
from pathlib import Path
from types import SimpleNamespace

from queue_etcd_observer import observe


ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "queue_replica_acceptance", ROOT / "scripts" / "run-queue-replica-acceptance.py")
driver = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(driver)
BUILD = Path(sys.argv.pop(1)).resolve()


class QueueEtcdTls(unittest.TestCase):
    def test_queue_requires_matching_server_ca_address_and_client_identity(self):
        binary = Path(os.environ.get(
            "REALMMESH_ETCD_BINARY", ROOT / ".tools" / "etcd-v3.6.14" / "etcd")).resolve()
        args = SimpleNamespace(build=BUILD, host=BUILD / "bin" / "realm_mesh", startup_timeout=8)
        with tempfile.TemporaryDirectory() as folder, ExitStack() as stack:
            root = Path(folder)
            cluster = stack.enter_context(driver.Cluster(binary, 1, root, root, tls=True))
            cluster.quorum(cluster.members)
            voter, = cluster.members
            queue = driver.Queue(args, cluster, 25, stack)
            queue.start(voter, "trusted")
            self.assertEqual(queue.released(), 0)
            queue.kill()
            address = voter.client
            self.assertTrue(address.startswith("https://127.0.0.1:"))
            trusted = queue.env.copy()
            for label in ("wrong-ca", "wrong-host", "missing-cert", "invalid-key"):
                with self.subTest(case=label):
                    queue.env = trusted.copy()
                    voter.client = address
                    if label == "wrong-ca":
                        queue.env["REALMMESH_ETCD_CA_FILE"] = trusted["REALMMESH_TLS_CERTIFICATE_FILE"]
                    elif label == "wrong-host":
                        voter.client = address.replace("127.0.0.1", "localhost")
                    elif label == "missing-cert":
                        del queue.env["REALMMESH_ETCD_CERTIFICATE_FILE"]
                    else:
                        queue.env["REALMMESH_ETCD_PRIVATE_KEY_FILE"] = trusted["REALMMESH_TLS_PRIVATE_KEY_FILE"]
                    with self.assertRaisesRegex(RuntimeError, "Queue exited"):
                        queue.start(voter, label)
                    self.assertGreater(queue.child.returncode, 0)
            queue.env = trusted
            voter.client = address
            queue.start(voter, "restored")
            self.assertEqual(queue.released(), 0)
            queue.kill()
            proxy = observe(stack, voter)
            voter.client = f"https://127.0.0.1:{proxy.server_address[1]}"
            queue.start(voter, "reuse")
            self.assertTrue(proxy.ready.wait(8))
            calls = list(proxy.calls)
            self.assertLess(len({port for port, _ in calls}), len(calls))
            self.assertEqual({expect for _, expect in calls}, {"100-continue"})


if __name__ == "__main__":
    unittest.main()
