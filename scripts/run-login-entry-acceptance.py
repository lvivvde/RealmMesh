import argparse
import json
import os
import platform
import secrets
import signal
import subprocess
import sys
import tempfile
import time
from contextlib import ExitStack
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "tests/scripts"), str(ROOT / "tools/loadgen")]
from entry_report import GAUGES, summarize, verify_evidence
from login_acceptance_support import cmake_build_type, cpu_seconds, data_storage, digest, save, selected_build
from login_entry_fixture import (SERVICES, Services, budget_lease_revision, budget_publish_failures,
                                 frame_metrics, gateway_overruns_at_entry, mongo_binaries,
                                 range_values, read_limits)
from m5_plan import count, duration, read_json, split_accounts, validate_settings
from queue_etcd_cluster import Cluster, SNAPSHOT, eventually, isolated_environment, require, stop, verify_quorum
from queue_etcd_remote import confirmed, load_voters, verify_nodes


def arguments(argv=None):
    parser = argparse.ArgumentParser(description="Full Login Chain admission and Realm session pressure")
    parser.add_argument("--reconcile", type=Path, help="recheck an existing round offline")
    build = parser.add_mutually_exclusive_group()
    build.add_argument("--build-dir", type=Path)
    build.add_argument("--preset", default="dev")
    parser.add_argument("--jobs")
    parser.add_argument("--skip-build", action="store_true")
    parser.add_argument("--output-dir", type=Path, default=ROOT / ".local/acceptance" /
                        f"login-entry-{time.strftime('%Y%m%dT%H%M%SZ', time.gmtime())}-{os.getpid()}")
    parser.add_argument("--etcd", type=Path, default=Path(os.environ.get(
        "REALMMESH_ETCD_BINARY", ROOT / ".tools/etcd-v3.6.14/etcd")))
    parser.add_argument("--tls", action="store_true")
    parser.add_argument("--voters", type=Path)
    parser.add_argument("--ssh-config", type=Path)
    parser.add_argument("--profile", choices=("smoke", "pressure"), default="smoke")
    parser.add_argument("--members", type=int, choices=(1, 3))
    parser.add_argument("--ticks", type=int, default=25)
    parser.add_argument("--rounds", type=int)
    parser.add_argument("--robots", type=int)
    parser.add_argument("--shards", type=int)
    parser.add_argument("--shard-start-interval-ms", type=int, default=0,
                        help="spacing between planned shard launches from the start of the run")
    parser.add_argument("--concurrency", type=int, help="parallel login workers per shard")
    parser.add_argument("--duration", type=int)
    parser.add_argument("--ramp-seconds", type=int, default=0)
    parser.add_argument("--realm-hold-ms", type=int)
    parser.add_argument("--heartbeat-interval-ms", type=int)
    parser.add_argument("--startup-timeout", type=int, default=240)
    args = parser.parse_args(argv)
    if args.reconcile:
        return args
    if args.voters:
        args.voters = load_voters(args.voters)
        args.tls = True
    elif args.ssh_config:
        parser.error("--ssh-config requires --voters")
    args.members = args.members or (3 if args.voters else 1)
    smoke = args.profile == "smoke"
    for key, value in (("rounds", 1 if smoke else 3), ("robots", 12 if smoke else 250),
                       ("shards", 2 if smoke else 8), ("concurrency", 3 if smoke else 8),
                       ("duration", 25), ("realm_hold_ms", 2000 if smoke else 8000),
                       ("heartbeat_interval_ms", 500 if smoke else 2000)):
        if getattr(args, key) is None:
            setattr(args, key, value)
    args.etcd = args.etcd.resolve()
    args.output_dir = args.output_dir.resolve()
    args.limits = read_limits(ROOT / "configs")
    if args.shard_start_interval_ms < 0 or (args.shard_start_interval_ms and args.shards < 2):
        parser.error("shard start interval must be non-negative and requires multiple shards")
    launch_ms = (args.shards - 1) * args.shard_start_interval_ms
    window_ms = launch_ms + (args.duration + 20) * 1000 + args.realm_hold_ms
    if (args.rounds < 1 or not 1 <= args.ticks <= 1000 or args.startup_timeout <= 0
            or window_ms >= args.limits["admit_grace_seconds"] * 1000):
        parser.error("invalid rounds, ticks or observation window for the configured grant lifetime")
    try:
        plan_for(args)
    except ValueError as error:
        parser.error(str(error))
    return args


