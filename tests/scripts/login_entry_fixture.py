import base64
import http.client
import json
import re
import secrets
import shutil
import subprocess
from collections import Counter
from contextlib import closing
from pathlib import Path

from queue_etcd_cluster import encoded, eventually, isolated_environment, loopback_ports, require, stop


ROOT = Path(__file__).resolve().parents[2]
SERVICES = ("login_verify", "queue", "realm", "gateway")
METRICS = {
    "login_verify": {"verified": "verify_issue_duration_seconds_count"},
    "queue": {
        "issued": "tickets_issued_total", "released": "released_number",
        "queued": "queue_length_est", "in_flight": "issue_in_flight",
        "blocked": "issue_blocked", "batches": "admit_batches_total",
    },
    "gateway": {
        "reserved": 'edge_credential_result_total{result="reserved"}',
        "fetched": 'edge_fetch_result_total{result="succeeded"}',
        "throttled": 'edge_credential_ingress_rejected_total{reason="source_throttled"}',
        "fetch_retries": "edge_fetch_retry_total", "handoffs": "edge_handoffs_total",
        **{stage: f'edge_sessions{{stage="{stage}"}}' for stage in ("pending", "fetching", "handed_off")},
    },
    "realm": {"entries": "realm_entries_total", "active": "realm_sessions_active",
              "heartbeats": "realm_heartbeats_total"},
}
LAZY = {"verified", "batches", "fetched"}


def read_limits(config):
    result = {}
    for name, fields in {
        "queue": ("release_step", "release_interval_seconds", "admit_grace_seconds"),
        "gateway": ("pipeline_fetch_capacity", "source_rate_per_second", "source_burst"),
        "login_verify": ("verify_workers", "verify_capacity"),
    }.items():
        content = (config / f"services/{name}.lua").read_text()
        for key in fields:
            value, = re.findall(rf"^\s*{key}\s*=\s*(\d+),", content, re.MULTILINE)
            result[key] = int(value)
    return result


def configure(config, endpoint, ports, metrics, mongo_port, robots, credential):
    shutil.copytree(ROOT / "configs", config)

    def replace(name, *fields):
        path = config / (name + ".lua")
        text = path.read_text()
        for before, after in fields:
            require(before in text, f"unexpected fixture field in {name}")
            text = text.replace(before, after)
        path.write_text(text)

    replace("common/discovery", ("enabled = false", "enabled = true"),
            ("required = false", "required = true"), ("http://127.0.0.1:2379", endpoint))
    replace("common/player_data", ("127.0.0.1:27017", f"127.0.0.1:{mongo_port}"),
            ('uri_environment = "REALMMESH_MONGODB_URI",', ""),
            ('database = "realmmesh"', 'database = "entry_fixture"'))
    player_data = (config / "common/player_data.lua").read_text()
    require("uri_environment" not in player_data and 'credential_hash_cost = "interactive"' in player_data
            and f'uri = "mongodb://127.0.0.1:{mongo_port}/?replicaSet=rs0"' in player_data,
            "expected isolated player data and interactive credential cost")
    with (config / "common/accounts.lua").open("w") as accounts:
        print("return { accounts = {", file=accounts)
        for n in range(robots):
            print(f'{{ account = "robot-{n}", credential = "{credential}", whitelisted = true }},',
                  file=accounts)
        print("} }", file=accounts)
    for service, port, monitor in (("login_verify", 0, 9104), ("queue", 0, 9105),
                                   ("realm", 7100, 9102), ("gateway", 8000, 9103)):
        replace(f"services/{service}",
                (f"listen_port = {port},", f"listen_port = {ports[service]},"),
                (f"metrics_port = {monitor},", f"metrics_port = {metrics[service]},"))
    for name in ("realm", "gateway"):
        replace(f"services/{name}", ("0.0.0.0", "127.0.0.1"))
    replace("services/gateway", ("downstream_port = 7100", f"downstream_port = {ports['realm']}"))
    replace("services/queue", ("http://127.0.0.1:2379", endpoint))


