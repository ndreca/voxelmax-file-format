"""Measure readers: wall time, peak memory and decode throughput, each against the Swift reference.

usage: python3 -I interop/bench.py [--swift VMAX_OBJECT] [--app DIR] [--runs N] [--classes A,B] [--max-load L]
                                   [--json FILE] [--each] NAME=COMMAND...

Each reader is NAME=COMMAND, COMMAND split like a shell line. As in interop/vectors.py the harness runs
COMMAND... KIND PATH, KIND being scene, contents or history. --swift names a vmax-object built from this package; it
runs `vmax-object KIND read PATH...`. Swift has no scene reader here, so a scene's Swift figure is one run that reads
the distinct voxel contents files the scene's objects name: no scene.json, palettes or animation. For the same work
as Swift, give each reader in its read mode, e.g. "C=./vmax_summary read"; without it a reader also builds its summary.

Inputs. Without --app: the decodable vectors in interop/vectors/ and the scenes in interop/vectors/scenes/, the
Beacon samples among them. With --app DIR: every *.vmax directory and *.vmax.zip in DIR (the one with the most decoded
voxel bytes is also the large scene), and every contents (.vmaxb, .scndata) and history (.vmaxhb, .vmaxhvsb,
.vmaxhvsc) file inside them, identical files once. Files that portable/python/vmax.py declines are run once through
every reader to confirm, and left out. With --swift, vmax-object also writes to a temporary directory a compact copy
of each original-encoding app file, and a synthetic maximum object: 4096 dense chunks of 32768 voxels, each voxel one
of 16 colours picked per chunk, built as an original-encoding plist and converted to compact.

Per input and reader: one warm-up run, then the median wall time of N runs (default 5), the median CPU time (user plus
system, from the same wait4 as the peak) and the largest peak RSS of the child (ru_maxrss). Wall and CPU time are two
measures of one run: on inputs of a few MB or more they should agree for these single-threaded readers, while on small
inputs wall time is mostly process start and exit. A run is killed past --timeout seconds or --limit-mib MiB resident.

Decoded voxel bytes are 2 bytes (layer and colour) per voxel the decoded snapshots hold: 2n summed over every
snapshot's `voxels first <f> count <n>` summary line, and for a scene over the distinct contents files its objects
name. Legacy contents (object version 0-3) hold no snapshots and count 0. Throughput is decoded voxel bytes over the
median wall time, in MB (10^6 bytes) per second. vmax.py, run in this process, gives the decoded bytes, its own read
time without the summary, and Python's retained memory: the bytes tracemalloc still counts once read_scene,
read_contents or read_history has returned, with the result held. Retained memory of the other readers is n/a.
"""
import argparse
import gc
import hashlib
import json
import os
from pathlib import Path
import plistlib
import random
import shlex
import signal
import statistics
import subprocess
import sys
import tempfile
import time
import tracemalloc
import zipfile

root = Path(__file__).resolve().parent
sys.path.insert(0, str(root.parent / "portable" / "python"))
import vmax  # noqa: E402

CLASSES = ("scene", "compact contents", "original contents", "compact history", "original history", "large scene",
           "synthetic max object")
KINDS = {".vmaxb": "contents", ".scndata": "contents", ".vmaxhb": "history", ".vmaxhvsb": "history",
         ".vmaxhvsc": "history"}
MB, MIB = 1e6, 1 << 20


def rss(pid):
    out = subprocess.run(["ps", "-o", "rss=", "-p", str(pid)], capture_output=True, text=True).stdout.strip()
    return int(out) * 1024 if out.isdigit() else 0