def plan_for(args):
    profile = {
        "phase": "full", "polling": "client", "account_prefix": "robot",
        "concurrency": args.concurrency, "ramp_seconds": args.ramp_seconds,
        "duration_seconds": args.duration, "realm_hold_ms": args.realm_hold_ms,
        "heartbeat_interval_ms": args.heartbeat_interval_ms,
    }
    run = "entry-" + secrets.token_hex(8)
    validate_settings(run, 0, args.robots, args.shards, profile)
    return {"run_id": run, "robots": args.robots, "profile": profile,
            "members": args.members, "ticks": args.ticks, "source": "loopback",
            "topology": "remote" if args.voters else "loopback", "mutual_tls": args.tls,
            "shards": split_accounts(0, args.robots, args.shards), "limits": args.limits,
            "shard_start_interval_ms": args.shard_start_interval_ms,
            "check_budget_leases": True,
            "release_step": args.limits["release_step"],
            "gateway_fetch_capacity": args.limits["pipeline_fetch_capacity"]}


def start_agents(services, plan, shard):
    endpoints = {name.replace("_", "-"): "127.0.0.1:" + str(services.ports[name])
                 for name in ("login_verify", "queue", "gateway")}
    flags = {**endpoints, **plan["profile"], **shard,
             "run_id": plan["run_id"], "credential_env": "ENTRY_CREDENTIAL"}
    flags["duration"] = flags.pop("duration_seconds")
    command = [services.args.agent, "--report-json"]
    for key, value in flags.items():
        command.extend(["--" + key.replace("_", "-"), str(value)])
    base = services.logs / f"shard-{shard['shard_id']}"
    with base.with_suffix(".json").open("xb") as output, base.with_suffix(".log").open("xb") as log:
        process = subprocess.Popen(command, cwd=services.root, start_new_session=True,
                                   stdout=output, stderr=log,
                                   env=dict(isolated_environment(), ENTRY_CREDENTIAL=services.credential))
    services.stack.callback(stop, process)
    return process


def resources(services):
    if not sys.platform.startswith("linux"):
        return {}
    result = {}
    for name, child in services.children.items():
        proc = Path("/proc") / str(child.pid)
        status = (proc / "status").read_text().splitlines()
        rss = next(int(line.split()[1]) for line in status if line.startswith("VmRSS:"))
        result[name] = {"rss_kib": rss, "fds": len(list((proc / "fd").iterdir()))}
    return result