def counter(raw, name, optional=False):
    values = [line[len(name) + 1:] for line in raw.splitlines() if line.startswith(name + " ")]
    if not values and optional:
        return 0
    require(len(values) == 1 and re.fullmatch(r"[0-9]+", values[0]), f"invalid metric {name}")
    return int(values[0])


def sample_counters(service, raw):
    return {name: counter(raw, series, name in LAZY) for name, series in METRICS[service].items()}


def gateway_overruns_at_entry(logs, timeline):
    values = [row.get("gateway_overruns") for row in timeline]
    require(all(type(value) is int and value >= 0 for value in values)
            and all(a <= b for a, b in zip(values, values[1:])), "invalid Gateway overrun samples")
    for label, value in (("before", values[0]), ("after", values[-1])):
        snapshot = (logs / f"gateway.{label}").read_text()
        require(counter(snapshot, "frame_overrun_total") == value, "Gateway overrun snapshot mismatch")
    return next(value for value, row in zip(values, timeline)
                if row["entries"] == timeline[-1]["entries"]) - values[0]


def verifier_pressure(before, after):
    name = "verify_busy_total"
    if not any(line.startswith(name + " ") for raw in (before, after) for line in raw.splitlines()):
        return {}
    busy = counter(after, name) - counter(before, name)
    require(busy >= 0, "verifier busy counter regressed")
    return {"verify_busy": busy}


def frame_metrics(logs, first, last):
    frames = {}
    pressure = {}
    for name in SERVICES:
        before, after = ((logs / f"{name}.{label}").read_text() for label in ("before", "after"))
        for raw, row in ((before, first), (after, last)):
            require(all(row[key] == value for key, value in sample_counters(name, raw).items()),
                    f"{name} metric snapshot and timeline disagree")
        if name == "login_verify":
            pressure = verifier_pressure(before, after)
        frames[name] = {
            key: counter(after, series) - counter(before, series)
            for key, series in (("ticks", "frame_work_duration_seconds_count"),
                                ("overruns", "frame_overrun_total"))
        }
        require(frames[name]["ticks"] > 0 and 0 <= frames[name]["overruns"] <= frames[name]["ticks"],
                f"invalid frame counts for {name}")
    gateway = (logs / "gateway.after").read_text()
    failures = sum(int(value) for status, value in re.findall(
        r'^edge_fetch_result_total\{result="([^"]+)"\} ([0-9]+)$', gateway, re.MULTILINE)
                   if status != "succeeded")
    return {**pressure, "frames": frames, "fetch_failures": failures,
            "source_closures": counter(gateway,
                'edge_credential_ingress_rejected_total{reason="sustained_abuse"}'),
            "store_unavailable": counter(gateway,
                'edge_credential_result_total{result="store_unavailable"}'),
            "fetch_backpressure": counter(gateway, "edge_fetch_submit_backpressure_total"),
            "handoff_backpressure": counter(gateway,
                'edge_runtime_command_backpressure_total{command="handoff"}')}


def mongo_environment(root):
    return dict(isolated_environment(), HOME=str(root), MONGOSH_DISABLE_TELEMETRY="1")


def service_environment(args, cluster):
    env = isolated_environment()
    if cluster.tls:
        env.update(cluster.tls.env)
    keys = json.loads(subprocess.check_output([args.mongosh, "--nodb", "--norc", "--quiet", "--eval", """
const pair = require("crypto").generateKeyPairSync("ed25519");
const {d, x} = pair.privateKey.export({format: "jwk"});
print(JSON.stringify([d, x].map(value => Buffer.from(value, "base64url").toString("hex"))));
"""], env=mongo_environment(cluster.root), timeout=20))
    certs = args.build / "tests/cpp/test-tls"
    env.update(REALMMESH_ADMISSION_GRANT_KEY_SEED=keys[0], REALMMESH_ADMISSION_GRANT_PUBLIC_KEY=keys[1],
               REALMMESH_TLS_CERTIFICATE_FILE=str(certs / "certificate.pem"),
               REALMMESH_TLS_PRIVATE_KEY_FILE=str(certs / "private-key.pem"))
    for name in ("IDENTITY_KEY_SEED", "QUEUE_NUMBER_KEY_SEED", "ADMISSION_CONSUMPTION_DIGEST_KEY",
                 "SESSION_TICKET_KEY"):
        env["REALMMESH_" + name] = secrets.token_hex(32)
    return env


