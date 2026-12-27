import base64
import http.client
import json
import os
import signal
import socket
import subprocess
import time
import uuid
from contextlib import ExitStack

from queue_etcd_node import voter_command
from queue_etcd_remote import RemoteNode, verify_workers
from queue_etcd_tls import EtcdTls


SNAPSHOT = "/realmmesh/queue/snapshot"
ISSUANCE = "/realmmesh/queue/issuance/"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def eventually(check, timeout, label):
    end = time.monotonic() + timeout
    while True:
        try:
            return check()
        except (ValueError, KeyError, OSError, http.client.HTTPException) as error:
            if time.monotonic() >= end:
                raise RuntimeError(f"{label} timed out ({error})") from error
            time.sleep(0.1)


def stop(child, sig=signal.SIGTERM):
    if child.poll() is None:
        child.send_signal(sig)
        if isinstance(child, RemoteNode):
            return
        try:
            child.wait(timeout=5)
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait()


def loopback_ports(count):
    with ExitStack() as stack:
        ports = []
        for _ in range(count):
            listener = stack.enter_context(socket.socket())
            listener.bind(("127.0.0.1", 0))
            ports.append(listener.getsockname()[1])
        return ports


def encoded(text):
    return base64.b64encode(text.encode()).decode()


def isolated_environment():
    return {k: v for k, v in os.environ.items()
            if not k.upper().startswith(("ETCD_", "ETCDCTL_", "REALMMESH_"))}


class Member:
    def __init__(self, index, ports, tls=None, address="127.0.0.1", peer_address=None):
        self.name = f"voter{index}"
        self.port, peer_port = ports
        self.address = address
        self.context = tls.context if tls else None
        peer_address = peer_address or address
        self.certificates = tls.voter(self.name, address, peer_address) if tls else None
        scheme = "https" if tls else "http"
        self.client = f"{scheme}://{address}:{self.port}"
        self.peer = f"{scheme}://{peer_address}:{peer_port}"
        self.child = None
        self.member_id = None

    def post(self, path, body=None, timeout=5, *, operation=None):
        if self.child.poll() is not None:
            raise RuntimeError(f"{self.name} exited ({self.child.returncode})")
        conn = (http.client.HTTPSConnection(self.address, self.port, timeout=timeout,
                                             context=self.context) if self.context else
                http.client.HTTPConnection(self.address, self.port, timeout=timeout))
        phase = "request"
        try:
            conn.request("POST", "/v3/" + path, json.dumps(body or {}),
                         {"Content-Type": "application/json"})
            phase = "response headers"
            response = conn.getresponse()
            phase = "response body"
            data = json.loads(response.read())
            require(response.status == 200 and "error" not in data,
                    f"{self.name} {path} returned HTTP {response.status}")
            return data
        except TimeoutError as error:
            detail = f"{operation}, " if operation else ""
            raise TimeoutError(f"{self.name} {path} timed out ({detail}{phase}, {timeout}s)") from error
        finally:
            conn.close()

    def status(self):
        reply = self.post("maintenance/status")
        header = reply["header"]
        return {
            "name": self.name,
            "member": header["member_id"],
            "cluster": header["cluster_id"],
            "leader": reply.get("leader", "0"),
            "term": int(reply["raftTerm"]),
            "index": int(reply["raftIndex"]),
            "applied": int(reply["raftAppliedIndex"]),
            "revision": int(header.get("revision", 0)),
            "db_bytes": int(reply["dbSize"]),
            "version": reply["version"],
        }

    def snapshot(self):
        result = self.post("kv/range", {"key": encoded(SNAPSHOT)}, operation="snapshot")
        require(int(result.get("count", 0)) == 1, "missing Queue snapshot")
        return int(result["header"]["revision"]), json.loads(
            base64.b64decode(result["kvs"][0]["value"]))

    def confirm(self, revision, expected):
        result = self.post("kv/range", {
            "key": encoded(ISSUANCE),
            "range_end": encoded(ISSUANCE[:-1] + "0"),
            "revision": str(revision),
            "count_only": True,
            "serializable": True,
        }, timeout=30, operation="mapping count")
        count = int(result.get("count", 0))
        require(count == expected, f"{self.name} expected {expected} mappings, saw {count}")
        reply = self.post("maintenance/hashkv", {"revision": str(revision)}, timeout=30)
        require(reply["header"]["member_id"] == self.member_id and
                int(reply["hash_revision"]) == revision, "hashkv member/revision mismatch")
        return {"hash": int(reply["hash"]), "hash_revision": revision, "mappings": count}


