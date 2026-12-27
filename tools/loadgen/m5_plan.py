import argparse
import hashlib
import json
import math
from pathlib import Path
import re
import subprocess
import sys


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def input_hashes(inputs):
    hashes = {}
    for item in inputs:
        name, sep, filename = item.partition("=")
        require(sep and re.fullmatch("[a-z][a-z0-9_-]{0,47}", name),
                "expected a named input such as config=FILE")
        require(name not in hashes, "repeated input")
        path = Path(filename)
        require(path.is_file() and path.stat().st_size, "input missing or empty")
        digest = hashlib.sha256()
        with path.open("rb") as source:
            for block in iter(lambda: source.read(1024 * 1024), b""):
                digest.update(block)
        hashes[name] = digest.hexdigest()
    return hashes


def source_state():
    def git(*args):
        return subprocess.check_output(["git", "-C", Path(__file__).resolve().parents[2], *args],
                                       stderr=subprocess.DEVNULL)
    commit, tree = git("rev-parse", "HEAD", "HEAD^{tree}").decode().splitlines()
    changes = git("diff", "--no-ext-diff", "--binary", "HEAD", "--")
    return {"revision": commit, "tree": tree,
            "tracked_diff_sha256": hashlib.sha256(changes).hexdigest()}


def split_accounts(start, robots, count):
    each, extra = divmod(robots, count)
    shards = []
    for index in range(count):
        size = each + (index < extra)
        shards.append({"shard_id": index, "account_start": start, "robots": size})
        start += size
    return shards


def validate_settings(run_id, start, robots, shards, profile):
    require(re.fullmatch("[a-zA-Z0-9_-]{1,64}", run_id), "invalid run ID")
    require(count(start) and count(robots) and 1 <= shards <= min(4096, robots)
            and robots <= 1_000_000,
            "expected 1..4096 non-empty shards and at most 1000000 robots")
    require(robots <= shards * 100000, "more than 100000 robots per shard")
    require(start <= 2**64 - robots, "invalid account range")
    numeric = {"concurrency", "ramp_seconds", "duration_seconds", "realm_hold_ms",
               "heartbeat_interval_ms"}
    require(profile.keys() == numeric | {"phase", "polling", "account_prefix"}
            and all(count(profile[key]) for key in numeric)
            and profile["phase"] == "full" and profile["polling"] == "client",
            "invalid local profile")
    require(re.fullmatch("[a-zA-Z0-9_-]{1,32}", profile["account_prefix"]), "invalid prefix")
    require(profile["ramp_seconds"] < profile["duration_seconds"] <= 86400,
            "invalid login window")
    require(1 <= profile["concurrency"] <= 256, "invalid login concurrency")
    require(0 < profile["heartbeat_interval_ms"] <= profile["realm_hold_ms"] <= 86400000,
            "expected at least one heartbeat within the hold interval")
    require(profile["heartbeat_interval_ms"] <= 10000, "heartbeat interval exceeds 10 seconds")


def freeze(args):
    profile = {
        "account_prefix": args.account_prefix,
        "phase": "full", "polling": "client", "concurrency": args.concurrency,
        "duration_seconds": args.duration, "ramp_seconds": args.ramp_seconds,
        "realm_hold_ms": args.realm_hold_ms,
        "heartbeat_interval_ms": args.heartbeat_interval_ms,
    }
    validate_settings(args.run_id, args.account_start, args.robots, args.shards, profile)
    plan = {
        "profile": profile,
        "schema_version": 1, "scope": "offline-preparation",
        "source": source_state(), "inputs": input_hashes(args.input),
        "run_id": args.run_id, "account_start": args.account_start,
        "robots": args.robots,
        "shards": split_accounts(args.account_start, args.robots, args.shards),
    }
    raw = (json.dumps(plan, sort_keys=True, indent=2) + "\n").encode()
    with args.output.open("xb") as output:
        output.write(raw)
    print(hashlib.sha256(raw).hexdigest())


PHASES = ("verify", "tickets", "poll", "attach", "handoff", "realm", "heartbeat")
TOTALS = ("completed", "failed", "skipped", "realm_entered", "unexpected_disconnects")
FAILURES = {"verify_rejected", "tickets_rejected", "poll_failed", "admit_timeout",
            "attach_rejected", "attach_timeout", "handoff_timeout", "handoff_rejected",
            "realm_rejected", "realm_timeout", "connection_error"}


def unique_object(pairs):
    result = dict(pairs)
    require(len(result) == len(pairs), "duplicate JSON field")
    return result


def read_json(raw):
    doc = json.loads(raw, object_pairs_hook=unique_object)
    require(isinstance(doc, dict), "expected a JSON object")
    return doc


def count(value):
    return type(value) is int and 0 <= value <= 2**64 - 1


def duration(value):
    return type(value) in (int, float) and math.isfinite(value) and value >= 0


