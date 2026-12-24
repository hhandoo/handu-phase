#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Kill test for project saving.

Starts hp_kill_child, which saves a project in a loop, kills it at a random moment
(TerminateProcess on Windows, SIGKILL elsewhere), and then checks that the bundle holds a
complete document of either the last generation the child reported as committed or the one
it was writing. Repeats for the requested number of iterations in one bundle folder under the
system's temporary folder.

Usage: kill_test.py <path to hp_kill_child> [--iterations N] [--bytes B] [--seed S]
                    [--max-delay-ms MS] [--folder DIR]
The iteration count defaults to the HP_KILL_TEST_ITERATIONS environment variable, else 100.
"""

from __future__ import annotations

import argparse
import os
import queue
import random
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path


def run(cmd: list[str], timeout: float = 120.0) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, check=False)


def reader(stream, out: queue.Queue) -> None:
    for line in stream:
        out.put(line.strip())
    out.put(None)


def one_kill(child: str, folder: Path, size: int, next_gen: int, delay: float) -> tuple[int, int, int]:
    """Runs one writer until killed. Returns (last committed, lines seen, exit code)."""
    proc = subprocess.Popen(
        [child, "write", str(folder), str(size), str(next_gen)],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    lines: queue.Queue = queue.Queue()
    t = threading.Thread(target=reader, args=(proc.stdout, lines), daemon=True)
    t.start()
    # Wait for "ready" so that the kill lands inside the save loop, not in process start-up.
    first = lines.get(timeout=60)
    if first != "ready":
        proc.kill()
        proc.wait()
        raise RuntimeError(f"writer did not start: {first!r} {proc.stderr.read() if proc.stderr else ''}")
    time.sleep(delay)
    # The writer only stops when it is killed; one that has already exited failed a save.
    if proc.poll() is not None:
        err = proc.stderr.read() if proc.stderr else ""
        raise RuntimeError(f"writer exited by itself with code {proc.returncode}: {err.strip()}")
    proc.kill()
    code = proc.wait(timeout=60)
    t.join(timeout=60)
    last = next_gen - 1
    seen = 0
    while True:
        try:
            line = lines.get_nowait()
        except queue.Empty:
            break
        if line is None:
            break
        if line.startswith("committed "):
            last = int(line.split()[1])
            seen += 1
    if proc.stderr:
        proc.stderr.close()
    if proc.stdout:
        proc.stdout.close()
    return last, seen, code


def calibrate(child: str, folder: Path, size: int, next_gen: int) -> tuple[float, int]:
    """Measures the time of one save cycle. Returns (seconds per save, last committed)."""
    proc = subprocess.Popen(
        [child, "write", str(folder), str(size), str(next_gen)],
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        text=True,
    )
    lines: queue.Queue = queue.Queue()
    t = threading.Thread(target=reader, args=(proc.stdout, lines), daemon=True)
    t.start()
    stamps: list[float] = []
    last = next_gen - 1
    deadline = time.monotonic() + 120
    while len(stamps) < 6 and time.monotonic() < deadline:
        try:
            line = lines.get(timeout=5)
        except queue.Empty:
            continue
        if line is None:
            break
        if line.startswith("committed "):
            stamps.append(time.monotonic())
            last = int(line.split()[1])
    proc.kill()
    proc.wait(timeout=60)
    t.join(timeout=60)
    while True:  # drain lines written before the kill
        try:
            line = lines.get_nowait()
        except queue.Empty:
            break
        if line is None:
            break
        if line.startswith("committed "):
            last = int(line.split()[1])
    if proc.stdout:
        proc.stdout.close()
    if len(stamps) < 2:
        raise RuntimeError("the writer did not commit during calibration")
    return (stamps[-1] - stamps[0]) / (len(stamps) - 1), last


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("child")
    ap.add_argument("--iterations", type=int, default=int(os.environ.get("HP_KILL_TEST_ITERATIONS", "100")))
    ap.add_argument("--bytes", type=int, default=256 * 1024)
    ap.add_argument("--seed", type=int, default=None)
    ap.add_argument("--max-delay-ms", type=float, default=None,
                    help="longest wait before a kill (default: four save cycles, measured)")
    ap.add_argument("--folder", type=Path, default=None, help="parent folder for the bundle")
    args = ap.parse_args()
    args.child = str(Path(args.child).resolve())

    seed = args.seed if args.seed is not None else random.SystemRandom().randrange(1 << 32)
    rng = random.Random(seed)
    print(f"kill test: {args.iterations} iterations, {args.bytes} bytes per document, seed {seed}")

    parent = Path(tempfile.mkdtemp(prefix="hp-kill-", dir=args.folder))
    folder = parent / "bundle"
    failures = 0
    recovered = 0
    in_flight = 0
    committed_total = 0
    try:
        r = run([args.child, "init", str(folder), str(args.bytes)])
        if r.returncode != 0:
            print(f"init failed ({r.returncode}): {r.stdout}{r.stderr}")
            return 2
        per_save, current = calibrate(args.child, folder, args.bytes, 1)
        v = run([args.child, "verify", str(folder), str(args.bytes)])
        if v.returncode != 0:
            print(f"verify after calibration failed: {v.stdout}{v.stderr}")
            return 1
        current = int(v.stdout.split()[1])
        max_delay = args.max_delay_ms / 1000.0 if args.max_delay_ms is not None else 4 * per_save
        print(f"one save cycle takes {per_save * 1000:.1f} ms; kills land 0 to {max_delay * 1000:.1f} ms "
              f"after the writer starts its loop")
        for i in range(args.iterations):
            delay = rng.uniform(0.0, max_delay)
            last, seen, code = one_kill(args.child, folder, args.bytes, current + 1, delay)
            committed_total += seen
            v = run([args.child, "verify", str(folder), str(args.bytes)])
            words = v.stdout.split()
            if v.returncode != 0 or len(words) < 3 or words[0] != "generation":
                print(f"iteration {i}: CORRUPT after kill (exit {code}, delay {delay * 1000:.1f} ms): "
                      f"{v.stdout.strip()} {v.stderr.strip()}")
                failures += 1
                break
            gen = int(words[1])
            if gen not in (last, last + 1):
                print(f"iteration {i}: generation {gen}, expected {last} or {last + 1}")
                failures += 1
                break
            if gen == last + 1:
                in_flight += 1  # the kill landed after the rename but before "committed"
            if words[2] == "recovered":
                recovered += 1
            current = gen
        else:
            if committed_total == 0:
                print("kill test FAILED: the writer never reported a committed save")
                return 1
            print(f"kill test passed: {args.iterations} kills, {committed_total} saves committed, "
                  f"{in_flight} kills after the rename, {recovered} recoveries")
            return 0
        print(f"kill test FAILED (seed {seed}); bundle kept at {folder}")
        return 1
    finally:
        if failures == 0:
            shutil.rmtree(parent, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
