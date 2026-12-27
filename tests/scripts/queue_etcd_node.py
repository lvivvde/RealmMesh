import hashlib
import ipaddress
import json
import os
import platform
import select
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
from contextlib import ExitStack
from pathlib import Path


FILES = ("client-ca.crt", "server.crt", "server.key", "peer-ca.crt", "peer.crt", "peer.key")


def boot_proof(token):
    boot = Path("/proc/sys/kernel/random/boot_id").read_bytes().strip()
    return hashlib.sha256(token.encode() + boot).hexdigest()


def voter_command(binary, directory, name, client, peer, peers, token, tls):
    args = [binary, "--name", name, "--data-dir", directory,
            "--listen-client-urls", client, "--advertise-client-urls", client,
            "--listen-peer-urls", peer, "--initial-advertise-peer-urls", peer,
            "--initial-cluster", peers, "--initial-cluster-token", token,
            "--initial-cluster-state", "new", "--unsafe-no-fsync=false", "--log-level", "warn"]
    if tls:
        args.extend(["--client-cert-auth", "--trusted-ca-file", tls / "client-ca.crt",
                     "--cert-file", tls / "server.crt", "--key-file", tls / "server.key",
                     "--peer-client-cert-auth", "--peer-trusted-ca-file", tls / "peer-ca.crt",
                     "--peer-cert-file", tls / "peer.crt", "--peer-key-file", tls / "peer.key"])
    return args


def read_command():
    if not select.select([sys.stdin], [], [], 900)[0]:
        raise TimeoutError("controller idle")
    line = sys.stdin.buffer.readline(65536)
    if not line.endswith(b"\n"):
        raise EOFError
    return json.loads(line)


def reply(**state):
    print(json.dumps(state, allow_nan=False), flush=True)


def run(root):
    setup = read_command()
    address = str(ipaddress.IPv4Address(setup["address"]))
    peer_address = str(ipaddress.IPv4Address(setup["peer_address"]))
    token = setup["token"]
    binary = Path(__file__).resolve().with_name("etcd")
    storage = subprocess.check_output(["df", "-PT", root], text=True).splitlines()[-1].split()
    with ExitStack() as reservations:
        ports = []
        for host in (address, peer_address):
            listener = reservations.enter_context(socket.socket())
            listener.bind((host, 0))
            ports.append(listener.getsockname()[1])
        reply(ports=ports, boot=boot_proof(token), filesystem=storage[1], device=storage[0],
              free_bytes=shutil.disk_usage(root).free, kernel=platform.release(),
              architecture=platform.machine(), cpus=len(os.sched_getaffinity(0)),
              etcd=hashlib.sha256(binary.read_bytes()).hexdigest(),
              worker=hashlib.sha256(Path(__file__).read_bytes()).hexdigest())
        config = read_command()
    for name in FILES:
        (root / name).write_text(config["tls"][name])
    client = f"https://{address}:{ports[0]}"
    peer = f"https://{peer_address}:{ports[1]}"
    args = voter_command(binary, root / "data", config["name"], client, peer,
                         config["peers"], token, root)
    reply(configured=True)
    child = None
    try:
        while True:
            command = read_command()
            if command == "close":
                return
            if command == "start" and (child is None or child.poll() is not None):
                child = subprocess.Popen(args, stdin=subprocess.DEVNULL, stdout=sys.stderr,
                                         env={"PATH": os.defpath, "HOME": str(root)})
                reply(started=True)
                continue
            if child is None or child.poll() is not None:
                raise RuntimeError("voter exited")
            if command == "kill":
                child.kill()
                reply(code=child.wait(timeout=5))
            elif command == "cpu":
                fields = Path(f"/proc/{child.pid}/stat").read_text().rsplit(")", 1)[1].split()
                reply(seconds=(int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK"))
            elif command == "pause":
                child.send_signal(signal.SIGSTOP)
                deadline = time.monotonic() + 3
                while time.monotonic() < deadline:
                    event = os.waitid(os.P_PID, child.pid, os.WSTOPPED | os.WNOHANG)
                    if event and event.si_code == os.CLD_STOPPED and event.si_status == signal.SIGSTOP:
                        break
                    time.sleep(0.01)
                else:
                    raise RuntimeError("voter did not stop")
                reply(paused=True)
            elif command == "resume":
                child.send_signal(signal.SIGCONT)
                reply(resumed=True)
            else:
                raise ValueError("unexpected worker command")
    finally:
        if child is not None and child.poll() is None:
            child.kill()
            child.wait(timeout=5)


def interrupted(*_):
    raise InterruptedError


if __name__ == "__main__":
    os.umask(0o077)
    signal.signal(signal.SIGHUP, interrupted)
    signal.signal(signal.SIGTERM, interrupted)
    try:
        with tempfile.TemporaryDirectory(prefix="realm-queue-", dir=Path.home()) as folder:
            run(Path(folder))
        reply(cleaned=not Path(folder).exists())
    except (EOFError, InterruptedError, BrokenPipeError):
        sys.exit(1)
