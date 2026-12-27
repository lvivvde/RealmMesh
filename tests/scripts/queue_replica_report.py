import math

from queue_etcd_cluster import require, verify_quorum
from queue_etcd_remote import confirmed, verify_nodes


SETTINGS = ("members", "ticks", "rounds", "connections", "depth", "pipeline", "target")


def valid_workload(args):
    return (args.profile in ("capacity", "smoke", "follower") and
            (args.profile != "follower" or args.members == [3]) and
            all(type(getattr(args, k)) is int for k in SETTINGS[2:]) and
            all(isinstance(items, list) and items and all(type(i) is int for i in items)
                and len(set(items)) == len(items) for items in (args.members, args.ticks)) and
            set(args.members) <= {1, 3} and all(1 <= t <= 1000 for t in args.ticks) and
            1 <= args.connections <= 256 and 1 <= args.pipeline <= 16 and
            1 <= args.depth <= 1000000 // args.connections and args.depth % args.pipeline == 0 and
            args.rounds > 0 and args.target >= 1700)


def verify_topology(report, run):
    topology = run["topology"]
    expected = report["topology"]
    require(set(expected) == {"location", "mutual_tls"} and
            expected["location"] in ("loopback", "remote") and
            type(expected["mutual_tls"]) is bool and
            all(topology[k] == expected[k] for k in ("location", "mutual_tls")),
            "inconsistent Queue topology")
    if expected["location"] == "remote":
        require(confirmed(topology, run["members"]), "unconfirmed voter topology or cleanup")
        hashes = report["sha256"]
        verify_nodes(topology["hosts"], topology["controller_boot"],
                     hashes["etcd"], hashes["queue_etcd_node.py"])
    else:
        require(topology == expected, "invalid loopback topology")


def verify_costs(data, bootstrap):
    for label in ("connection", "progress"):
        latency = data[label]
        values = [latency[k] for k in ("p50_ms", "p95_ms", "p99_ms", "max_ms")]
        require(all(math.isfinite(v) and v >= 0 for v in values) and values == sorted(values),
                f"invalid {label} latency")
    cpu = data["cpu_seconds"]
    names = {member["name"] for member in bootstrap}
    require(set(cpu) == names | {"queue"} and
            all(math.isfinite(v) and v >= 0 for v in (*cpu.values(), data["client_cpu_seconds"])),
            "missing or invalid CPU cost")
    scale = 1e6 / data["verified"]
    require(math.isclose(data["queue_cpu_ms_per_thousand"], cpu["queue"] * scale) and
            math.isclose(data["voters_cpu_ms_per_thousand"], sum(cpu[k] for k in names) * scale,
                         abs_tol=1e-8), "inconsistent CPU cost")


def verify_members(rows, voters, absent=None):
    expected = {key for key, node in voters.items() if node["name"] != absent}
    require({row["member"] for row in rows} == expected and
            all(voters[row["member"]]["name"] == row["name"] and
                voters[row["member"]]["cluster"] == row["cluster"] for row in rows), "unexpected voter set")
    verify_quorum(rows, voters.keys())


def certificate(data, voters, issued, absent=None):
    rows = data["voters"]
    verify_members(rows, voters, absent)
    revision = data["revision"]
    require(data["issued"] == issued and 0 <= data["released"] <= issued and revision > 0
            and all(r["revision"] >= r["hash_revision"] == revision and r["mappings"] == issued
                    for r in rows) and len({r["hash"] for r in rows}) == 1,
            "inconsistent replica certificate")
    return data["released"]


def verify_terms(*memberships):
    term, leader = 0, None
    for rows in memberships:
        current = rows[0]
        require(type(current["term"]) is int and current["term"] > 0 and
                (current["term"] > term or current["term"] == term and current["leader"] == leader),
                "term regressed or leader changed in the same term")
        term, leader = current["term"], current["leader"]


def verify_snapshot_order(*snapshots):
    for before, after in zip(snapshots, snapshots[1:]):
        require(before["revision"] <= after["revision"], "snapshot revision regressed")
        if before["revision"] == after["revision"]:
            require(before["issued"] == after["issued"] and before["released"] == after["released"]
                    and before["voters"][0]["hash"] == after["voters"][0]["hash"],
                    "conflicting certificates at the same revision")


