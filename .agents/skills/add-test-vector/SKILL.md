---
name: add-test-vector
description: Add a small file to interop/vectors/ that every library in the repository must read (or reject) the same way, with its expected result. Use when a bug, an edge case or a spec rule needs a fixed input that all implementations are checked against.
---

# Add a test vector

A test vector is a small input file plus the result every implementation must produce: the same decoded values, or the same rejection.

1. **Pick one rule.** One vector checks one rule of `SPEC.md` (for example a codec, a framing edge case, or a truncated record). Name the rule in the pull request.
2. **Make the file small and generated.** Build it with a script, not by hand-editing bytes, and keep the script: extend `examples/make_beacon.py` or add a script under `interop/`. No artwork and nothing private; vectors are MIT-licensed.
3. **Name it.** A file every library must decode goes in `interop/vectors/<what-it-tests>.<extension>`, using the real object file extension (`.vmaxb`, `.vmaxhvsb`). `interop/check.py` decodes and round-trips every `interop/vectors/*.vmax*` file, so a file that must be rejected must not match that pattern: put it in `interop/vectors/reject/` and extend `interop/samples.py` to check it.
4. **Record the expected result** next to it: a `.txt` file in the format of `beacon-summary.txt` for a file that must decode, or, for a file that must be rejected, a one-line note of the rule it breaks. Readers must exit non-zero with nothing on standard output; error messages are not compared.
5. **Wire it in.** `interop/check.py` already round-trips every `interop/vectors/*.vmax*` file through Python, C and Rust and compares their record listings. Add a check to `interop/samples.py` if the vector needs a decoded comparison, and for every rejection vector.
6. **Run every check** in AGENTS.md. A vector that one library fails is the point: fix that library in the same pull request, or open an issue naming it.
