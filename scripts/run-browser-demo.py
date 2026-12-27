#!/usr/bin/env python3
import argparse
from contextlib import ExitStack
import json
import os
from pathlib import Path
import secrets
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
DEMO = ROOT / "tools/browser-demo"


def allocate_ports(web_port):
    # 同时持有所有候选端口，避免操作系统在同一组配置内重复分配。
    names = ("etcd", "peer", "login", "queue", "realm", "gateway", "scene", "scene2",
             "login_metrics", "queue_metrics", "realm_metrics", "gateway_metrics",
             "scene_metrics", "scene2_metrics", "friend", "friend_metrics")
    with ExitStack() as stack:
        web = stack.enter_context(socket.socket())
        web.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        web.bind(("127.0.0.1", web_port))
        web.listen()
        ports = {}
        for name in names:
            sock = stack.enter_context(socket.socket())
            sock.bind(("127.0.0.1", 0))
            ports[name] = sock.getsockname()[1]
        return ports


def replace_config(path, replacements):
    source = path.read_text()
    for previous, replacement in replacements.items():
        if previous not in source:
            raise RuntimeError(f"演示配置与 {path.name} 不匹配：{previous}")
        source = source.replace(previous, replacement)
    path.write_text(source)


def npc_config(catalog_path):
    try:
        catalog = json.loads(catalog_path.read_text(encoding="utf-8"))

        def position(role):
            matches = [npc for npc in catalog["npcs"] if npc["id"] == role]
            if not matches:
                return None
            if len(matches) > 1:
                raise ValueError(f"需要唯一的 NPC {role}")
            shard, x, y = (matches[0][key] for key in ("sceneId", "x", "y"))
            if not all(type(value) is int for value in (shard, x, y)):
                raise ValueError(f"{role} 的分片与坐标必须是整数")
            if shard not in (1, 2) or not (0 <= x <= 10000 and 0 <= y <= 10000):
                raise ValueError(f"{role} 的分片或坐标越界")
            return f"{role} = {{ shard_id = {shard}, x = {x}, y = {y} }}"

        guide, keeper, trainer = (position(role) for role in ("guide", "keeper", "trainer"))
        letter = f"{guide}, {keeper}" if guide and keeper else "enabled = false"
        supply = trainer or "enabled = false"
        return f"expedition_letter = {{ {letter} }},\n        camp_supply = {{ {supply} }},"
    except (ValueError, KeyError, TypeError) as error:
        raise RuntimeError(f"场景目录 {catalog_path} 配置无效：{error}") from error


def configure(directory, ports, database, catalog_path):
    config = directory / "configs"
    shutil.copytree(ROOT / "configs", config, ignore=shutil.ignore_patterns("logs", "data"))
    changes = {
        "main.config": {'{ name = "login_verify" },': '{ name = "scene" },\n        { name = "friend" },\n        { name = "login_verify" },'},
        "common/discovery.lua": {"enabled = false": "enabled = true", ":2379": f":{ports['etcd']}"},
        "common/player_data.lua": {'database = "realmmesh"': f'database = "{database}"'},
        "services/login_verify.lua": {"listen_port = 0,": f"listen_port = {ports['login']},",
                                      "metrics_port = 9104": f"metrics_port = {ports['login_metrics']}"},
        "services/queue.lua": {"listen_port = 0,": f"listen_port = {ports['queue']},",
                               "metrics_port = 9105": f"metrics_port = {ports['queue_metrics']}",
                               ":2379": f":{ports['etcd']}"},
        "services/realm.lua": {
            "enable_friends = false": "enable_friends = true",
            "    realm = {": "    realm = {\n        " + npc_config(catalog_path),
            "scene = {\n            enabled = false": "scene = {\n            enabled = true",
            "port = 7200": f"port = {ports['scene']}",
            "targets = {},": ('targets = { { shard_id = 2, host = "127.0.0.1", '
                             f'port = {ports["scene2"]}, instance_id = "scene-dev-02", '
                             'server_identity = "scene-dev-02.scene.service", entry_x = 0, entry_y = 0 } },'),
            '"0.0.0.0"': '"127.0.0.1"',
            "listen_port = 7100": f"listen_port = {ports['realm']}",
            "metrics_port = 9102": f"metrics_port = {ports['realm_metrics']}",
        },
        "services/gateway.lua": {
            'protocol = "quic",\n            enabled = true': 'protocol = "quic",\n            enabled = false',
            '"0.0.0.0"': '"127.0.0.1"',
            "downstream_port = 7100": f"downstream_port = {ports['realm']}",
            "listen_port = 8000": f"listen_port = {ports['gateway']}",
            "metrics_port = 9103": f"metrics_port = {ports['gateway_metrics']}",
        },
        "services/friend.lua": {"listen_port = 7400": f"listen_port = {ports['friend']}",
                                "metrics_port = 9108": f"metrics_port = {ports['friend_metrics']}"},
        "services/scene.lua": {"listen_port = 7200": f"listen_port = {ports['scene']}",
                               "metrics_port = 9106": f"metrics_port = {ports['scene_metrics']}"},
    }
    for name, replacements in changes.items():
        replace_config(config / name, replacements)

    second = directory / "second-shard"
    shutil.copytree(config, second)
    replace_config(second / "services/scene.lua", {
        "shard_id = 1": "shard_id = 2", "scene-dev-01": "scene-dev-02",
        f"listen_port = {ports['scene']},": f"listen_port = {ports['scene2']},",
        f"metrics_port = {ports['scene_metrics']} }}": f"metrics_port = {ports['scene2_metrics']} }}",
    })
    return config, second


