"""Run an implementation over interop/vectors/manifest.txt.

usage: python3 -I interop/vectors.py COMMAND [ARGS...]

For each vector the harness runs COMMAND ARGS... KIND PATH, where KIND is contents or history.
A decodable vector must print exactly its summary from interop/vectors/expected/ and exit 0.
A rejection vector must exit non-zero and print nothing on standard output.
"""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parent / "vectors"


def main(command):
    failures = 0
    entries = [line.split() for line in (root / "manifest.txt").read_text().splitlines() if line and not line.startswith("#")]
    for path, kind, expected in entries:
        result = subprocess.run(command + [kind, str(root / path)], capture_output=True)
        if expected == "error":
            ok = result.returncode != 0 and not result.stdout and b"Sanitizer" not in result.stderr
            detail = f"exit {result.returncode}, stdout {result.stdout[:80]!r}, stderr {result.stderr[-300:]!r}"
        else:
            want = (root / "expected" / expected).read_bytes()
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
