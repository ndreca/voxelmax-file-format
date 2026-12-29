# Working in this repository

These instructions are for anyone changing this repository with the help of an AI coding assistant, and for the assistant itself. Humans follow them too; [CONTRIBUTING.md](CONTRIBUTING.md) has the same rules in prose.

## What this repository is

The specification and reference libraries for the Voxel Max `.vmax` scene format.

| Path | Contents |
| --- | --- |
| `SPEC.md` | The normative specification: scene directory, object file encodings, conversion. |
| `docs/` | Normative detail linked from SPEC: `scene-json.md`, `palette.md`, `history.md`, `animation.md`, `presentation.md`, `compatibility.md`; `languages.md` shows the libraries in use. |
| `Sources/`, `Tests/`, `Package.swift` | The Swift package (Apple platforms): full encode and decode, including the original encoding. |
| `portable/c`, `portable/rust`, `portable/python` | Portable readers and writers of the compact record framing. |
| `interop/` | Cross-language checks and shared test vectors (`interop/vectors/`). |
| `examples/` | Small programs, including `make_beacon.py`, which builds the sample scene. |
| `Samples/` | The Beacon sample: `Beacon.vmax` (unpacked), `Beacon.vmax.zip` (original encoding), `Beacon-compact.vmax.zip` (compact). |

## Rules

1. **The specification is normative.** Code must match `SPEC.md` and `docs/`. If code and spec disagree, report it (see `report-spec-issue`); do not change the spec to fit the code.
2. **Voxel Max defines the format.** Pull requests never change the format itself. Spec pull requests only fix wording or errors. Proposals for format changes go to an issue.
3. **Small pull requests.** One reader, one fix, or one clarification per pull request.
4. **No reformatting.** Do not reflow, re-indent or rename code or text you are not otherwise changing.
5. **Every claim is checked.** A reader is done only when it meets the definition of done in `implement-reader`. A spec clarification states how it was checked.
6. **Sign off and disclose.** Every commit carries `Signed-off-by:` from the human who submits it (the [Developer Certificate of Origin](https://developercertificate.org); `git commit -s`). Work done with an AI assistant also carries an `Assisted-by:` trailer naming the tool, for example `Assisted-by: Claude Code`. The human who signs off is responsible for the change.
7. **No secrets, no private paths, no artwork.** Test data is generated (see `examples/make_beacon.py`) or added as a test vector under the MIT licence.

## Commands

Run the checks for what you changed. GitHub Actions runs the first group on Ubuntu and macOS and the Swift group on macOS (`.github/workflows/interop.yml`).

```sh
# Ubuntu and macOS (needs a C99 compiler `cc`, Cargo and Python 3)
cargo clippy --locked --all-targets --manifest-path portable/rust/Cargo.toml -- -D warnings
python3 -I interop/check.py      # C, Rust and Python: framing, corrupt and truncated input, round trips
python3 -I interop/samples.py    # compact Beacon files to the shared summary; the original-encoding archive is skipped without the bridge

# macOS only: Swift package, bridge, and the original encoding
swift build
swift test
swift test -c release
swift build -c release --product VXSceneBridge
cargo clippy --locked --all-targets --features apple-codec --manifest-path portable/rust/Cargo.toml -- -D warnings
python3 -I interop/test_bridge.py "$(swift build -c release --show-bin-path)/libVXSceneBridge.dylib"
python3 -I interop/samples.py "$(swift build -c release --show-bin-path)/libVXSceneBridge.dylib"
```

## Skills

Task guides live in `.agents/skills/`:

- `implement-reader`: add a reader (and optionally a writer) in a new programming language.
- `validate-scene`: check a `.vmax` scene against the specification and report problems.
- `add-test-vector`: add a file to `interop/vectors/` that every library must handle.
- `report-spec-issue`: report an error or unclear passage in the specification.
