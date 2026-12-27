import hashlib
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

from queue_etcd_cluster import require
from queue_etcd_remote import RemoteNode


ROOT = Path(__file__).resolve().parents[2]


def save(path, value):
    temporary = path.with_suffix(".tmp")
    temporary.write_text(json.dumps(value, indent=2, sort_keys=True, allow_nan=False) + "\n")
    temporary.replace(path)


def digest(path):
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            value.update(chunk)
    return value.hexdigest()


def data_storage(root):
    root.mkdir(parents=True, exist_ok=True)
    device = subprocess.check_output(["df", "-P", root], text=True).splitlines()[-1].split()[0]
    if sys.platform.startswith("linux"):
        fs = subprocess.check_output(["stat", "-f", "-c", "%T", root], text=True).strip()
        if fs == "ext2/ext3":
            fs = subprocess.check_output(["df", "-PT", root], text=True).splitlines()[-1].split()[1]
    else:
        mounts = subprocess.check_output(["mount"], text=True).splitlines()
        fs = next(line.rsplit(" (", 1)[1].split(",")[0] for line in mounts
                  if line.startswith(device + " on "))
    require(fs not in ("tmpfs", "ramfs", "devtmpfs", "hugetlbfs") and
            not device.startswith(("/dev/ram", "/dev/zram")), "etcd data requires disk storage")
    return {"device": device, "filesystem": fs, "unsafe_no_fsync": False,
            "free_bytes": shutil.disk_usage(root).free}


def cmake_build_type(build):
    with (build / "CMakeCache.txt").open() as stream:
        return next((line.strip().split("=", 1)[1] for line in stream
                     if line.startswith("CMAKE_BUILD_TYPE:") and "=" in line), "") or "unknown"


def selected_build(args, *targets):
    shell = r'''
set -eu
source scripts/lib/build-dir.sh
source scripts/lib/build-jobs.sh
realmmesh_require_preset_name "$1"
realmmesh_resolve_build_jobs "$2"
cmake_bin="$(realmmesh_find_cmake "$PWD")"
if [[ -n "$3" ]]; then
    build="$3"
else
    if [[ "$4" == build ]]; then "$cmake_bin" --preset "$1" >&2; fi
    build="$(realmmesh_resolve_build_dir "$PWD" "$1")"
fi
if [[ "$4" == build ]]; then
    "$cmake_bin" --build "$build" --parallel "$realmmesh_build_jobs" --target "${@:5}" >&2
fi
printf '%s\n' "$build"
'''
    with (args.output_dir / "build.log").open("w") as log:
        result = subprocess.run(
            ["bash", "-c", shell, "acceptance", args.preset, args.jobs or "",
             str(args.build_dir.resolve()) if args.build_dir else "",
             "skip" if args.skip_build else "build", *targets],
            cwd=ROOT, stdout=subprocess.PIPE, stderr=log, text=True)
    require(result.returncode == 0, "build failed, see build.log")
    return Path(result.stdout.strip()).resolve()


def cpu_seconds(child):
    if isinstance(child, RemoteNode):
        return child.request("cpu")["seconds"]
    pid = child.pid
    if sys.platform.startswith("linux"):
        fields = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
        return (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")
    clock = subprocess.check_output(["ps", "-p", str(pid), "-o", "time="], text=True).strip()
    total = 0.0
    for field in clock.split(":"):
        total = total * 60 + float(field)
    return total
