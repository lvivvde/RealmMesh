from collections import Counter

from m5_plan import PHASES, TOTALS, count, duration, require, split_accounts, validate_report, validate_settings


COUNTERS = ("verified", "issued", "released", "batches", "reserved", "fetched", "handoffs",
            "entries", "heartbeats", "throttled", "fetch_retries")
GAUGES = ("active", "queued", "in_flight", "pending", "fetching", "handed_off")
STAGES = ("verified", "issued", "released", "handoffs", "entries")


def clients(plan, shards):
    expected = plan["shards"]
    profile = plan["profile"]
    validate_settings(plan["run_id"], 0, plan["robots"], len(expected), profile)
    require(expected == split_accounts(0, plan["robots"], len(expected))
            and len(shards) == len(expected), "accounts or shards do not match plan")
    for shard, report in zip(expected, shards):
        validate_report(report, {"schema_version": 1, "run_id": plan["run_id"], **profile, **shard})
    result = {key: sum(r[key] for r in shards) for key in TOTALS}
    result["phases"] = {}
    for name in PHASES:
        phase = [s["phases"][name] for s in shards]
        causes = Counter()
        for record in phase:
            causes.update(record["by_kind"])
        result["phases"][name] = {
            "attempts": sum(p["attempts"] for p in phase),
            "failures": sum(p["failures"] for p in phase),
            "by_kind": dict(causes),
            "worst_shard_p99_ms": max(p["p99_ms"] for p in phase),
            "max_ms": max(p["max_ms"] for p in phase),
        }
    return result


def observe(plan, timeline):
    require(len(timeline) >= 2, "missing server samples")
    maxima = {name: 0 for name in GAUGES}
    times = {name: 0 for name in STAGES}
    by_deadline = {}
    previous = None
    batches = []
    maximum_gap = 0
    all_online_since = None
    all_online_observed = 0
    limit = min(plan["release_step"], plan["gateway_fetch_capacity"])
    for row in timeline:
        require(duration(row.get("seconds")) and all(
            count(row.get(name)) for name in (*COUNTERS, *GAUGES, "blocked")),
            "missing or invalid sample")
        require(row["blocked"] == 0, "uncertain Queue issuance")
        require(row["issued"] - row["released"] == row["queued"], "inconsistent queue length")
        require(row["active"] <= row["entries"] <= plan["robots"], "invalid active session count")
        if row["active"] == plan["robots"]:
            if all_online_since is None:
                all_online_since = row["seconds"]
            all_online_observed = max(all_online_observed, row["seconds"] - all_online_since)
        else:
            all_online_since = None
        if row["seconds"] <= plan["profile"]["duration_seconds"]:
            by_deadline = {name: row[name] for name in STAGES}
        if previous is None:
            require(row["seconds"] == 0 and not any(row[k] for k in (*COUNTERS, *GAUGES)),
                    "unclean baseline")
        else:
            gap = row["seconds"] - previous["seconds"]
            require(0 < gap <= 1, "sample gap or clock reset")
            maximum_gap = max(maximum_gap, gap)
            require(all(row[k] >= previous[k] for k in COUNTERS), "counter reset")
            batch = row["released"] - previous["released"]
            require(row["batches"] - previous["batches"] == int(batch > 0) and batch <= limit,
                    "release batch does not match watermark or budget")
            if batch:
                batches.append(batch)
            for name in STAGES:
                if row[name] > previous[name]:
                    times[name] = row["seconds"]
            for name in GAUGES:
                maxima[name] = max(maxima[name], row[name])
        previous = row
    require(not any(previous[k] for k in GAUGES), "session or Queue did not drain")
    result = {k: previous[k] for k in COUNTERS}
    result.update({"peak_" + k: value for k, value in maxima.items()})
    result.update({name + "_per_second": previous[name] / end if end else 0
                   for name, end in times.items()})
    result.update(max_batch=max(batches, default=0), release_sizes=batches, last_observed_seconds=times,
                  by_deadline=by_deadline,
                  all_online_observed_s=all_online_observed, maximum_sample_gap_ms=maximum_gap * 1000,
                  elapsed_seconds=previous["seconds"], samples=len(timeline))
    return result


def summarize(plan, shards, timeline):
    result = clients(plan, shards)
    result.update(observe(plan, timeline))
    successes = {name: p["attempts"] - p["failures"] for name, p in result["phases"].items()}
    require(plan["robots"] >= result["verified"] >= result["issued"] == result["released"]
            >= result["reserved"] >= result["handoffs"] >= result["entries"]
            >= result["realm_entered"] and result["fetched"] >= result["handoffs"],
            "server totals do not reconcile")
    require(result["verified"] >= successes["verify"]
            and result["issued"] >= successes["tickets"]
            and result["handoffs"] >= successes["handoff"]
            and result["entries"] <= result["phases"]["realm"]["attempts"]
            and successes["heartbeat"] <= result["heartbeats"] <= result["phases"]["heartbeat"]["attempts"]
            and result["peak_active"] <= result["entries"], "client/server discrepancy")
    complete = result["completed"] == plan["robots"]
    if complete:
        require(result["heartbeats"] == successes["heartbeat"] and result["peak_active"] > 0,
                "missing live Realm sessions or heartbeat discrepancy")
    result["status"] = "complete" if complete else "incomplete"
    return result


def verify_evidence(plan, result, proof):
    cpu = proof.get("cpu_seconds")
    require(isinstance(cpu, dict) and cpu.keys() == {"login_verify", "queue", "gateway", "realm", "mongod"}
            and all(map(duration, cpu.values())), "missing or invalid service CPU time")
    accounts, budgets = proof["accounts"], proof["budgets"]
    require(accounts.get("primary") is True and all(accounts.get(k) == plan["robots"]
            for k in ("total", "verified", "distinct")), "unverified MongoDB accounts")
    require(budgets.keys() == {"realm", "gateway"} and all(
            row.get("conn_free", 0) > 0 for row in budgets.values()) and
            budgets["gateway"].get("fetch_free") == plan["gateway_fetch_capacity"],
            "unexpected Admission Budget")
    store = proof["store"]
    voters = store["voters"]
    bootstrap = proof["bootstrap"]
    require(len(bootstrap) == plan["members"] and len({v["cluster"] for v in bootstrap}) == 1
            and {(v["member"], v["cluster"]) for v in voters}
            == {(v["member"], v["cluster"]) for v in bootstrap}, "cluster membership changed")
    require(store["issued"] == result["issued"] and store["released"] == result["released"]
            and len(voters) == len({v["member"] for v in voters}) == plan["members"]
            and len({v["hash"] for v in voters}) == 1 and store["revision"] > 0
            and all(v["hash_revision"] == store["revision"] and v["mappings"] == result["issued"]
                    for v in voters), "etcd revision, hash or watermark mismatch")
    batches = proof["release_batches"]
    require(len(batches) == result["batches"], "release history missing")
    next_number = 1
    for batch, size in zip(batches, result["release_sizes"]):
        require(batch["first_number"] == next_number and batch["last_number"] == next_number + size - 1,
                "release history differs from observed watermarks")
        next_number += size
    consumption = proof["consumption"]
    require(consumption.keys() == {"consumed", "reserved"} and all(map(count, consumption.values()))
            and result["handoffs"] <= consumption["consumed"] <= result["reserved"]
            and consumption["consumed"] + consumption["reserved"] <= result["reserved"],
            "Admission Grant consumption mismatch")