def validate_report(report, identity):
    require(report.keys() == identity.keys() | set(TOTALS) |
            {"phases", "peak_realm_sessions", "last_realm_entry_ms"},
            "unexpected shard fields")
    require(isinstance(report["phases"], dict) and report["phases"].keys() == set(PHASES),
            "unexpected phases")
    for key, expected in identity.items():
        actual = report[key]
        if key in ("duration_seconds", "ramp_seconds"):
            require(duration(actual), "invalid duration")
        else:
            require(type(actual) is type(expected), "invalid shard field")
        require(actual == expected, "shard identity or settings do not match manifest")

    require(all(count(report[key]) for key in (*TOTALS, "peak_realm_sessions")),
            "invalid account or session count")
    entered, completed = report["realm_entered"], report["completed"]
    disconnected = report["unexpected_disconnects"]
    require(completed + report["failed"] + report["skipped"] == report["robots"],
            "account totals do not balance")
    require(disconnected <= report["failed"] and completed + disconnected == entered and
            completed <= report["peak_realm_sessions"] <= entered,
            "session totals do not balance")
    last = report["last_realm_entry_ms"]
    require(duration(last) and last <= report["duration_seconds"] * 1000 and
            (entered or last == 0), "invalid time of last entry")
    for name in PHASES:
        phase = report["phases"][name]
        require(isinstance(phase, dict) and
                phase.keys() == {"attempts", "failures", "by_kind", "p50_ms", "p99_ms", "max_ms"},
                "unexpected counters for " + name)
        attempts, failures = phase["attempts"], phase["failures"]
        breakdown = phase["by_kind"]
        require(count(attempts) and count(failures) and failures <= attempts and
                (attempts == 0 or report["skipped"] < report["robots"]) and
                isinstance(breakdown, dict) and breakdown.keys() <= FAILURES and
                all(count(n) and n > 0 for n in breakdown.values()) and
                sum(breakdown.values()) == failures, "invalid counters for " + name)
        latency = [phase[key] for key in ("p50_ms", "p99_ms", "max_ms")]
        require(all(map(duration, latency)) and latency == sorted(latency),
                "invalid latency for " + name)
        successes = attempts - failures
        if name == "realm":
            require(successes == entered, "Realm entry count mismatch")
        elif name == "heartbeat":
            require((attempts == 0 or entered > 0) and failures == disconnected and
                    successes >= 2 * completed,
                    "heartbeat count mismatch")
        else:
            require(successes >= entered, "missing successful phase: " + name)


def reconcile(args):
    raw = args.manifest.read_bytes()
    require(hashlib.sha256(raw).hexdigest() == args.sha256, "manifest digest mismatch")
    plan = read_json(raw)
    require(type(plan["schema_version"]) is int and plan["schema_version"] == 1
            and plan["scope"] == "offline-preparation" and isinstance(plan["profile"], dict)
            and isinstance(plan["shards"], list),
            "unsupported manifest")
    require(plan["inputs"] == input_hashes(args.input), "frozen input changed")
    require(plan["source"] == source_state(), "source changed")
    size = len(plan["shards"])
    validate_settings(plan["run_id"], plan["account_start"], plan["robots"], size, plan["profile"])
    require(size == len(args.reports), "incomplete shard set")
    expected = split_accounts(plan["account_start"], plan["robots"], size)
    require(expected == plan["shards"] and
            all(count(value) for shard in plan["shards"] for value in shard.values()),
            "invalid account ranges")
    remaining = {shard["shard_id"]: shard for shard in expected}
    digests = {}
    totals = dict.fromkeys(TOTALS, 0)
    phases = {name: {"attempts": 0, "failures": 0, "by_kind": {}} for name in PHASES}
    for path in args.reports:
        raw = path.read_bytes()
        report = read_json(raw)
        shard = remaining.pop(report["shard_id"], None)
        require(shard is not None, "unexpected or duplicate shard")
        identity = {"schema_version": 1, "run_id": plan["run_id"],
                    **plan["profile"], **shard}
        validate_report(report, identity)
        digests[shard["shard_id"]] = hashlib.sha256(raw).hexdigest()
        for key in totals:
            totals[key] += report[key]
        for name, phase in phases.items():
            observed = report["phases"][name]
            for key in ("attempts", "failures"):
                phase[key] += observed[key]
            for kind, amount in observed["by_kind"].items():
                phase["by_kind"][kind] = phase["by_kind"].get(kind, 0) + amount
    success = totals["completed"] == plan["robots"]
    print(json.dumps({"result": "local_complete" if success else "local_incomplete",
                      "run_id": plan["run_id"], "manifest_sha256": args.sha256,
                      "shard_sha256": digests,
                      "robots": plan["robots"], "phases": phases, **totals},
                     sort_keys=True))
    return 0 if success else 1


def main():
    parser = argparse.ArgumentParser(description="Offline M5 preparation only")
    commands = parser.add_subparsers(required=True)
    plan = commands.add_parser("freeze")
    plan.add_argument("--run-id", required=True)
    plan.add_argument("--robots", type=int, required=True)
    plan.add_argument("--shards", type=int, required=True)
    plan.add_argument("--account-start", type=int, default=0)
    plan.add_argument("--account-prefix", default="robot")
    plan.add_argument("--concurrency", type=int, default=2)
    plan.add_argument("--duration", type=int, default=20)
    plan.add_argument("--ramp-seconds", type=int, default=0)
    plan.add_argument("--realm-hold-ms", type=int, default=1200)
    plan.add_argument("--heartbeat-interval-ms", type=int, default=300)
    plan.add_argument("--output", type=Path, required=True)
    plan.add_argument("--input", action="append", default=[])
    plan.set_defaults(action=freeze)
    check = commands.add_parser("reconcile")
    check.add_argument("--manifest", type=Path, required=True)
    check.add_argument("--sha256", required=True)
    check.add_argument("--input", action="append", default=[])
    check.add_argument("reports", type=Path, nargs="+")
    check.set_defaults(action=reconcile)
    args = parser.parse_args()
    try:
        return args.action(args)
    except (KeyError, TypeError, ZeroDivisionError, OverflowError):
        parser.error("invalid or incomplete manifest or shard report")
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    sys.exit(main())