def measure(services, plan):
    cpu = {name: cpu_seconds(child) for name, child in services.children.items()}
    baseline = services.sample("before")
    with (services.logs / "timeline.jsonl").open("x", buffering=1) as out:
        print(json.dumps(dict(baseline, seconds=0, resources=resources(services))), file=out)
        starts = []
        processes = []
        interval = plan["shard_start_interval_ms"] / 1000
        shards = plan["shards"]
        deadline = ((len(shards) - 1) * interval + services.args.duration
                    + services.args.realm_hold_ms / 1000 + 20)
        next_sample = 0
        launched = None
        last = None
        start = time.monotonic()
        while True:
            now = time.monotonic() - start
            while len(processes) < len(shards) and now >= len(processes) * interval:
                starts.append(now)
                processes.append(start_agents(services, plan, shards[len(processes)]))
                now = time.monotonic() - start
            if launched is None and len(processes) == len(shards):
                launched = now
            if now < next_sample:
                wake = next_sample if launched is not None else min(next_sample, len(processes) * interval)
                time.sleep(wake - now)
                continue
            finished = launched is not None and all(p.poll() is not None for p in processes)
            if finished and last is None:
                last = now
            final = finished and now - last > 0.4
            row = services.sample("after" if final else None)
            row["resources"] = resources(services)
            now = time.monotonic() - start
            print(json.dumps(dict(row, seconds=now)), file=out)
            if final and not any(row[k] for k in GAUGES):
                break
            if now >= deadline or (finished and now > last + 10):
                raise TimeoutError("agents or live sessions failed to finish")
            next_sample = now + 0.1
    codes = [p.returncode for p in processes]
    require(all(code in (0, 1) for code in codes), "agent crashed or configuration invalid")
    return {"started_all_shards_seconds": launched, "shard_start_seconds": starts, "exit_codes": codes,
            "cpu_seconds": {name: cpu_seconds(child) - cpu[name]
                            for name, child in services.children.items()}}


def launch_metrics(plan, proof, shards, timeline):
    starts = proof.get("shard_start_seconds")
    launched = proof.get("started_all_shards_seconds")
    spacing = plan["shard_start_interval_ms"]
    elapsed = timeline[-1]["seconds"]
    require(count(spacing) and isinstance(starts, list)
            and len(starts) == len(plan["shards"]) == len(shards)
            and duration(launched) and launched <= elapsed and all(map(duration, starts))
            and all(a <= b for a, b in zip(starts, starts[1:])) and starts[-1] <= launched,
            "invalid shard start observations")
    delays = [value - index * (spacing / 1000) for index, value in enumerate(starts)]
    require(min(delays) >= 0, "shard started before planned offset")
    started = accounts = 0
    for row in timeline:
        while started < len(starts) and starts[started] <= row["seconds"]:
            accounts += shards[started]["robots"]
            started += 1
        require(row["issued"] <= accounts and row["entries"] <= accounts,
                "issuance or entry exceeds accounts available at shard start")
    for start, shard in zip(starts, shards):
        last = shard["last_realm_entry_ms"]
        hold = plan["profile"]["realm_hold_ms"] if shard["completed"] else 0
        minimum_ms = last + hold if shard["completed"] == shard["realm_entered"] else max(last, hold)
        require(minimum_ms <= (elapsed - start) * 1000 + 1,
                "shard start leaves no time for entry or hold")
    return {"last_shard_started_s": starts[-1], "max_shard_start_delay_ms": max(delays) * 1000}


def prove(cluster, leader):
    store = cluster.certify(cluster.members)
    revision = store["revision"]
    snapshot = range_values(leader, SNAPSHOT, revision=revision)[SNAPSHOT]
    rows = range_values(leader, "/realmmesh/admission/consumption/", True, revision)
    require(all(v["state"] in ("consumed", "reserved") for v in rows.values()),
            "invalid consumption record")
    return {"store": store, "release_batches": snapshot["release_batches"],
            "budget_lease_revision": eventually(lambda: budget_lease_revision(leader), 5,
                                                 "Admission Budget leases"),
            "consumption": {state: sum(v["state"] == state for v in rows.values())
                            for state in ("consumed", "reserved")}}


def input_digests(logs):
    names = ["plan.json", "timeline.jsonl"]
    names.extend(f"{name}.{label}" for name in SERVICES for label in ("before", "after"))
    names.extend(p.name for p in logs.glob("shard-*.json"))
    return {name: digest(logs / name) for name in names}


