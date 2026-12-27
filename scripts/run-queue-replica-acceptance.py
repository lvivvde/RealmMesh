import argparse
import http.client
import json
import math
import os
import platform
import secrets
import select
import shutil
import signal
import ssl
import statistics
import subprocess
import sys
import tempfile
import time
from contextlib import ExitStack
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests" / "scripts"))
from queue_etcd_cluster import Cluster, eventually, isolated_environment, require, stop
from queue_etcd_remote import RemoteNode, confirmed, load_voters
from queue_replica_report import SETTINGS, valid_workload, verify_costs, verify_recovery, verify_topology
from login_acceptance_support import cmake_build_type, cpu_seconds, data_storage, digest, save, selected_build


RECOVERY_VERSION = 2
LEGACY_WRITERS = {
    "11f8a1fd51ee41e765131b1cc8b934cdc2652983ef768948c6d8d08142b518af",
    "5bd0e227a45b481a239c271c67cd719c42101acb8d7b6870a6184523df166ff4",
}


def probe_barrier(probe, expected, timeout):
    if not select.select([probe.stdout], [], [], timeout)[0]:
        raise TimeoutError(f"probe timed out waiting for {expected}")
    require(probe.stdout.readline().strip() == expected.encode(),
            f"probe failed before {expected}, see probe.log")


def queue_reply(status, body, retry_after, expected):
    if expected is None:
        require(status == 503 and body.get("code") == 2002 and retry_after == "1"
                and "queue_number_token" not in body and "number" not in body,
                "unconfirmed request must fail closed with 503/2002")
        return None
    require(status == 202 and type(body.get("number")) is int and
            body["number"] == expected and isinstance(body.get("queue_number_token"), str)
            and body["queue_number_token"], f"expected Queue Number {expected}, HTTP {status}")
    return body["queue_number_token"]


