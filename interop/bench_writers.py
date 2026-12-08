"""Measure writers: CPU time and peak memory of each conversion, each against the Swift reference.

usage: python3 -I interop/bench_writers.py --swift VMAX_OBJECT --app DIR [--runs N] [--max-load L] [--long S]
                                           NAME=COMMAND...

Each writer is NAME=COMMAND, COMMAND split like a shell line and run as COMMAND convert KIND ENCODING IN OUT, as
vmax_convert takes it. --swift names a vmax-object built from this package; it runs `vmax-object KIND ENCODING IN OUT`.

Inputs, in the original encoding as the app writes them: the largest contents file (.vmaxb) under DIR, also in Swift's
compact copy, and the largest history file (.vmaxhvsb); and the synthetic maximum object of interop/bench.py, in
compact and, written by Swift, in the original encoding. Per conversion, every writer runs a warm-up, then one run in
each of N rounds (default 5), so that all writers meet the same machine; before every run, the run waits for a 1-minute
load average under --max-load (default 5). Each figure is the median CPU time (user plus system, from the same wait4 as
the peak) and the largest peak RSS of a writer's runs. A warm-up over --long seconds (default 60) is that writer's only
run.
"""
import argparse
import os
from pathlib import Path
import shlex
import statistics
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import bench  # noqa: E402


def measure(cmds, out, args, loads):
    """{name: (median CPU seconds, peak bytes, error or None, timed runs)} of commands that each write out."""
    got, failed, alone = {name: [] for name in cmds}, {}, set()
    for k in range(args.runs + 1):
        for name, cmd in cmds.items():
            if name in failed or name in alone:
                continue
            while args.max_load and os.getloadavg()[0] >= args.max_load:
                time.sleep(30)
            loads.append(os.getloadavg()[0])
            out.unlink(missing_ok=True)
            _, peak, error, cpu = bench.run(cmd, args.timeout, args.limit_mib * bench.MIB)
            out.unlink(missing_ok=True)
            if error:
                failed[name] = (None, peak, error, len(got[name]))
            elif k or cpu > args.long:
                got[name].append((cpu, peak))
                if not k:
                    alone.add(name)
    return {name: failed.get(name) or (statistics.median(c for c, _ in runs), max(p for _, p in runs), None, len(runs))
            for name, runs in got.items()}


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("writers", nargs="+", metavar="NAME=COMMAND")
    parser.add_argument("--swift", required=True, help="a vmax-object executable built from this package")
    parser.add_argument("--app", required=True, help="a folder of .vmax scenes")
    parser.add_argument("--runs", type=int, default=5)
    parser.add_argument("--long", type=float, default=60)
    parser.add_argument("--max-load", type=float, default=5, help="before every run, wait until the 1-minute load "
                        "average is below this; 0 runs at once")
    parser.add_argument("--timeout", type=float, default=3600)
    parser.add_argument("--limit-mib", type=int, default=4096)
    args = parser.parse_args()
    writers = [("Swift", None)] + [(s.split("=", 1)[0], shlex.split(s.split("=", 1)[1])) for s in args.writers]
    loads, rows = [], []
    with tempfile.TemporaryDirectory() as scratch:
        work = Path(scratch)

        def swift(kind, encoding, source, target):
            subprocess.run([args.swift, kind, encoding, str(source), str(target)], check=True)
            return target

        biggest = lambda pattern: max(Path(args.app).rglob(pattern), key=lambda p: p.stat().st_size)
        obj = biggest("*.vmaxb")
        maximum = Path(bench.max_object(args.swift, scratch)["path"])
        inputs = [("Largest app object, original", "contents", obj, ["compact", "original", "plist"]),
                  ("Largest app object, compact", "contents",
                   swift("contents", "compact", obj, work / "object.compact.vmaxb"), ["original"]),
                  ("Largest app history, original", "history", biggest("*.vmaxhvsb"), ["compact", "original"]),
                  ("Synthetic maximum object, original", "contents",
                   swift("contents", "original", maximum, work / "max.original.vmaxb"), ["compact"]),
                  ("Synthetic maximum object, compact", "contents", maximum, ["original"])]
        out = work / "out"
        for label, kind, source, encodings in inputs:
            for encoding in encodings:
                cmds = {name: ([args.swift] if command is None else command + ["convert"])
                        + [kind, encoding, str(source), str(out)] for name, command in writers}
                cells = measure(cmds, out, args, loads)
                rows.append((label, encoding, cells))
                print(label, encoding, cells, file=sys.stderr, flush=True)
    names = [n for n, _ in writers]
    print("| Input | To | " + " | ".join(names) + " |")
    print("| --- | --- |" + " --- |" * len(names))
    for label, encoding, cells in rows:
        print("| %s | %s | %s |" % (label, encoding, " | ".join(
            cells[n][2] or "%.2f s / %.0f MiB%s" % (cells[n][0], cells[n][1] / bench.MIB,
                                                   "" if cells[n][3] == args.runs else " (%d run)" % cells[n][3])
            for n in names)))
    print("\n1-minute load average before each run: %.1f to %.1f, median %.1f"
          % (min(loads), max(loads), statistics.median(loads)))


if __name__ == "__main__":
    main()