def service_environment(directory):
    tls = directory / "tls"
    subprocess.run(["bash", ROOT / "tests/scripts/generate_service_test_certs.sh", tls, "openssl"], check=True)
    subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
                    "-nodes", "-keyout", tls / "edge.key", "-out", tls / "edge.pem", "-days", "1",
                    "-subj", "/CN=localhost", "-addext", "subjectAltName=IP:127.0.0.1,DNS:localhost"],
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    material = json.loads(subprocess.check_output(["node", "-e", """
const pair = require('node:crypto').generateKeyPairSync('ed25519');
const {d,x} = pair.privateKey.export({format:'jwk'});
console.log(JSON.stringify([d,x].map(v=>Buffer.from(v,'base64url').toString('hex'))))
"""]))
    env = dict(os.environ, REALMMESH_ADMISSION_GRANT_KEY_SEED=material[0],
               REALMMESH_ADMISSION_GRANT_PUBLIC_KEY=material[1])
    for name in ["IDENTITY_KEY_SEED", "QUEUE_NUMBER_KEY_SEED", "ADMISSION_CONSUMPTION_DIGEST_KEY", "SESSION_TICKET_KEY"]:
        env["REALMMESH_" + name] = secrets.token_hex(32)
    for name, filename in {"TLS_CERTIFICATE_FILE":"edge.pem", "TLS_PRIVATE_KEY_FILE":"edge.key",
                           "SERVICE_CA_FILE":"ca.pem", "SCENE_CERTIFICATE_FILE":"scene.pem",
                           "SCENE_PRIVATE_KEY_FILE":"scene.key", "REALM_CERTIFICATE_FILE":"realm.pem",
                           "REALM_PRIVATE_KEY_FILE":"realm.key",
                           "FRIEND_CERTIFICATE_FILE":"friend.pem",
                           "FRIEND_PRIVATE_KEY_FILE":"friend.key"}.items():
        env["REALMMESH_" + name] = str(tls / filename)
    return env


def wait(process, probe, description):
    for _ in range(300):
        if process.poll() is not None:
            raise RuntimeError(f"{description} 已退出 ({process.returncode})")
        try:
            with probe():
                return
        except OSError:
            time.sleep(.1)
    raise RuntimeError(f"{description} 未就绪")


