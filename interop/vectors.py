"""Run an implementation over interop/vectors/manifest.txt.

usage: python3 -I interop/vectors.py COMMAND [ARGS...]

For each vector the harness runs COMMAND ARGS... KIND PATH, where KIND is contents, history or scene.
A decodable vector must print exactly its summary and exit 0. Object summaries are in interop/vectors/expected/,
scene summaries in interop/vectors/scenes/, and the reader-limit vectors keep theirs in interop/vectors/limits/.
A rejection vector must exit non-zero and print nothing on standard output. Each run gets 60 seconds.
"""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parent / "vectors"


def main(command):
    failures = 0
    entries = [(base, expected_dir, line.split())
               for base, expected_dir in ((root, root / "expected"), (root / "scenes", root / "scenes"),
                                          (root / "limits", root / "limits"))
               for line in (base / "manifest.txt").read_text().splitlines() if line and not line.startswith("#")]
    for base, expected_dir, (path, kind, expected) in entries:
        try:
            result = subprocess.run(command + [kind, str(base / path)], capture_output=True, timeout=60)
        except subprocess.TimeoutExpired:
            failures += 1
            print(f"FAIL {path}: no result within 60 seconds")
            continue
        if expected == "error":
            ok = result.returncode != 0 and not result.stdout and b"Sanitizer" not in result.stderr
            detail = f"exit {result.returncode}, stdout {result.stdout[:80]!r}, stderr {result.stderr[-300:]!r}"
        else:
            want = (expected_dir / expected).read_bytes()
            ok = result.returncode == 0 and result.stdout == want
            detail = f"exit {result.returncode}, stderr {result.stderr[-300:]!r}"
            if result.returncode == 0:
                got, exp = result.stdout.decode(errors="replace").splitlines(), want.decode().splitlines()
                diff = next((i for i, (a, b) in enumerate(zip(got, exp)) if a != b), min(len(got), len(exp)))
                detail += f"\n    line {diff + 1}: got {got[diff] if diff < len(got) else '<end>'!r}\n    want {exp[diff] if diff < len(exp) else '<end>'!r}"
        if not ok:
            failures += 1
            print(f"FAIL {path}: {detail}")
    print(f"{len(entries) - failures} of {len(entries)} vectors pass: {' '.join(command)}")
    return 1 if failures else 0


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1:]))
