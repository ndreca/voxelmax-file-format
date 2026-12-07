---
name: add-test-vector
description: Add a small file to interop/vectors/ that every library in the repository must read (or reject) the same way, with its expected result. Use when a bug, an edge case or a spec rule needs a fixed input that all implementations are checked against.
---

# Add a test vector

A test vector is a small input file plus the result every implementation must produce: the same decoded values, or the same rejection.

1. **Pick one rule.** One vector checks one rule of `SPEC.md` (for example a codec, a framing edge case, or a truncated record). Name the rule in the pull request.
2. **Make the file small and generated.** Build it in code, not by hand-editing bytes. Most vectors come from `Tests/VXSceneFormatTests/VectorTests.swift`, which also writes the expected summaries; add a case there and regenerate as `interop/vectors/README.md` says. No artwork and nothing private; vectors are MIT-licensed.
3. **Name it.** A file every library must decode goes in `interop/vectors/<family>.<encoding>.<extension>`, using the real object file extension (`.vmaxb`, `.vmaxhvsb`). A file that must be rejected goes in `interop/vectors/reject/`.
4. **Record the expected result** in `interop/vectors/manifest.txt`: the summary file in `interop/vectors/expected/` for a file that must decode, or `error`. The summary format is in `interop/vectors/README.md`. Readers must exit non-zero with nothing on standard output for a rejected file; error messages are not compared.
5. **Wire it in.** `swift test` checks every manifest line against the Swift reference. `interop/check.py` also round-trips every compact vector through the Python, C and Rust record walkers.
6. **Run every check** in AGENTS.md. A vector that one library fails is the point: fix that library in the same pull request, or open an issue naming it.
