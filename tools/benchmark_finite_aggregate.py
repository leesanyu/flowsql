"""Run the finite aggregate comparison with the FLOWSQL_AGGREGATE_PROBE test build."""
import argparse
import json
import math
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
from contextlib import contextmanager

import httpx
import psutil

ROOT = Path(__file__).resolve().parents[1]
CASES = {
    **{f'group{g}': (10_000_000, g, 'pass', 1) for g in (1, 100, 10_000, 100_000)},
    'hist': (10_000_000, 10_000, 'hist', 1),
    'triple': (10_000_000, 10_000, 'triple', 1),
    'window': (10_000_000, 28_800, 'window', 1),
    **{f'parallel{p}': (1_000_000, 1_000, 'pass', p) for p in (1, 4, 8)},
}


@contextmanager
def worker_fixture(root, log, enabled):
    if not enabled:
        yield 0, None
        return
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0))
        port = listener.getsockname()[1]
    (root / 'operators').mkdir()
    env = dict(os.environ, PYTHONPATH=str(ROOT / 'src/python'), OPENBLAS_NUM_THREADS='1', OMP_NUM_THREADS='1')
    with log.open('w') as out:
        worker = subprocess.Popen([sys.executable, '-m', 'flowsql.worker', '--port', str(port),
                                   '--operators-dir', root / 'operators'], env=env, stdout=out, stderr=out)
        try:
            deadline = time.monotonic() + 15
            with httpx.Client(timeout=0.2, trust_env=False) as client:
                while worker.poll() is None and time.monotonic() < deadline:
                    try:
                        if client.get(f'http://127.0.0.1:{port}/operators/python/health').is_success:
                            break
                    except httpx.HTTPError:
                        pass  # startup only, bounded by the readiness deadline
                    time.sleep(0.05)
                else:
                    raise RuntimeError(f'Worker readiness failed, see {log}')
            yield port, psutil.Process(worker.pid)
        finally:
            worker.terminate()
            worker.wait(timeout=5)


def rss(process):
    try:
        return process.memory_info().rss
    except psutil.NoSuchProcess:
        return 0  # short-lived worker child exited during sampling


def run(executable, folder, case, mode):
    n, groups, kind, parallel = CASES[case]
    log = folder / f'{case}-{mode}.log'
    memory = []
    with tempfile.TemporaryDirectory(prefix='flowsql_aggregate_') as tmp, log.open('w') as out:
        with worker_fixture(Path(tmp), log.with_suffix('.worker.log'), kind in ('hist', 'window')) as (port, worker):
            cmd = [executable, str(port), tmp, mode, str(n), str(groups), kind, str(parallel)]
            with subprocess.Popen(cmd, stdout=out, stderr=out) as job:
                scheduler = psutil.Process(job.pid)
                while job.poll() is None:
                    stamp = time.monotonic_ns()
                    total = rss(worker) + sum(map(rss, worker.children(recursive=True))) if worker else 0
                    memory.append((stamp, rss(scheduler), total))
                    time.sleep(0.01)
                if job.returncode:
                    raise RuntimeError(f'{case} {mode} failed, see {log}')
    samples = []
    for line in log.read_text().splitlines():
        if not line.startswith('SAMPLE '):
            continue
        _, r, start, end, agg, work, save, size, reads, calls, actual, snapshots, digest = line.split()
        start, end = int(start), int(end)
        data = [(s, w) for t, s, w in memory if start <= t <= end]
        samples.append(dict(case=case, mode=mode, round=int(r), start=start, end=end, ms=(end-start)/1e6,
                            agg=float(agg), work=float(work), save=float(save), size=int(size),
                            reads=int(reads), calls=int(calls), groups=int(actual), snapshots=int(snapshots),
                            scheduler=max(s for s, w in data), worker=max(w for s, w in data), digest=digest))
    if any(sum(s['round'] == r for s in samples) != parallel for r in range(6)):
        raise ValueError(f'incomplete samples: {log}')
    return samples


def summarize(samples, rounds):
    data = [s for s in samples if s['round'] in rounds]

    def rank(field, q=0.5):
        return sorted(s[field] for s in data)[math.ceil(q * len(data)) - 1]

    elapsed = sum(max(s['end'] for s in data if s['round'] == r) -
                  min(s['start'] for s in data if s['round'] == r) for r in rounds)
    return [rank('ms'), rank('ms', .95), rank('agg'), rank('work'), rank('save'), rank('size'),
            max(s['scheduler'] for s in data)/2**20, max(s['worker'] for s in data)/2**20, len(data)*1e9/elapsed]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('executable', type=Path)
    parser.add_argument('folder', type=Path)
    parser.add_argument('--case', choices=CASES, action='append')
    args = parser.parse_args()
    args.folder.mkdir(parents=True, exist_ok=True)
    report = ['case phase mode p50_ms p95_ms aggregate_ms work_ms snapshot_ms bytes scheduler_MiB worker_MiB chains/s']
    for case in args.case or CASES:
        pair = {}
        for mode in ('direct', 'split'):
            print(time.strftime('%T'), case, mode, flush=True)
            samples = run(args.executable, args.folder, case, mode)
            pair[mode] = samples
            (args.folder / f'{case}-{mode}.json').write_text(json.dumps(samples, indent=2))
            for phase, rounds in [('cold', [0]), ('warm', range(1, 6))]:
                values = summarize(samples, rounds)
                report.append(f'{case} {phase} {mode} ' + ' '.join(f'{v:.3f}' for v in values))
        if len({s['digest'] for samples in pair.values() for s in samples}) != 1:
            raise ValueError(f'{case} result mismatch')
    (args.folder / 'summary.txt').write_text('\n'.join(report) + '\n')
    print('\n'.join(report))


if __name__ == '__main__':
    main()