class Queue:
    def __init__(self, args, cluster, ticks, stack):
        self.args, self.cluster, self.ticks, self.stack = args, cluster, ticks, stack
        self.config = cluster.root / "configs"
        shutil.copytree(ROOT / "configs", self.config)
        self.file = self.config / "services" / "queue.lua"
        self.source = self.file.read_text()
        self.env = isolated_environment()
        if cluster.tls:
            self.env.update(cluster.tls.env)
        self.env.update({name: secrets.token_hex(32) for name in (
            "REALMMESH_IDENTITY_KEY_SEED", "REALMMESH_QUEUE_NUMBER_KEY_SEED",
            "REALMMESH_ADMISSION_GRANT_KEY_SEED")})
        certs = args.build / "tests" / "cpp" / "test-tls"
        self.env.update(REALMMESH_TLS_CERTIFICATE_FILE=str(certs / "certificate.pem"),
                        REALMMESH_TLS_PRIVATE_KEY_FILE=str(certs / "private-key.pem"))
        self.tls = ssl.create_default_context(cafile=self.env["REALMMESH_TLS_CERTIFICATE_FILE"])
        self.tls.set_alpn_protocols(["http/1.1"])
        self.child = None

    def start(self, member, phase):
        require(self.child is None or self.child.poll() is not None, "another Queue is active")
        self.endpoint = member
        content = self.source
        for old, new in [
            ("listen_port = 0", f"listen_port = {self.cluster.queue_port}"),
            ("metrics_port = 9105", f"metrics_port = {self.cluster.metrics_port}"),
            ("http://127.0.0.1:2379", member.client),
        ]:
            require(content.count(old) == 1, f"unexpected queue.lua field {old}")
            content = content.replace(old, new)
        self.file.write_text(content)
        started = time.monotonic()
        with (self.cluster.logs / f"queue-{phase}.log").open("wb") as log:
            self.child = subprocess.Popen(
                [self.args.host, "--config", self.config, "--service", "queue",
                 "--tick-rate", str(self.ticks)], env=self.env, cwd=self.cluster.root,
                stdout=log, stderr=log, start_new_session=True)
        self.stack.callback(stop, self.child)
        eventually(self.healthy, self.args.startup_timeout, f"Queue {phase} readiness")
        return {"member": member.name, "health_seconds": time.monotonic() - started}

    def kill(self):
        require(self.child.poll() is None, "Queue exited before forced restart")
        stop(self.child, signal.SIGKILL)
        require(self.child.returncode == -signal.SIGKILL, "Queue was not killed")

    def request(self, path, token=None, post=False):
        if self.child.poll() is not None:
            raise RuntimeError(f"Queue exited ({self.child.returncode})")
        connection = http.client.HTTPSConnection(
            "127.0.0.1", self.cluster.queue_port, context=self.tls, timeout=8)
        try:
            headers = {"Connection": "close"}
            if token:
                headers["Authorization"] = "Bearer " + token
            connection.request("POST" if post else "GET", path, headers=headers)
            response = connection.getresponse()
            body = response.read()
            return response.status, body, response.getheader("Retry-After")
        finally:
            connection.close()

    def healthy(self):
        status, body, _ = self.request("/healthz")
        require(status == 200 and body == b"ok", "Queue unavailable")

    def released(self):
        status, raw, _ = self.request("/v1/queue/progress")
        require(status == 200, "missing Queue progress")
        return int(json.loads(raw)["released_number"])

    def admitted(self, token):
        status, raw, _ = self.request("/v1/queue/tickets/me", token)
        require(status == 200 and json.loads(raw).get("status") == "admitted",
                "earliest Queue Number not admitted")

    def issue(self, identity, number):
        status, body, retry = self.request("/v1/queue/tickets", identity, post=True)
        return queue_reply(status, json.loads(body), retry, number)

    def replay(self, samples):
        for sample in samples:
            require(self.issue(sample["identity"], sample["number"]) == sample["token"],
                    "replay changed Queue Number token")
        return len(samples)

    def blocked(self):
        connection = http.client.HTTPConnection("127.0.0.1", self.cluster.metrics_port, timeout=3)
        try:
            connection.request("GET", "/metrics")
            response = connection.getresponse()
            metrics = response.read().decode()
            require(response.status == 200 and "issue_blocked 1\n" in metrics,
                    "Queue did not latch uncertain issuance")
            return True
        finally:
            connection.close()

    def measure(self, result):
        workload = {key: result[key] for key in ("connections", "depth", "pipeline")}
        workload["port"] = self.cluster.queue_port
        count = result["connections"] * result["depth"]
        children = {"queue": self.child, **{m.name: m.child for m in self.cluster.members}}
        with (self.cluster.logs / "probe.log").open("wb") as log, ExitStack() as cleanup:
            probe = subprocess.Popen([self.args.probe], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=log, env=self.env, start_new_session=True)
            cleanup.callback(probe.stdout.close)
            cleanup.callback(probe.stdin.close)
            cleanup.callback(stop, probe)
            probe.stdin.write(json.dumps(workload).encode() + b"\n")
            probe.stdin.flush()
            probe_barrier(probe, "ready", self.args.timeout)
            before = {key: cpu_seconds(p) for key, p in children.items()}
            deadline = time.monotonic() + self.args.timeout
            probe.stdin.write(b"start\n")
            probe.stdin.flush()
            if self.args.profile == "follower":
                result["follower_pause"] = exercise_follower_pause(
                    self.cluster, self.endpoint, count, probe, deadline)
            probe_barrier(probe, "finished", max(0, deadline - time.monotonic()))
            cpu = {key: cpu_seconds(p) - before[key] for key, p in children.items()}
            self.kill()
            raw, _ = probe.communicate(input=b"report\n", timeout=self.args.timeout)
            require(probe.returncode == 0, "load or ticket validation failed, see probe.log")
        data = json.loads(raw)
        checks = data.pop("checks")
        verify_measurement(data, count, result["pipeline"])
        data.update(cpu_seconds=cpu, queue_cpu_ms_per_thousand=cpu["queue"] * 1e6 / count,
                    voters_cpu_ms_per_thousand=(sum(cpu.values()) - cpu["queue"]) * 1e6 / count)
        result["measurement"] = data
        return checks