def mongo_binaries():
    script = """set -eu
realmmesh_mongodb_root="$PWD"
source scripts/lib/mongodb-tools.sh
realmmesh_mongod_binary
realmmesh_mongosh_binary
"""
    binaries = subprocess.check_output(["bash", "-c", script], text=True, cwd=ROOT).splitlines()
    return tuple(Path(p).resolve() for p in binaries)


def range_values(member, key, prefix=False, revision=None):
    body = {"key": encoded(key)}
    if prefix:
        require(key.endswith("/"), "invalid prefix")
        body["range_end"] = encoded(key[:-1] + "0")
    if revision is not None:
        body["revision"] = str(revision)
    reply = member.post("kv/range", body)
    require(not reply.get("more") and int(reply.get("count", 0)) == len(reply.get("kvs", [])),
            "incomplete etcd range")
    return {base64.b64decode(kv["key"]).decode(): json.loads(base64.b64decode(kv["value"]))
            for kv in reply.get("kvs", [])}


def budget_lease_revision(member):
    keys = [encoded(key) for name in ("gateway", "realm") for key in (
        f"/realmmesh/services/{name}/{name}-dev-01",
        f"/realmmesh/budgets/service/{name}/{name}-dev-01/budget")]
    reply = member.post("kv/txn", {"success": [{"requestRange": {"key": k}} for k in keys]})
    responses = reply["responses"]
    require(len(responses) == len(keys), "incomplete budget lease snapshot")
    leases = []
    for key, response in zip(keys, responses):
        rows = response["response_range"].get("kvs", [])
        require(len(rows) == 1 and rows[0]["key"] == key, "registration or budget missing")
        lease = int(rows[0].get("lease", 0))
        require(lease != 0, "unleased registration or budget")
        leases.append(lease)
    require(leases[::2] == leases[1::2], "budget and registration leases differ")
    return int(reply["header"]["revision"])


def budget_publish_failures(logs):
    failures = {}
    for service in ("gateway", "realm"):
        events = Counter()
        with (logs / f"{service}.log").open() as stream:
            for line in stream:
                if '"event_name"' not in line:
                    continue
                row = json.loads(line)
                if row.get("service_name") == service:
                    events[row["event_name"]] += 1
        require(events["service_started"] == events["service_stopped"] == 1,
                f"incomplete {service} event log")
        failures[service] = events["instance_budget_publish_failed"]
    return failures


def budgets(member):
    prefix = "/realmmesh/budgets/service/"
    rows = range_values(member, prefix, True)
    expected = {prefix + name + f"/{name}-dev-01/budget": name for name in ("gateway", "realm")}
    require(rows.keys() == expected.keys(), "waiting for live Gateway and Realm budgets")
    result = {expected[k]: v for k, v in rows.items()}
    require(result["gateway"]["fetch_free"] > 0 and
            all(row["conn_free"] > 0 for row in result.values()), "no free Admission Budget")
    return result


