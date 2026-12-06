---
name: add-test-vector
description: Add a small file to interop/vectors/ that every library in the repository must read (or reject) the same way, with its expected result. Use when a bug, an edge case or a spec rule needs a fixed input that all implementations are checked against.
---

# Add a test vector

A test vector is a small input file plus the result every implementation must produce: the same decoded values, or the same rejection.

1. **Pick one rule.** One vector checks one rule of `SPEC.md` (for example a codec, a framing edge case, or a truncated record). Name the rule in the pull request.
2. **Make the file small and generated.** Build it with a script, not by hand-editing bytes, and keep the script: extend `examples/make_beacon.py` or add a script under `interop/`. No artwork and nothing private; vectors are MIT-licensed.
3. **Name it** `interop/vectors/<what-it-tests>.<extension>`, using the real object file extension (`.vmaxb`, `.vmaxhvsb`) so readers recognise it the same way they would in a scene.
4. **Record the expected result** next to it: a `.txt` file in the format of `beacon-summary.txt` for a file that must decode, or the expected error class for a file that must be rejected.
5. **Wire it in.** `interop/check.py` already round-trips every `interop/vectors/*.vmax*` file through Python, C and Rust and compares their record listings. Add a check to `interop/samples.py` if the vector needs a decoded comparison or must be rejected.
6. **Run every check** in AGENTS.md. A vector that one library fails is the point: fix that library in the same pull request, or open an issue naming it.