def verify_cluster(plan, proof):
    topology = proof["topology"]
    size = plan["members"]
    require(type(size) is int and size in (1, 3) and plan["topology"] in ("loopback", "remote")
            and topology["location"] == plan["topology"] and type(plan["mutual_tls"]) is bool
            and topology["mutual_tls"] is plan["mutual_tls"], "topology mismatch")
    if plan["topology"] == "remote":
        require(confirmed(topology, size), "remote topology not confirmed")
        hosts = topology["hosts"]
        expected = plan.get("voter_sha256", hosts[0])
        verify_nodes(hosts, topology["controller_boot"], expected["etcd"], expected["worker"])
    else:
        require(set(topology) == {"location", "mutual_tls"}, "invalid loopback topology")
    store = proof["store"]
    bootstrap = proof["bootstrap"]
    voters = store["voters"]
    initial = {r["member"]: r for r in bootstrap}
    require(len(bootstrap) == len(initial) == len(voters) == size
            and {r["name"] for r in bootstrap} == {f"voter{i}" for i in range(size)},
            "inconsistent voter identity")
    verify_quorum(bootstrap, initial.keys())
    verify_quorum(voters, initial.keys())
    for current in voters:
        before = initial[current["member"]]
        require(all(before[k] == current[k] for k in ("name", "cluster", "version"))
                and before["revision"] <= store["revision"] <= current["revision"]
                and before["applied"] <= current["applied"],
                "inconsistent voter identity or progress")
        require(0 < before["term"] <= current["term"]
                and (before["term"] < current["term"] or before["leader"] == current["leader"]),
                "inconsistent leader or Raft term")


def reconcile(logs):
    plan, proof = (read_json((logs / f"{name}.json").read_text()) for name in ("plan", "proof"))
    require(proof["run_id"] == plan["run_id"], "mixed run evidence")
    verify_cluster(plan, proof)
    files = {logs / f"shard-{shard['shard_id']}.json" for shard in plan["shards"]}
    require(files == set(logs.glob("shard-*.json")), "unexpected shard reports")
    require(proof["sha256"] == input_digests(logs), "evidence digest mismatch")
    shards = [read_json((logs / f"shard-{i}.json").read_text()) for i in range(len(files))]
    require(proof["exit_codes"] == [int(r["completed"] != r["robots"]) for r in shards],
            "agent exit codes do not match reports")
    with (logs / "timeline.jsonl").open() as lines:
        timeline = [read_json(line) for line in lines]
    result = summarize(plan, shards, timeline)
    verify_evidence(plan, result, proof)
    if plan.get("check_budget_leases"):
        require(proof["budget_lease_revision"] >= proof["store"]["revision"],
                "missing final budget lease check")
        failures = budget_publish_failures(logs)
        require(failures == proof["budget_publish_failures"], "budget publish events changed")
        result["budget_publish_failures"] = failures
    result.update(frame_metrics(logs, timeline[0], timeline[-1]))
    if "shard_start_interval_ms" in plan:
        result.update(launch_metrics(plan, proof, shards, timeline))
        result["gateway_overruns_by_last_entry"] = gateway_overruns_at_entry(logs, timeline)
    result["peak_resources"] = {
        name: {key: max(row["resources"][name][key] for row in timeline) for key in counters}
        for name, counters in timeline[0]["resources"].items()}
    return dict(result, run_id=plan["run_id"], robots=plan["robots"])