class Services:
    def __init__(self, args, cluster, leader, stack):
        self.args, self.root, self.logs = args, cluster.root, cluster.logs
        self.leader, self.stack = leader, stack
        ports = loopback_ports(9)
        self.ports = dict(zip(SERVICES, ports[:4]))
        self.metrics = dict(zip(SERVICES, ports[4:8]))
        self.member = f"127.0.0.1:{ports[-1]}"
        self.credential = secrets.token_hex(16)
        self.config = self.root / "configs"
        configure(self.config, leader.client, self.ports, self.metrics, ports[-1], args.robots,
                  self.credential)
        self.env = service_environment(args, cluster)
        self.children = {}
        self.sample_number = 0

    def launch(self, name, command, env):
        with (self.logs / (name + ".log")).open("wb") as log:
            child = subprocess.Popen(command, cwd=self.root, env=env, stdout=log, stderr=log,
                                     start_new_session=True)
        self.stack.callback(stop, child)
        self.children[name] = child

    def start(self):
        data = self.root / "db"
        data.mkdir()
        self.launch("mongod", [self.args.mongod, "--replSet", "rs0", "--bind_ip", "127.0.0.1",
                               "--port", self.member.split(":")[1], "--dbpath", data, "--nounixsocket",
                               "--wiredTigerCacheSizeGB", "0.25"], isolated_environment())
        initializer = self.args.build / "tests/cpp/support/realmmesh_mongodb_fixture"
        with (self.logs / "init.log").open("wb") as log:
            subprocess.run([initializer, self.member, "30000"], check=True, timeout=35,
                           stdout=log, stderr=log, env=isolated_environment())
        for service in SERVICES:
            command = [self.args.host, "--config", self.config, "--service", service]
            if service == "queue":
                command.extend(["--tick-rate", str(self.args.ticks)])
            self.launch(service, command, self.env)
            eventually(lambda: self.scrape(service), self.args.startup_timeout, service)
        return {"accounts": self.accounts(),
                "budgets": eventually(lambda: budgets(self.leader), 15, "Admission Budget")}

    def accounts(self):
        shell = """const a = db.accounts;
print(JSON.stringify({total:a.countDocuments({}), verified:a.countDocuments({
    whitelisted:true,banned:false,credential_hash:{$type:"string"}}),
    distinct:a.distinct("account_name").length, primary:db.hello().isWritablePrimary}))"""
        env = mongo_environment(self.root)
        raw = subprocess.check_output([self.args.mongosh, "--norc", "--quiet",
                                      f"mongodb://{self.member}/entry_fixture?replicaSet=rs0",
                                      "--eval", shell], text=True, env=env, timeout=20,
                                      stderr=subprocess.DEVNULL)
        data = json.loads(raw)
        require(data["primary"] is True and all(data[k] == self.args.robots for k in
                ("total", "verified", "distinct")), "unexpected test accounts or primary")
        return data

    def scrape(self, name):
        for child, process in self.children.items():
            if process.poll() is not None:
                raise RuntimeError(f"{child} exited, see {child}.log")
        status = "none"
        try:
            connection = http.client.HTTPConnection("127.0.0.1", self.metrics[name], timeout=2)
            with closing(connection):
                connection.request("GET", "/metrics")
                response = connection.getresponse()
                status = response.status
                raw = response.read().decode()
        except (OSError, http.client.HTTPException, UnicodeError):
            ready = "unavailable"
        else:
            series = rf'^realmmesh_service_ready\{{service_name="{name}",service_instance="[^"]+"\}} '
            values = re.findall(series + "(.*)$", raw, re.MULTILINE)
            if status == 200 and values == ["1"]:
                return raw
            ready = "invalid" if values else "missing"
            if values in (["0"], ["1"]):
                ready = values[0]
        raise ValueError(f"{name} /metrics sample={self.sample_number} http={status} ready={ready}")

    def sample(self, label=None):
        self.sample_number += 1
        row = {}
        for service in METRICS:
            raw = self.scrape(service)
            if label:
                (self.logs / f"{service}.{label}").write_text(raw)
            row.update(sample_counters(service, raw))
            if service == "gateway":
                row["gateway_overruns"] = counter(raw, "frame_overrun_total")
        return row