def verify_measurement(data, count, pipeline):
    windows = data["confirmed_by_10s"]
    elapsed = data["seconds"]
    require(math.isfinite(elapsed) and elapsed > 0 and
            math.isclose(data["confirmed_per_second"], count / elapsed, rel_tol=1e-9),
            "inconsistent elapsed time or confirmation rate")
    require(data["verified"] == count and data["connection"]["count"] * pipeline == count
            and data["progress"]["count"] > 0 and 0 <= data["released"] <= count
            and len(windows) == int(elapsed / 10) + 1 and sum(windows) == count
            and all(type(n) is int and n >= 0 and n % pipeline == 0 for n in windows),
            "incomplete measured workload")
    data["minimum_full_10s_rate"] = min(windows[:-1]) / 10 if len(windows) > 1 else None


def leader_of(members, statuses):
    return next(m for m in members if m.member_id == statuses[0]["leader"])


def exercise_follower_pause(cluster, leader, count, probe, deadline):
    follower = next(member for member in cluster.members if member is not leader)
    child = follower.child

    def wait(check, label):
        def active():
            if time.monotonic() >= deadline:
                raise TimeoutError(f"probe timed out before {label}")
            if select.select([probe.stdout], [], [], 0)[0]:
                raise RuntimeError(f"probe ended before {label}")
            return check()

        return eventually(active, max(0, deadline - time.monotonic()), label)

    def progress(minimum):
        def checkpoint():
            revision, snapshot = leader.snapshot()
            issued = int(snapshot["next_number"]) - 1
            require(issued >= minimum, "issuance has not reached checkpoint")
            return {"revision": revision, "issued": issued,
                    "released": int(snapshot["released_number"])}

        return wait(checkpoint, f"{minimum} persisted numbers")

    def stopped():
        if isinstance(child, RemoteNode):
            return
        event = os.waitid(os.P_PID, child.pid, os.WSTOPPED | os.WNOHANG)
        require(event and event.si_pid == child.pid and event.si_code == os.CLD_STOPPED
                and event.si_status == signal.SIGSTOP, "follower not suspended")

    threshold = max(1, count // 4)
    progress(threshold)
    before = follower.status()
    require(before["leader"] == leader.member_id and before["member"] == follower.member_id
            and before["cluster"] == cluster.cluster_id, "unexpected follower or leader")
    child.send_signal(signal.SIGSTOP)
    try:
        wait(stopped, "follower suspension")
        paused = progress(threshold)
        started = time.monotonic()
        majority = cluster.quorum([m for m in cluster.members if m is not follower])
        resuming = progress(count * 3 // 5)
        require(resuming["issued"] - paused["issued"] >= threshold
                and resuming["revision"] > paused["revision"], "insufficient writes during pause")
    finally:
        child.send_signal(signal.SIGCONT)
    resumed = time.monotonic()

    def caught_up():
        state = follower.status()
        require(state["member"] == follower.member_id and state["cluster"] == cluster.cluster_id
                and state["leader"] == leader.member_id and state["revision"] >= resuming["revision"],
                "follower has not applied the paused interval")
        return state

    caught = wait(caught_up, "follower catch-up")
    catchup_seconds = time.monotonic() - resumed
    after = progress(resuming["issued"] + 1)
    require(after["issued"] < count and paused["released"] <= resuming["released"] <= after["released"],
            "issuance finished before catch-up or release regressed")
    return {"before": before, "paused": paused, "majority": majority, "resuming": resuming,
            "paused_seconds": resumed - started, "caught_up": caught, "after": after,
            "catchup_seconds": catchup_seconds}


def exercise_faults(queue, result, checks):
    cluster = queue.cluster
    members = cluster.members
    count = result["measurement"]["verified"]
    samples, fresh = checks["samples"], checks["fresh"]
    result["after_kill"] = cluster.certify(members, count)
    floor = result["after_kill"]["released"]
    require(floor >= result["measurement"]["released"], "lost confirmed release")
    leader = leader_of(members, cluster.quorum(members))
    survivor = next((m for m in members if m is not leader), leader)
    cold = result["cold"] = queue.start(survivor, "cold")
    cold["released"] = queue.released()
    require(cold["released"] >= floor, "cold Queue lost release position")
    cold["exact_replays"] = queue.replay(samples)
    eventually(lambda: queue.admitted(samples[0]["token"]), 10, "admission after restart")
    cold["admitted"] = True
    first = queue.issue(fresh[0], count + 1)
    cold["next"] = count + 1
    if len(members) == 1:
        result["final"] = cluster.certify(members, count + 1)
        return

    majority = result["majority"] = {"before_stop": cluster.quorum(members)}
    leader = leader_of(members, majority["before_stop"])
    require(leader is not survivor, "Queue endpoint became leader before planned leader loss")
    majority["stopped_leader"] = leader.name
    remaining = [m for m in members if m is not leader]
    stop(leader.child, signal.SIGKILL)
    majority["membership"] = cluster.quorum(remaining)
    require(queue.issue(fresh[0], count + 1) == first, "lost pre-election ticket")
    second = queue.issue(fresh[1], count + 2)
    majority["certificate"] = cluster.certify(remaining, count + 2)

    peer = next(m for m in remaining if m is not survivor)
    stop(peer.child, signal.SIGKILL)
    minority = result["minority"] = {"survivor": cluster.confirm_no_quorum(survivor)}
    before = queue.released()
    queue.issue(fresh[2], None)
    minority["issue_blocked"] = eventually(queue.blocked, 5, "uncertain issuance gauge")
    queue.issue(fresh[2], None)
    minority["refused"] = 2
    queue.healthy()
    require(queue.released() == before, "release advanced without quorum")
    minority["released"] = before

    for member in (leader, peer):
        cluster.start(member)
    restored = result["restored"] = {"membership": cluster.quorum(members)}
    queue.issue(fresh[2], None)
    restored["blocked_before_restart"] = queue.blocked()
    queue.kill()
    restored["certificate"] = cluster.certify(members)
    require(restored["certificate"]["issued"] in (count + 2, count + 3),
            "unexpected issuance during lost quorum")
    restored["cold"] = queue.start(leader, "restored")
    restored["released"] = queue.released()
    require(restored["released"] >= before, "lost release after quorum restoration")
    restored["exact_replays"] = queue.replay(samples)
    require(queue.issue(fresh[1], count + 2) == second, "lost majority ticket")
    retried = queue.issue(fresh[2], count + 3)
    require(queue.issue(fresh[2], count + 3) == retried, "retry changed token")
    restored["next"] = count + 3
    exercise_endpoint_loss(queue, result, samples, fresh[3], count + 4)
    result["final"] = cluster.certify(members, count + 4)


def exercise_endpoint_loss(queue, result, samples, identity, next_number):
    cluster = queue.cluster
    endpoint = queue.endpoint
    healthy = [member for member in cluster.members if member is not endpoint]
    outage = result["endpoint_loss"] = {"stopped": endpoint.name}
    stop(endpoint.child, signal.SIGKILL)
    outage["membership"] = cluster.quorum(healthy)
    floor = queue.released()
    queue.issue(identity, None)
    outage["issue_blocked"] = eventually(queue.blocked, 5, "configured endpoint loss")
    queue.healthy()
    require(queue.released() == floor, "release advanced with unreachable endpoint")
    outage["released"] = floor
    queue.kill()
    outage["certificate"] = cluster.certify(healthy, next_number - 1)
    outage["cold"] = queue.start(healthy[0], "retargeted")
    require(queue.released() >= floor, "lost release when switching endpoints")
    outage["exact_replays"] = queue.replay(samples)
    ticket = queue.issue(identity, next_number)
    require(queue.issue(identity, next_number) == ticket, "retry changed retargeted ticket")
    outage["next"] = next_number
    cluster.start(endpoint)
    outage["rejoined"] = cluster.quorum(cluster.members)


def integers(value):
    entries = [int(v) for v in value.split(",")]
    require(len(set(entries)) == len(entries), "duplicate group")
    return entries


def arguments(argv=None):
    parser = argparse.ArgumentParser(description="Queue replica acceptance")
    parser.add_argument("--reconcile", type=Path, help="verify a completed report offline")
    build = parser.add_mutually_exclusive_group()
    build.add_argument("--build-dir", type=Path)
    build.add_argument("--preset", default="dev")
    parser.add_argument("--jobs")
    parser.add_argument("--data-root", type=Path)
    parser.add_argument("--tls", action="store_true")
    parser.add_argument("--voters", type=Path)
    parser.add_argument("--ssh-config", type=Path)
    parser.add_argument("--skip-build", action="store_true")
    parser.add_argument("--output-dir", type=Path, default=ROOT / ".local" / "acceptance" /
                        f"queue-replicas-{time.strftime('%Y%m%dT%H%M%SZ', time.gmtime())}-{os.getpid()}")
    parser.add_argument("--etcd", type=Path, default=Path(os.environ.get(
        "REALMMESH_ETCD_BINARY", ROOT / ".tools" / "etcd-v3.6.14" / "etcd")))
    parser.add_argument("--profile", choices=("smoke", "capacity", "follower"), default="smoke")
    parser.add_argument("--members", type=integers)
    parser.add_argument("--ticks", type=integers)
    parser.add_argument("--rounds", type=int)
    parser.add_argument("--connections", type=int)
    parser.add_argument("--depth", type=int)
    parser.add_argument("--pipeline", type=int, default=1)
    parser.add_argument("--target", type=int, default=1700)
    parser.add_argument("--timeout", type=int, default=360)
    parser.add_argument("--startup-timeout", type=int, default=120)
    args = parser.parse_args(argv)
    if args.reconcile:
        return args
    if args.voters:
        args.voters = load_voters(args.voters)
        args.tls = True
    elif args.ssh_config:
        parser.error("--ssh-config requires --voters")
    capacity = args.profile == "capacity"
    smoke = args.profile == "smoke"
    for key, value in (("members", [1, 3] if capacity else [3]),
                       ("ticks", [20, 25] if capacity else [25]),
                       ("rounds", 1 if smoke else 3),
                       ("connections", 16 if smoke else 160),
                       ("depth", 40 if smoke else 768)):
        if getattr(args, key) is None:
            setattr(args, key, value)
    if not valid_workload(args) or args.timeout <= 0 or args.startup_timeout <= 0:
        parser.error("invalid workload or target (see docs/operations/queue-replica-acceptance.md)")
    args.etcd = args.etcd.resolve()
    args.output_dir = args.output_dir.resolve()
    args.data_root = (args.data_root or args.output_dir).resolve()
    return args


def verdict(args, measurement):
    if args.profile == "smoke":
        return "smoke_passed"
    return "passed" if measurement["confirmed_per_second"] >= args.target else "below_target"


def scenario(args, size, ticks, number):
    case = f"round-{number}-{size}v-{ticks}hz"
    print(f"Queue {case} starting", flush=True)
    logs = args.output_dir / case
    logs.mkdir()
    result = {"case": case, "status": "invalid", "members": size, "ticks": ticks,
              "round": number, "connections": args.connections,
              "depth": args.depth, "pipeline": args.pipeline}
    try:
        with ExitStack() as stack:
            root = Path(stack.enter_context(tempfile.TemporaryDirectory(
                prefix="queue-replica-", dir=args.data_root)))
            cluster = stack.enter_context(Cluster(args.etcd, size, root, logs, args.tls,
                                                  args.voters, args.ssh_config))
            result["topology"] = cluster.topology
            membership = result["bootstrap"] = cluster.quorum(cluster.members)
            cluster.seed()
            queue = Queue(args, cluster, ticks, stack)
            result["active"] = queue.start(leader_of(cluster.members, membership), "active")
            checks = queue.measure(result)
            save(logs / "result.json", result)
            exercise_faults(queue, result, checks)
        verify_recovery(result, args.profile == "follower", require_leader_proof=True)
        verify_costs(result["measurement"], result["bootstrap"])
        rate = result["measurement"]["confirmed_per_second"]
        result["status"] = verdict(args, result["measurement"])
        print(f"Queue {case} {result['status']} {rate:.2f} confirmed/s", flush=True)
    except Exception as error:
        result["error"] = str(error)
        print(f"Queue {case} invalid ({error})", file=sys.stderr, flush=True)
    finally:
        save(logs / "result.json", result)
    return result


def summarize(args, runs):
    groups = []
    for size in args.members:
        for hz in args.ticks:
            cases = [r for r in runs if (r["members"], r["ticks"]) == (size, hz)]
            rates = [r["measurement"]["confirmed_per_second"] for r in cases
                     if r["status"] in ("passed", "smoke_passed", "below_target")
                     and (not args.voters or confirmed(r.get("topology", {}), size))]
            valid = [rate for rate in rates if math.isfinite(rate) and rate > 0]
            statuses = {r["status"] for r in cases}
            rounds = {r["round"] for r in cases}
            status = ("invalid" if len(valid) != len(cases) or len(rounds) != len(cases) else
                      "incomplete" if rounds != set(range(1, args.rounds + 1)) else
                      "smoke_passed" if args.profile == "smoke" else
                      "below_target" if "below_target" in statuses or min(valid) < args.target else
                      "passed")
            groups.append({
                "members": size, "ticks": hz, "status": status, "valid_rounds": len(valid),
                "primary": args.profile == "capacity" and size == 3 and hz == 25
                           and args.connections == 160 and args.pipeline == 1,
                "median_confirmed_per_second": statistics.median(valid) if valid else None,
                "minimum_confirmed_per_second": min(valid, default=None),
            })
    if any(g["status"] in ("invalid", "incomplete") for g in groups):
        return groups, "invalid"
    if args.profile == "smoke":
        return groups, "smoke_passed"
    primary = next((g for g in groups if g["primary"]), None)
    if not primary:
        return groups, "control_only"
    if primary["status"] != "passed":
        return groups, primary["status"]
    complete = (set(args.members) == {1, 3} and {20, 25} <= set(args.ticks)
                and args.rounds >= 3 and args.depth >= 768)
    return groups, "passed" if complete else "sample_passed"


def reconcile(folder):
    report = json.loads((folder / "summary.json").read_text())
    legacy = "recovery_version" not in report
    if legacy:
        require(report.get("sha256", {}).get(Path(__file__).name) in LEGACY_WRITERS,
                "missing recovery version for unknown writer")
    else:
        require(type(report["recovery_version"]) is int and report["recovery_version"] == RECOVERY_VERSION,
                "unsupported recovery version")
    settings = report["settings"]
    require(set(settings) == set(SETTINGS), "missing workload settings")
    args = argparse.Namespace(profile=report["profile"], voters=report["topology"]["location"] == "remote",
                              **settings)
    require(valid_workload(args), "invalid workload or target")
    storage = report["storage"]
    require(storage["unsafe_no_fsync"] is False and
            storage["filesystem"] not in ("tmpfs", "ramfs", "devtmpfs", "hugetlbfs")
            and not storage["device"].startswith(("/dev/ram", "/dev/zram")), "invalid data storage")
    runs = report["runs"]
    require(len(runs) == args.rounds * len(args.members) * len(args.ticks), "missing or extra runs")
    cases = {f"round-{n}-{size}v-{hz}hz" for n in range(1, args.rounds + 1)
             for size in args.members for hz in args.ticks}
    require({p.name for p in folder.glob("round-*")} == cases, "unexpected round directories")
    clusters = set()
    for run in runs:
        case = f"round-{run['round']}-{run['members']}v-{run['ticks']}hz"
        require(case in cases and case == run["case"], "incorrect or duplicate round")
        cases.remove(case)
        require(json.loads((folder / case / "result.json").read_text()) == run, "round summary mismatch")
        require(all(run[k] == settings[k] for k in ("connections", "depth", "pipeline")),
                "round workload differs from plan")
        verify_topology(report, run)
        data = dict(run["measurement"])
        verify_measurement(data, args.connections * args.depth, args.pipeline)
        require(data == run["measurement"], "incorrect minimum ten-second rate")
        verify_costs(data, run["bootstrap"])
        require(run["status"] == verdict(args, data), "incorrect round status")
        cluster = verify_recovery(run, args.profile == "follower", require_leader_proof=not legacy)
        require(cluster not in clusters, "reused etcd cluster")
        clusters.add(cluster)
    groups, status = summarize(args, runs)
    require(status != "invalid" and groups == report["groups"] and status == report["status"],
            "inconsistent capacity decision")
    return {"status": status, "profile": args.profile, "topology": report["topology"],
            "groups": groups, "verified": sum(r["measurement"]["verified"] for r in runs)}


def main(argv=None):
    args = arguments(argv)
    if args.reconcile:
        try:
            result = reconcile(args.reconcile)
        except (AttributeError, IndexError, KeyError, OSError, OverflowError, TypeError, ValueError) as error:
            result = {"status": "invalid", "error": str(error)}
        print(json.dumps(result, indent=2, sort_keys=True, allow_nan=False))
        return int(result["status"] in ("invalid", "below_target"))
    args.output_dir.mkdir(parents=True, exist_ok=True)
    if any(args.output_dir.iterdir()):
        raise SystemExit("output directory must be empty")
    path = args.output_dir / "summary.json"
    print(f"Queue report {path}", flush=True)
    report = {"status": "invalid", "runs": [], "profile": args.profile,
              "recovery_version": RECOVERY_VERSION,
              "settings": {k: getattr(args, k) for k in SETTINGS},
              "platform": platform.platform(), "python": platform.python_version()}
    try:
        report["storage"] = data_storage(args.data_root)
        args.build = selected_build(args, "queue_replica_probe")
        args.host = args.build / "bin" / "realm_mesh"
        args.probe = args.build / "tests" / "cpp" / "game" / "queue" / "queue_replica_probe"
        report["sha256"] = {p.name: digest(p) for p in (
            args.host, args.probe, args.etcd, Path(__file__),
            ROOT / "tests" / "scripts" / "login_acceptance_support.py",
            ROOT / "tests" / "scripts" / "queue_replica_report.py",
            *(ROOT / "tests" / "scripts" / f"queue_etcd_{suffix}.py"
              for suffix in ("cluster", "tls", "remote", "node")))}
        report["topology"] = {"location": "remote" if args.voters else "loopback",
                              "mutual_tls": args.tls}
        report["build_type"] = cmake_build_type(args.build)
        save(path, report)
        for number in range(1, args.rounds + 1):
            members = args.members if number % 2 else list(reversed(args.members))
            for ticks in args.ticks:
                for size in members:
                    report["runs"].append(scenario(args, size, ticks, number))
                    report["groups"], report["status"] = summarize(args, report["runs"])
                    save(path, report)
    except (Exception, KeyboardInterrupt) as error:
        report["status"] = "invalid"
        report["error"] = str(error) or "interrupted"
        print(report["error"], file=sys.stderr)
    finally:
        save(path, report)
    print(f"Queue result {report['status']} ({path})")
    return int(report["status"] in ("invalid", "below_target"))


if __name__ == "__main__":
    def interrupted(signum, frame):
        raise KeyboardInterrupt()

    signal.signal(signal.SIGTERM, interrupted)
    sys.exit(main())