def run(cmd, timeout, limit):
    """(wall seconds, peak bytes, error or None, CPU seconds) for one run. The child is reaped only here, so a kill
    hits only it. Polling starts at 0.1 ms, so wall time is late by at most 0.1 ms or 0.5% of the run."""
    with tempfile.TemporaryFile() as err:
        start = time.perf_counter()
        child = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=err)
        check, killed = start + 1, None
        while True:
            pid, status, usage = os.wait4(child.pid, os.WNOHANG)
            now = time.perf_counter()
            if pid:
                break
            if now >= check and not killed:
                check = now + 1
                if now - start > timeout:
                    killed = "killed after %d s" % timeout
                elif rss(child.pid) > limit:
                    killed = "killed above %d MiB" % (limit // MIB)
                if killed:
                    os.kill(child.pid, signal.SIGKILL)
            time.sleep(min(0.02, max(0.0001, (now - start) / 200)))
        child.returncode = os.waitstatus_to_exitcode(status)
        peak = usage.ru_maxrss * (1 if sys.platform == "darwin" else 1024)
        cpu = usage.ru_utime + usage.ru_stime
        if killed or child.returncode:
            err.seek(0)
            tail = err.read()[-300:].decode(errors="replace").strip().replace("\n", " ")
            return now - start, peak, killed or "exit %d: %s" % (child.returncode, tail), cpu
        return now - start, peak, None, cpu


def measure(cmd, runs, timeout, limit):
    """(median wall seconds, peak bytes, error or None, median CPU seconds) over a warm-up and `runs` timed runs."""
    times, peaks, cpus = [], [], []
    for k in range(runs + 1):
        seconds, peak, error, cpu = run(cmd, timeout, limit)
        if error:
            return None, peak, error, None
        if k:
            times.append(seconds)
            peaks.append(peak)
            cpus.append(cpu)
    return statistics.median(times), max(peaks), None, statistics.median(cpus)


def voxel_bytes(snapshots):
    return sum(len(s.voxels) for s in snapshots if s.voxels)


def probe(item, scratch):
    """Read the input with vmax.py in this process. Sets decoded bytes, read time and retained bytes, and for a
    scene the contents files Swift reads; returns False when vmax.py declines the input."""
    kind, path = item["kind"], item["path"]
    data = None if kind == "scene" else Path(path).read_bytes()
    read = {"scene": vmax.read_scene, "contents": vmax.read_contents, "history": vmax.read_history}[kind]
    try:
        start = time.perf_counter()
        result = read(path if data is None else data)
        item["py_read"] = time.perf_counter() - start
    except (vmax.FormatError, OSError, ValueError, zipfile.BadZipFile):
        return False
    del result
    gc.collect()
    tracemalloc.start()
    result = read(path if data is None else data)
    gc.collect()
    item["retained"] = tracemalloc.get_traced_memory()[0]
    tracemalloc.stop()
    if kind != "scene":
        item["decoded"] = voxel_bytes(result.snapshots)
        item["swift"] = [path]
        return True
    named = {o.file("data"): o.contents for o in result.objects if o.contents_status == "ok"}
    item["decoded"] = sum(voxel_bytes(c.snapshots) for c in named.values())
    folder = Path(tempfile.mkdtemp(dir=scratch))
    item["swift"] = []
    for name in named:
        (folder / name).write_bytes(result.files[name])
        item["swift"].append(str(folder / name))
    return True


def object_class(kind, path):
    with open(path, "rb") as f:
        compact = f.read(4) == vmax.MAGIC
    return ("compact " if compact else "original ") + kind


def vector_inputs():
    items = []
    for base in (root / "vectors", root / "vectors" / "scenes"):
        for line in (base / "manifest.txt").read_text().splitlines():
            if not line or line.startswith("#") or line.split()[2] == "error":
                continue
            name, kind, _ = line.split()
            path = (base / name).resolve()
            cls = "scene" if kind == "scene" else object_class(kind, path)
            items.append(dict(cls=cls, kind=kind, path=str(path), label=name.replace("../", "")))
    return items


def app_inputs(app, scratch):
    """Scenes, then their object files once each; a zipped scene's files are extracted to `scratch`."""
    scenes, objects, seen = [], [], set()
    for scene in sorted(p for p in Path(app).iterdir() if p.name.endswith((".vmax", ".vmax.zip"))):
        scenes.append(dict(cls="scene", kind="scene", path=str(scene), label=scene.name))
        if scene.is_dir():
            files = [(str(p.relative_to(scene)), p) for p in sorted(scene.rglob("*")) if p.is_file()]
        else:
            folder = Path(tempfile.mkdtemp(dir=scratch))
            with zipfile.ZipFile(scene) as archive:
                archive.extractall(folder)
            files = [(str(p.relative_to(folder)), p) for p in sorted(folder.rglob("*")) if p.is_file()]
        for name, path in files:
            kind = KINDS.get(path.suffix)
            if kind is None:
                continue
            digest = hashlib.sha256(path.read_bytes()).digest()
            if digest in seen:
                continue
            seen.add(digest)
            objects.append(dict(cls=object_class(kind, path), kind=kind, path=str(path), label=scene.name + "/" + name))
    return scenes + objects


def max_object(swift, scratch):
    rng, zero = random.Random(1), [0, 0, 0, 0]
    entries = []
    for chunk in range(4096):
        palette = bytes(rng.randrange(1, 256) for _ in range(16))
        pairs = bytearray(65536)
        pairs[1::2] = rng.randbytes(32768).translate(bytes(palette[b % 16] for b in range(256)))
        stats = {"count": 32768, "scount": 0, "min": zero, "max": [31, 31, 31, 32767], "smin": zero, "smax": zero,
                 "extent": {"o": 0}}
        entries.append({"s": {"id": {"c": chunk, "s": 1, "t": 0}, "st": stats, "ds": bytes(pairs)}})
    plist, compact = Path(scratch) / "max.plist.vmaxb", Path(scratch) / "max.compact.vmaxb"
    plist.write_bytes(plistlib.dumps({"snapshots": entries, "v": 4}, fmt=plistlib.FMT_BINARY))
    del entries
    subprocess.run([swift, "contents", "compact", str(plist), str(compact)], check=True)
    plist.unlink()
    return dict(cls="synthetic max object", kind="contents", path=str(compact), label="4096 dense chunks")


def cell(value, digits=0):
    return "-" if value is None else "%.*f" % (digits, value)


def factor(value, swift):
    return "-" if value is None or not swift else "%.2f" % (value / swift)


def report(items, readers, each, swift):
    names = (["Swift"] if swift else []) + [n for n, _ in readers]
    row = lambda i: dict(cls=i["cls"], label=i["label"], decoded=i["decoded"], result=i["result"],
                         py_read=i["py_read"], retained=i["retained"])
    rows = []
    for cls in CLASSES:
        group = [i for i in items if i["cls"] == cls]
        if len(group) == 1:
            rows.append(row(group[0]))
        elif group:
            done = [i for i in group if all(i["result"][n][0] is not None for n in names)]
            rows.append(dict(cls=cls, label="all %d of %d" % (len(done), len(group)),
                             decoded=sum(i["decoded"] for i in done),
                             result={n: (sum(i["result"][n][0] for i in done) if done else None,
                                         max((i["result"][n][1] for i in done), default=0), None,
                                         sum(i["result"][n][3] for i in done) if done else None) for n in names},
                             py_read=sum(i["py_read"] for i in done),
                             retained=max((i["retained"] for i in done), default=0)))
            rows += [row(i) for i in (group if each else [max(group, key=lambda i: i["decoded"])])]

    def value(r, n, unit):
        seconds, peak, _, cpu = r["result"][n]
        if seconds is None:
            return None
        return {"ms": 1000 * seconds, "CPU ms": 1000 * cpu, "MiB": peak / MIB,
                "MB/s": r["decoded"] / MB / seconds if seconds else None}[unit]

    def columns(unit, factors, digits=0):
        out = []
        for n in names:
            out.append(("%s %s" % (n, unit), lambda r, n=n: cell(value(r, n, unit), digits)))
            if factors and swift and n != "Swift":
                out.append(("x Swift", lambda r, n=n: factor(value(r, n, unit), value(r, "Swift", unit))))
        return out

    head = [("class", lambda r: r["cls"]), ("input", lambda r: r["label"]),
            ("decoded MB", lambda r: cell(r["decoded"] / MB, 2))]
    python = [("Python retained MiB", lambda r: cell(r["retained"] / MIB, 1)),
              ("Python read ms", lambda r: cell(1000 * r["py_read"]))]
    lines = []
    for title, cols in (("Wall time, median ms (rows of several inputs: the sum)", columns("ms", True)),
                        ("CPU time, user + system, median ms (rows of several inputs: the sum)",
                         columns("CPU ms", True)),
                        ("Decode throughput, decoded voxel MB per second", columns("MB/s", False, 1)),
                        ("Peak RSS, MiB (rows of several inputs: the largest)", columns("MiB", True) + python)):
        cols = head + cols
        lines += ["", "### " + title, "", "| " + " | ".join(h for h, _ in cols) + " |", "|" + " --- |" * len(cols)]
        lines += ["| " + " | ".join(f(r) for _, f in cols) + " |" for r in rows]
    if swift:
        lines += ["", "Swift: `vmax-object KIND read`, which decodes every snapshot and walks every voxel into a checksum, "
                  "the same work as the other readers' `read` mode. "
                  "A scene row reads only the distinct voxel contents files the scene names, in one process; a scene "
                  "with none has no Swift figure and stays out of its \"all\" row. Python retained and Python read: "
                  "vmax.py in process, without the summary."]
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("readers", nargs="+", metavar="NAME=COMMAND")
    parser.add_argument("--swift", help="a vmax-object executable built from this package")
    parser.add_argument("--app", help="a folder of .vmax scenes to read instead of the vectors")
    parser.add_argument("--runs", type=int, default=5)
    parser.add_argument("--timeout", type=float, default=900)
    parser.add_argument("--limit-mib", type=int, default=4096)
    parser.add_argument("--max-load", type=float, default=0, help="before each input, wait until the 1-minute load "
                        "average is below this")
    parser.add_argument("--classes", help="comma-separated classes to run, default all")
    parser.add_argument("--json", help="also write every input's raw results to this file")
    parser.add_argument("--each", action="store_true", help="a row for every input, not only the largest")
    args = parser.parse_args()
    readers = [(spec.split("=", 1)[0], shlex.split(spec.split("=", 1)[1])) for spec in args.readers]
    wanted = set(args.classes.split(",")) if args.classes else set(CLASSES)
    limit = args.limit_mib * MIB
    with tempfile.TemporaryDirectory() as scratch:
        items = app_inputs(args.app, scratch) if args.app else vector_inputs()
        if args.swift and "synthetic max object" in wanted:
            print("writing the synthetic max object", file=sys.stderr)
            items.append(max_object(args.swift, scratch))
        if args.app and args.swift:
            folder = Path(scratch) / "compact"
            folder.mkdir()
            for k, item in enumerate([i for i in items if i["cls"] == "original " + i["kind"]]):
                out = folder / ("%d%s" % (k, Path(item["path"]).suffix))
                convert = [args.swift, item["kind"], "compact", item["path"], str(out)]
                if "compact " + item["kind"] in wanted and subprocess.run(convert, capture_output=True).returncode == 0:
                    items.append(dict(item, cls="compact " + item["kind"], path=str(out),
                                      label=item["label"] + " (compact)"))
        scenes_wanted = bool(wanted & {"scene", "large scene"})
        items = [i for i in items if i["cls"] in wanted or i["kind"] == "scene" and scenes_wanted]
        print("reading %d inputs with vmax.py in process" % len(items), file=sys.stderr)
        declined = []
        for item in items:
            item["ok"] = probe(item, scratch)
            if not item["ok"]:
                declined.append(item)
        scenes = [i for i in items if i["kind"] == "scene" and i["ok"]]
        if args.app and scenes:
            max(scenes, key=lambda i: i["decoded"])["cls"] = "large scene"
        todo = [i for i in items if i["ok"] and i["cls"] in wanted]
        loads = []
        for k, item in enumerate(todo):
            while args.max_load and os.getloadavg()[0] >= args.max_load:
                time.sleep(30)
            loads.append(os.getloadavg()[0])
            item["result"] = {}
            if args.swift:
                kind = "contents" if item["kind"] == "scene" else item["kind"]
                cmd = [args.swift, kind, "read"] + item["swift"]
                item["result"]["Swift"] = measure(cmd, args.runs, args.timeout, limit) if item["swift"] else (
                    None, 0, None, None)
            for name, command in readers:
                item["result"][name] = measure(command + [item["kind"], item["path"]], args.runs, args.timeout, limit)
            print("[%d/%d] %s %s: %s" % (k + 1, len(todo), item["cls"], item["label"], ", ".join(
                "%s %s ms %s MiB%s" % (n, cell(r[0] and 1000 * r[0], 1), cell(r[1] / MIB, 1), " " + r[2] if r[2] else
                                      "") for n, r in item["result"].items())), file=sys.stderr)
        rejected = []
        for item in declined:
            if item["cls"] not in wanted:
                continue
            accepted = [n for n, c in readers if run(c + [item["kind"], item["path"]], args.timeout, limit)[2] is None]
            if args.swift and item["kind"] != "scene" and run(
                    [args.swift, item["kind"], "read", item["path"]], args.timeout, limit)[2] is None:
                accepted.append("Swift")
            rejected.append((item, accepted))
    if args.json:
        keys = ("cls", "kind", "label", "decoded", "retained", "py_read", "result")
        Path(args.json).write_text(json.dumps([{k: i[k] for k in keys} for i in todo], indent=1))
    print(report(todo, readers, args.each, bool(args.swift)))
    if loads:
        print("\n1-minute load average before each input: %.1f to %.1f, median %.1f"
              % (min(loads), max(loads), statistics.median(loads)))
    failures = [(i, n, r[2]) for i in todo for n, r in i["result"].items() if r[2]]
    if failures:
        print("\n### Reader failures\n")
        for i, n, error in failures:
            print("- %s on %s (%s): %s" % (n, i["label"], i["cls"], error))
    if rejected:
        by = {}
        for item, accepted in rejected:
            by.setdefault((Path(item["path"]).suffix or item["kind"], tuple(accepted)), []).append(item["label"])
        print("\n### Inputs vmax.py declines (left out)\n")
        for (suffix, accepted), labels in sorted(by.items()):
            print("- %d %s: accepted by %s; e.g. %s" % (len(labels), suffix, ", ".join(accepted) or "no reader",
                                                         ", ".join(labels[:3])))


if __name__ == "__main__":
    main()