def verify_pause(run, voters, count):
    pause, snapshot = run["follower_pause"], run["after_kill"]
    before, caught = pause["before"], pause["caught_up"]
    verify_members(pause["majority"], voters, before["name"])
    verify_terms(run["bootstrap"], [before], pause["majority"], [caught], snapshot["voters"])
    require(before["member"] == caught["member"]
            and voters[before["member"]]["name"] == before["name"] == caught["name"]
            and before["cluster"] == caught["cluster"] == pause["majority"][0]["cluster"]
            and before["leader"] == caught["leader"] == pause["majority"][0]["leader"]
            and before["member"] != before["leader"], "invalid follower identity")
    start, resume, after = (pause[k] for k in ("paused", "resuming", "after"))
    require(0 < pause["paused_seconds"] and 0 <= pause["catchup_seconds"]
            and pause["paused_seconds"] + pause["catchup_seconds"] <= run["measurement"]["seconds"]
            and before["revision"] <= start["revision"] < resume["revision"]
            <= caught["revision"] <= after["revision"] < snapshot["revision"]
            and all(0 <= row["released"] <= row["issued"] for row in (start, resume, after))
            and start["released"] <= resume["released"] <= after["released"] <= snapshot["released"]
            and start["issued"] >= max(1, count // 4)
            and resume["issued"] - start["issued"] >= max(1, count // 4)
            and count * 3 // 5 <= resume["issued"] < after["issued"] < count,
            "invalid follower pause or catch-up")


def verify_recovery(run, follower, *, require_leader_proof=False):
    bootstrap = run["bootstrap"]
    voters = {row["member"]: row for row in bootstrap}
    names = {row["name"] for row in bootstrap}
    require(len(voters) == len(names) == run["members"], "missing voter")
    verify_members(bootstrap, voters)
    cluster = bootstrap[0]["cluster"]
    require(run["active"]["member"] == voters[bootstrap[0]["leader"]]["name"], "unexpected active endpoint")
    measurement = run["measurement"]
    count = measurement["verified"]
    replays = min(13, count)
    require(follower == ("follower_pause" in run), "unexpected follower scenario")
    if follower:
        verify_pause(run, voters, count)
    released = certificate(run["after_kill"], voters, count)
    cold = run["cold"]
    require(measurement["released"] <= released <= cold["released"] <= count
            and cold["member"] in names and cold["admitted"] is True
            and cold["next"] == count + 1 and cold["exact_replays"] == replays,
            "missing cold-start evidence")
    if len(voters) == 1:
        require(certificate(run["final"], voters, count + 1) >= cold["released"],
                "release regressed after restart")
        verify_snapshot_order(run["after_kill"], run["final"])
        verify_terms(bootstrap, run["after_kill"]["voters"], run["final"]["voters"])
        return cluster

    if require_leader_proof:
        require("before_stop" in run["majority"], "missing quorum before leader loss")
    verify_failover(run, voters, names, count, replays, cluster)
    return cluster


def verify_failover(run, voters, names, count, replays, cluster):
    cold, majority, minority = run["cold"], run["majority"], run["minority"]
    stopped = majority["stopped_leader"]
    before_stop = majority.get("before_stop", run["after_kill"]["voters"])
    verify_members(before_stop, voters)
    require(stopped == voters[before_stop[0]["leader"]]["name"] and stopped != cold["member"],
            "invalid stopped leader")
    verify_members(majority["membership"], voters, stopped)
    floor = certificate(majority["certificate"], voters, count + 2, stopped)
    if "before_stop" in majority:
        revision = max(row["revision"] for row in before_stop)
        require(run["after_kill"]["revision"] < revision < majority["certificate"]["revision"],
                "leader loss evidence outside the cold-start issuance interval")
    survivor = minority["survivor"]
    require(survivor["name"] == voters[survivor["member"]]["name"] == cold["member"]
            and survivor["leader"] == "0" and survivor["cluster"] == cluster
            and minority["issue_blocked"] is True and minority["refused"] == 2
            and cold["released"] <= floor <= minority["released"] <= count + 2,
            "inconsistent minority refusal evidence")

    restored, outage = run["restored"], run["endpoint_loss"]
    verify_members(restored["membership"], voters)
    require(type(survivor["term"]) is int and
            majority["certificate"]["voters"][0]["term"] <= survivor["term"] <= restored["membership"][0]["term"],
            "inconsistent minority term")
    issued = restored["certificate"]["issued"]
    require(issued in (count + 2, count + 3) and restored["blocked_before_restart"] is True
            and restored["next"] == count + 3 and restored["exact_replays"] == replays
            and minority["released"] <= certificate(restored["certificate"], voters, issued)
            <= restored["released"] <= issued, "inconsistent quorum restoration")
    endpoint = outage["stopped"]
    verify_members(outage["membership"], voters, endpoint)
    verify_members(outage["rejoined"], voters)
    require(restored["cold"]["member"] == stopped == endpoint and
            outage["cold"]["member"] in names - {endpoint}
            and outage["issue_blocked"] is True and outage["exact_replays"] == replays
            and outage["next"] == count + 4
            and restored["released"] <= outage["released"]
            <= certificate(outage["certificate"], voters, count + 3, endpoint)
            <= certificate(run["final"], voters, count + 4), "inconsistent endpoint recovery")
    verify_snapshot_order(run["after_kill"], majority["certificate"], restored["certificate"],
                          outage["certificate"], run["final"])
    verify_terms(run["bootstrap"], run["after_kill"]["voters"], before_stop, majority["membership"],
                 majority["certificate"]["voters"], restored["membership"],
                 restored["certificate"]["voters"], outage["membership"],
                 outage["certificate"]["voters"], outage["rejoined"], run["final"]["voters"])