def verify_quorum(statuses, expected_ids):
    members = {s["member"] for s in statuses}
    leader = statuses[0]["leader"]
    require(len(members) == len(statuses) and members <= expected_ids and
            len(members) > len(expected_ids) // 2, "missing or duplicate voters")
    require(leader in members and all(s["leader"] == leader for s in statuses),
            "no agreed active leader")
    require(len({(s["cluster"], s["term"]) for s in statuses}) == 1,
            "cluster or Raft term mismatch")
    require(all(0 < s["applied"] <= s["index"] for s in statuses), "invalid applied index")


class Cluster:
    def __init__(self, binary, size, root, logs, tls=False, voters=None, ssh_config=None):
        self.binary, self.root, self.logs = binary, root, logs
        self.token = uuid.uuid4().hex
        self.hosts = voters[:size] if voters is not None else []
        self.ssh_config = ssh_config
        self.nodes = {}
        self.sessions = ExitStack()
        self.topology = {"location": "remote" if voters else "loopback",
                         "mutual_tls": bool(tls or voters)}
        ports = loopback_ports(2 if self.hosts else 2 * size + 2)
        self.queue_port, self.metrics_port = ports[-2:]
        self.tls = EtcdTls(root) if tls or voters else None
        self.members = [] if self.hosts else [
            Member(i, ports[2 * i:2 * i + 2], self.tls) for i in range(size)]
        self.cluster_id = None

    def prepare_nodes(self):
        for index, host in enumerate(self.hosts):
            node = RemoteNode(host, self.ssh_config, self.logs / f"voter{index}.log")
            self.sessions.callback(node.close)
            ports = node.prepare(self.token)
            member = Member(index, ports, self.tls, node.address, node.peer_address)
            self.members.append(member)
            self.nodes[member.name] = node
        info = [node.info for node in self.nodes.values()]
        self.topology["controller_boot"] = verify_workers(info, self.binary, self.token)
        self.topology["hosts"] = info
        self.topology["separate_peer_network"] = all(n.address != n.peer_address
                                                     for n in self.nodes.values())
        peers = ",".join(f"{m.name}={m.peer}" for m in self.members)
        for member in self.members:
            self.nodes[member.name].configure(member, peers)

    def start(self, member):
        require(member.child is None or member.child.poll() is not None, "voter already up")
        if self.hosts:
            member.child = self.nodes[member.name]
            member.child.start()
            return
        peers = ",".join(f"{m.name}={m.peer}" for m in self.members)
        args = voter_command(self.binary, self.root / member.name, member.name,
                             member.client, member.peer, peers, self.token, member.certificates)
        with (self.logs / f"{member.name}.log").open("ab") as log:
            member.child = subprocess.Popen(args, stdout=log, stderr=log,
                                             env=isolated_environment(), start_new_session=True)

    def __enter__(self):
        try:
            if self.hosts:
                self.prepare_nodes()
            for member in self.members:
                self.start(member)
        except BaseException:
            self.close()
            raise
        return self

    def close(self):
        if self.hosts:
            self.sessions.close()
            self.topology["cleanup_confirmed"] = True
            return
        for member in self.members:
            if member.child is not None:
                stop(member.child, signal.SIGKILL)

    def __exit__(self, *args):
        self.close()

    def quorum(self, voters):
        def ready():
            statuses = []
            for member in voters:
                listing = member.post("cluster/member/list")
                entries = {m["name"]: m for m in listing["members"]}
                require(len(entries) == len(listing["members"]) == len(self.members),
                        "unexpected membership size")
                for expected in self.members:
                    entry = entries[expected.name]
                    require(not entry.get("isLearner") and entry["peerURLs"] == [expected.peer]
                            and entry["clientURLs"] == [expected.client],
                            "voter identity or URL mismatch")
                    if expected.member_id is None:
                        expected.member_id = entry["ID"]
                    require(entry["ID"] == expected.member_id, "member changed ID")
                status = member.status()
                if self.cluster_id is None:
                    self.cluster_id = status["cluster"]
                require(status["cluster"] == self.cluster_id and
                        status["member"] == member.member_id, "wrong etcd endpoint")
                statuses.append(status)
            verify_quorum(statuses, {m.member_id for m in self.members})
            return statuses

        return eventually(ready, 30, "etcd quorum")

    def seed(self):
        for key, value in [
            ("gateway/test/budget", {"conn_free": 10000, "fetch_free": 10000}),
            ("realm/test/budget", {"conn_free": 10000}),
        ]:
            self.members[0].post("kv/put", {
                "key": encoded("/realmmesh/budgets/service/" + key),
                "value": encoded(json.dumps(value)),
            })

    def certify(self, voters, expected=None):
        leader = self.quorum(voters)[0]["leader"]
        reader = next(member for member in voters if member.member_id == leader)
        revision, snapshot = reader.snapshot()
        issued = int(snapshot["next_number"]) - 1
        released = int(snapshot["released_number"])
        require(expected is None or issued == expected, "snapshot issuance watermark mismatch")
        require(0 <= released <= issued, "invalid release watermark")
        index = reader.status()["applied"]

        def converged():
            statuses = [member.status() for member in voters]
            verify_quorum(statuses, {m.member_id for m in self.members})
            require(all(s["revision"] >= revision and s["applied"] >= index
                        for s in statuses), "voter has not applied the snapshot")
            return statuses

        statuses = eventually(converged, 30, "etcd replication")
        for member, status in zip(voters, statuses):
            status.update(member.confirm(revision, issued))
        require(len({s["hash"] for s in statuses}) == 1, "different hashes at same revision")
        return {"revision": revision, "issued": issued, "released": released,
                "voters": statuses}

    def confirm_no_quorum(self, survivor):
        def no_leader():
            status = survivor.status()
            require(status["leader"] == "0", "survivor still sees a leader")
            return status

        status = eventually(no_leader, 15, "loss of quorum")
        try:
            survivor.post("kv/range", {"key": encoded(SNAPSHOT)}, timeout=1)
        except (TimeoutError, ValueError):
            require(survivor.status()["leader"] == "0", "survivor unexpectedly elected")
            return status
        raise RuntimeError("linearizable read succeeded without a majority")