def run(preset, local_mongodb):
    build = Path(subprocess.check_output([ROOT / "scripts/build-dir.sh", "--preset", preset], text=True).strip())
    etcd = shutil.which("etcd") or ROOT / ".tools/etcd-v3.6.14/etcd"
    client = build / "tools/browser-demo/realm_browser_client"
    mesh = build / "bin/realm_mesh"
    for path in [client, mesh, etcd]:
        if not os.access(path, os.X_OK):
            raise RuntimeError(f"缺少 {path}；请先完成 README 中的构建和安装步骤。")
    subprocess.run(["node", "--input-type=module", "-e", "await import('ws')"], cwd=DEMO, check=True)
    processes = []
    with tempfile.TemporaryDirectory(prefix="realmmesh-browser-") as temporary:
        directory = Path(temporary)
        web_port = int(os.environ.get("REALMMESH_DEMO_PORT", "8787"))
        if not 1 <= web_port <= 65535:
            raise RuntimeError("REALMMESH_DEMO_PORT 必须在 1..65535 之间。")
        ports = allocate_ports(web_port)
        database = "realmmesh_browser_demo" if local_mongodb else "realmmesh"
        catalog_path = Path(os.environ.get("REALMMESH_DEMO_CATALOG", DEMO / "adventure.json")).resolve()
        config, second = configure(directory, ports, database, catalog_path)
        env = service_environment(directory)
        client_env = dict(os.environ, SSL_CERT_FILE=str(directory / "tls/edge.pem"),
                          REALMMESH_DEMO_REGISTER_DB=database, REALMMESH_DEMO_CATALOG=str(catalog_path))
        db_wrapper = [] if local_mongodb else [ROOT / "scripts/with-shared-mongodb.sh"]
        mesh_command = [*db_wrapper, mesh, "--tick-rate", "60"]
        if local_mongodb:
            uri = "mongodb://127.0.0.1:27017/?replicaSet=rs0"
            env["REALMMESH_MONGODB_URI"] = client_env["REALMMESH_MONGODB_URI"] = uri

        def start(args, **kwargs):
            process = subprocess.Popen(args, cwd=ROOT, **kwargs)
            processes.append(process)
            return process

        def wait_port(process, port):
            wait(process, lambda: socket.create_connection(("127.0.0.1", port), timeout=.2), f"服务端口 {port}")

        try:
            peer = f"http://127.0.0.1:{ports['peer']}"
            endpoint = f"http://127.0.0.1:{ports['etcd']}"
            registry = start([etcd, "--data-dir", directory/"etcd", "--listen-client-urls", endpoint,
                              "--advertise-client-urls", endpoint, "--listen-peer-urls", peer,
                              "--initial-advertise-peer-urls", peer, "--initial-cluster", "default="+peer,
                              "--log-level", "error"])
            wait(registry, lambda: urllib.request.urlopen(endpoint+"/health", timeout=.3), "etcd")
            shard = start([*mesh_command, "--config", second, "--service", "scene"],
                          env=dict(env, REALMMESH_SCENE_CERTIFICATE_FILE=str(directory / "tls/scene2.pem"),
                                   REALMMESH_SCENE_PRIVATE_KEY_FILE=str(directory / "tls/scene2.key")))
            wait_port(shard, ports["scene2"])
            services = start([*mesh_command, "--config", config], env=env)
            for name in ["login", "queue", "realm", "scene", "friend", "gateway"]:
                wait_port(services, ports[name])
            web = start([*db_wrapper, "node", DEMO/"server.mjs", client,
                         *(str(ports[name]) for name in ("login", "queue", "gateway"))], env=client_env)
            wait_port(web, web_port)
            while all(process.poll() is None for process in processes):
                time.sleep(.2)
            raise RuntimeError("演示子进程提前退出，请查看终端日志。")
        finally:
            for process in reversed(processes):
                if process.poll() is None:
                    process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(
        description="启动仅监听本机的双人演示；Ctrl-C 后回收本次启动的子进程。"
    )
    parser.add_argument("--preset", default="dev")
    parser.add_argument("--local-mongodb", action="store_true",
                        help="使用 127.0.0.1:27017 的 rs0 和独立持久数据库 realmmesh_browser_demo")
    os.umask(0o077)
    signal.signal(signal.SIGTERM, signal.default_int_handler)
    try:
        args = parser.parse_args()
        run(args.preset, args.local_mongodb)
    except KeyboardInterrupt:
        pass
    except (RuntimeError, OSError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
