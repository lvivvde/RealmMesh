#!/usr/bin/env python3
"""#186 隔离驱动实验。复用已构建 Ninja 预设的固定驱动，不修改产品构建。"""
import argparse
import json
import os
from pathlib import Path
import selectors
import shlex
import shutil
import socket
import subprocess
import tempfile
import time


def run(args, **kwargs):
    return subprocess.run(args, check=True, timeout=60, **kwargs)


def stop(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=2)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=5)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-dir', required=True, type=Path)
    parser.add_argument('--mongod', default=os.environ.get('REALMMESH_MONGOD_BINARY', shutil.which('mongod')))
    parser.add_argument('--output', required=True, type=Path)
    options = parser.parse_args()
    if not options.mongod:
        parser.error('--mongod is required when mongod is not in PATH')
    build = options.build_dir.resolve()
    output = options.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    source = Path(__file__).with_name('probe.cpp').resolve()
    obj, binary = output / 'probe.o', output / 'probe'
    entries = json.loads((build / 'compile_commands.json').read_text())
    entry = next(e for e in entries if e['file'].endswith('/support/mongodb_fixture.cpp'))
    compile_args = entry.get('arguments') or shlex.split(entry['command'])
    compile_args[compile_args.index('-o') + 1] = str(obj)
    compile_args[compile_args.index('-c') + 1] = str(source)
    # Ninja 输出来自构建配置，只解析 argv，不通过 shell 执行。
    commands = subprocess.check_output(['ninja', '-C', str(build), '-t', 'commands',
                                        'realmmesh_mongodb_fixture'], text=True)
    link = shlex.split(commands.strip().splitlines()[-1])
    if link[:2] == [':', '&&']:
        link = link[2:]
    if link[-2:] == ['&&', ':']:
        link = link[:-2]
    if any(token in ('&&', ';', '|') for token in link):
        raise RuntimeError('unsupported link command; use an existing Ninja dev build')
    link[link.index('-o') + 1] = str(binary)
    object_index = next(i for i, token in enumerate(link) if token.endswith('/mongodb_fixture.cpp.o'))
    link[object_index] = str(obj)
    with (output / 'build.log').open('w') as log:
        run(compile_args, cwd=entry['directory'], stdout=log, stderr=log)
        run(link, cwd=build, stdout=log, stderr=log)
    results = []
    for mode in ('sequence', 'abort', 'destroy', 'commit', 'isolated'):
        with tempfile.TemporaryDirectory(prefix='realmmesh-deadline-probe-') as directory:
            with socket.socket() as reservation:
                reservation.bind(('127.0.0.1', 0))
                port = reservation.getsockname()[1]
            mongo_log = (output / f'{mode}.mongod.log').open('w')
            mongo = subprocess.Popen([options.mongod, '--bind_ip', '127.0.0.1', '--port', str(port),
                                      '--dbpath', directory, '--replSet', 'rs0', '--setParameter',
                                      'enableTestCommands=1'], stdout=mongo_log, stderr=mongo_log)
            child = None
            try:
                with (output / f'{mode}.init.log').open('w') as log:
                    run([str(build / 'tests/cpp/support/realmmesh_mongodb_fixture'),
                         f'127.0.0.1:{port}', '30000'], stdout=log, stderr=log)
                if mode != 'isolated':
                    result = run([str(binary), str(port), mode], capture_output=True, text=True)
                    (output / f'{mode}.log').write_text(result.stdout + result.stderr)
                    data = json.loads(result.stdout.strip().splitlines()[-1])
                else:
                    child = subprocess.Popen([str(binary), str(port), mode], stdout=subprocess.PIPE,
                                             stderr=subprocess.DEVNULL, text=True)
                    with selectors.DefaultSelector() as selector:
                        selector.register(child.stdout, selectors.EVENT_READ)
                        if not selector.select(timeout=10) or child.stdout.readline().strip() != 'READY':
                            raise RuntimeError('isolated worker did not become ready')
                    start = time.monotonic()
                    # 验证已准备的进程本地回收；不伪称远端事务被撤销。
                    try:
                        child.wait(timeout=0.25)
                        raise RuntimeError('isolated worker returned before injected wait')
                    except subprocess.TimeoutExpired:
                        child.kill()
                        child.wait(timeout=2)
                    data = {'mode': mode, 'kill_and_reap_ms': round((time.monotonic() - start) * 1000),
                            'exit_code': child.returncode, 'reaped': child.poll() is not None}
                    child.stdout.close()
                results.append(data)
                print(json.dumps(data), flush=True)
            finally:
                if child is not None:
                    stop(child)
                stop(mongo)
                mongo_log.close()
    (output / 'results.json').write_text(json.dumps(results, indent=2) + '\n')


if __name__ == '__main__':
    main()
