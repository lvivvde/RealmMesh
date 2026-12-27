import hashlib
import ipaddress
import json
import re
import select
import signal
import subprocess
from pathlib import Path

import queue_etcd_node as node_program


PRIVATE = tuple(map(ipaddress.ip_network, ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")))


def load_voters(path):
    nodes = json.loads(Path(path).read_text())
    if not isinstance(nodes, list) or len(nodes) != 3:
        raise ValueError("a distributed run requires three voters")
    for node in nodes:
        if (not isinstance(node, dict) or node.keys() - {"peer_address"} != {"host", "address"}
                or not isinstance(node["host"], str)
                or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,126}", node["host"])):
            raise ValueError("expected a dedicated SSH alias")
        for field in node.keys() - {"host"}:
            if (not isinstance(node[field], str) or
                    not any(ipaddress.IPv4Address(node[field]) in net for net in PRIVATE)):
                raise ValueError("expected private IPv4 addresses")
    if (len({node["host"].lower() for node in nodes}) != 3 or
            any(len({node.get(field, node["address"]) for node in nodes}) != 3
                for field in ("address", "peer_address"))):
        raise ValueError("each voter requires a distinct host and address")
    return nodes


def verify_nodes(nodes, controller, etcd, worker):
    boots = {controller}
    for node in nodes:
        if node["boot"] in boots or not re.fullmatch(r"[0-9a-f]{64}", node["boot"]):
            raise ValueError("voters and load generator must run on separate kernels")
        boots.add(node["boot"])
        if node["etcd"] != etcd or node["worker"] != worker:
            raise ValueError("remote etcd or fixture digest mismatch")
        if (node["filesystem"] in {"tmpfs", "devtmpfs", "ramfs", "hugetlbfs"}
                or not node["device"].startswith("/dev/")
                or node["device"].startswith(("/dev/ram", "/dev/zram"))):
            raise ValueError("voter requires an independent disk")


def verify_workers(nodes, binary, token):
    controller = node_program.boot_proof(token)
    verify_nodes(nodes, controller, hashlib.sha256(binary.read_bytes()).hexdigest(),
                 hashlib.sha256(Path(node_program.__file__).read_bytes()).hexdigest())
    return controller


def confirmed(topology, size):
    hosts = topology.get("hosts")
    controller = topology.get("controller_boot")
    return (topology.get("location") == "remote" and topology.get("mutual_tls") is True
            and topology.get("cleanup_confirmed") is True
            and isinstance(hosts, list) and len(hosts) == size
            and all(isinstance(h, dict) and isinstance(h.get("boot"), str)
                    and re.fullmatch(r"[0-9a-f]{64}", h["boot"]) for h in hosts)
            and isinstance(controller, str) and re.fullmatch(r"[0-9a-f]{64}", controller)
            and len({controller} | {h["boot"] for h in hosts}) == size + 1)


class RemoteNode:
    def __init__(self, spec, config, log):
        args = ["ssh", "-T", "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=yes",
                "-o", "ConnectTimeout=8", "-o", "ClearAllForwardings=yes",
                "-o", "ForwardAgent=no", "-o", "ServerAliveInterval=5", "-o", "ServerAliveCountMax=3"]
        if config:
            args.extend(["-F", config])
        args.extend([spec["host"], "python3 -I -u .tools/etcd-v3.6.14/queue_etcd_node.py"])
        self.address = spec["address"]
        self.peer_address = spec.get("peer_address", self.address)
        self.returncode = None
        self.configured = False
        with log.open("ab") as stderr:
            self.process = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                            stderr=stderr, start_new_session=True)

    def request(self, command):
        self.process.stdin.write(json.dumps(command).encode() + b"\n")
        self.process.stdin.flush()
        if not select.select([self.process.stdout], [], [], 18)[0]:
            raise TimeoutError("timed out waiting for voter")
        line = self.process.stdout.readline(16384)
        if not line.endswith(b"\n"):
            raise RuntimeError("voter disconnected")
        return json.loads(line)

    def prepare(self, token):
        self.info = self.request({"address": self.address, "peer_address": self.peer_address,
                                  "token": token})
        return self.info["ports"]

    def configure(self, member, peers):
        files = {name: (member.certificates / name).read_text() for name in node_program.FILES}
        if self.request({"name": member.name, "peers": peers, "tls": files}) != {"configured": True}:
            raise RuntimeError("voter rejected cluster configuration")
        self.configured = True

    def start(self):
        if self.request("start") != {"started": True}:
            raise RuntimeError("voter did not start")
        self.returncode = None

    def poll(self):
        return self.process.poll() if self.returncode is None else self.returncode

    def send_signal(self, sig):
        command, expected = {
            signal.SIGKILL: ("kill", {"code": -signal.SIGKILL}),
            signal.SIGSTOP: ("pause", {"paused": True}),
            signal.SIGCONT: ("resume", {"resumed": True}),
        }[sig]
        if self.request(command) != expected:
            raise RuntimeError(f"voter did not confirm {command}")
        self.returncode = expected.get("code")

    def close(self):
        try:
            if self.configured and self.request("close") != {"cleaned": True}:
                raise RuntimeError("voter cleanup unconfirmed")
        finally:
            self.process.stdin.close()
            self.process.stdout.close()
            try:
                code = self.process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
                raise
        if self.configured and code != 0:
            raise RuntimeError("remote fixture did not exit cleanly")