def scenario(args, number):
    case = f"round-{number}"
    logs = args.output_dir / case
    logs.mkdir(mode=0o700)
    print(f"Login {case} starting", flush=True)
    plan = plan_for(args)
    if args.voters:
        plan["voter_sha256"] = {"etcd": digest(args.etcd),
                                "worker": digest(ROOT / "tests/scripts/queue_etcd_node.py")}
    save(logs / "plan.json", plan)
    result = {"status": "invalid"}
    proof = None
    try:
        with ExitStack() as stack:
            root = Path(stack.enter_context(tempfile.TemporaryDirectory(
                prefix="entry-", dir=args.output_dir)))
            cluster = stack.enter_context(Cluster(args.etcd, args.members, root, logs, args.tls,
                                                  args.voters, args.ssh_config))
            proof = {"run_id": plan["run_id"], "topology": cluster.topology}
            membership = cluster.quorum(cluster.members)
            proof["bootstrap"] = membership
            leader = next(m for m in cluster.members if m.member_id == membership[0]["leader"])
            services = Services(args, cluster, leader, stack)
            proof.update(services.start())
            save(logs / "proof.json", proof)
            print(f"Login {case} running {args.robots} robots", flush=True)
            proof.update(measure(services, plan))
            proof.update(prove(cluster, leader))
            proof["sha256"] = input_digests(logs)
        proof["budget_publish_failures"] = budget_publish_failures(logs)
        save(logs / "proof.json", proof)
        result = reconcile(logs)
        print(f"Login {case} {result['status']} {result['completed']}/{args.robots} "
              f"peak={result['peak_active']} entries/s={result['entries_per_second']:.2f} "
              f"budget_publish_failures={sum(result['budget_publish_failures'].values())}",
              flush=True)
    except Exception as error:
        result["error"] = str(error)
        print(f"Login {case} invalid ({error})", file=sys.stderr, flush=True)
    finally:
        save(logs / "result.json", result)
        if result["status"] == "invalid" and proof and proof["topology"].get("cleanup_confirmed"):
            save(logs / "proof.json", proof)
    return result


def main(argv=None):
    args = arguments(argv)
    if args.reconcile:
        try:
            report = reconcile(args.reconcile)
        except (AttributeError, IndexError, KeyError, OSError, OverflowError, TypeError, ValueError) as error:
            report = {"status": "invalid", "error": str(error)}
        print(json.dumps(report, indent=2, sort_keys=True, allow_nan=False))
        return {"complete": 0, "incomplete": 1, "invalid": 2}[report["status"]]
    args.output_dir.mkdir(parents=True, exist_ok=True, mode=0o700)
    if any(args.output_dir.iterdir()):
        raise SystemExit("output directory must be empty")
    path = args.output_dir / "summary.json"
    print(f"Login report {path}", flush=True)
    report = {"profile": args.profile, "rounds": args.rounds, "status": "invalid", "runs": [],
              "platform": platform.platform(), "python": platform.python_version()}
    try:
        report["storage"] = data_storage(args.output_dir)
        args.build = selected_build(args, "realm_mesh", "realm_mesh_loadgen",
                                    "realmmesh_mongodb_fixture", "realmmesh_test_tls_identity")
        report["build_type"] = cmake_build_type(args.build)
        args.host = args.build / "bin/realm_mesh"
        args.agent = args.build / "bin/realm_mesh_loadgen"
        args.mongod, args.mongosh = mongo_binaries()
        report["sha256"] = {p.name: digest(p) for p in (
            args.host, args.agent, args.mongod, args.mongosh, args.etcd, Path(__file__),
            ROOT / "tools/loadgen/entry_report.py", ROOT / "tools/loadgen/m5_plan.py",
            *(ROOT / "tests/scripts" / (name + ".py") for name in (
                "login_acceptance_support", "login_entry_fixture", "queue_etcd_cluster",
                "queue_etcd_remote", "queue_etcd_node", "queue_etcd_tls")))}
        save(path, report)
        for number in range(1, args.rounds + 1):
            report["runs"].append(scenario(args, number))
            save(path, report)
        statuses = {r["status"] for r in report["runs"]}
        report["status"] = ("invalid" if "invalid" in statuses else
                            "incomplete" if "incomplete" in statuses else "complete")
    except (Exception, KeyboardInterrupt) as error:
        report["error"] = str(error) or "interrupted"
        print(report["error"], file=sys.stderr)
    finally:
        save(path, report)
    return {"complete": 0, "incomplete": 1, "invalid": 2}[report["status"]]


if __name__ == "__main__":
    def interrupted(signum, frame):
        raise KeyboardInterrupt()

    signal.signal(signal.SIGTERM, interrupted)
    sys.exit(main())
