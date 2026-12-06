# Contributing

Thank you for helping other tools read and write Voxel Max scenes.

## What we welcome

- **Readers and writers in new languages**: Go, C#, JavaScript or TypeScript, Kotlin, Java, Zig and others. A reader is ready when it meets the [definition of done](.agents/skills/implement-reader/SKILL.md#3-definition-of-done) in the reader guide. Open a [New language reader](https://github.com/ndreca/voxelmax-file-format/issues/new?template=new-language-reader.yml) issue first so work is not duplicated.
- **Tools built on the format**: importers for Blender, Godot or Unity, a web viewer, converters to other voxel formats. These usually live in their own repositories. Open a pull request that adds yours to the list in the README.
- **Clarity fixes and errata** to the specification: a passage that is wrong, ambiguous or missing. Say how you checked it.
- **Test vectors**: small files that exercise a rule, added to `interop/vectors/` with the expected result.

## What we do not accept

Changes to the format itself. Voxel Max defines the format, and the specification describes what the app reads and writes. A pull request to `SPEC.md` or `docs/` may fix wording or errors, but not add, remove or change behaviour. If you think the format should change, open an issue to discuss it.

## How to contribute

1. Keep each pull request small: one reader, one fix or one clarification.
2. Don't reformat code or text you are not otherwise changing.
3. Run the checks for what you changed (see [AGENTS.md](AGENTS.md#commands)). GitHub Actions runs them all on Ubuntu and macOS.
4. Sign off every commit with `git commit -s`. This certifies the [Developer Certificate of Origin](https://developercertificate.org): you wrote the change or have the right to submit it under the repository's licences (MIT for code, samples and test vectors; [LICENSE-SPEC](LICENSE-SPEC) for the specification).

## Using an AI assistant

You are welcome to use an AI coding assistant. [AGENTS.md](AGENTS.md) gives any assistant the repository layout, the rules and the exact commands, and `.agents/skills/` holds step-by-step guides for common tasks, starting with `implement-reader`.

- Disclose the help with an `Assisted-by:` trailer in each commit, for example `Assisted-by: Claude Code`.
- You remain the author. Read and understand the change, run the checks yourself, and sign off only what you can stand behind.
- Assistants are confident when they are wrong. Every behaviour a reader relies on must be backed by the specification or a test vector, not by what an assistant expects the format to be.
