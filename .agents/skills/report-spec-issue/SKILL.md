---
name: report-spec-issue
description: Report an error, contradiction or unclear passage in the .vmax specification, with evidence. Use when code, a sample file or Voxel Max disagrees with SPEC.md or docs/, or when the specification does not say how to handle a case.
---

# Report a specification issue

The specification describes what Voxel Max reads and writes. Pull requests may fix wording or errors; they never change the format. When you are not sure which side is wrong, open an issue instead of a pull request.

1. **Quote the passage**: file, section and the exact sentence.
2. **Show the evidence**: a sample file, a test vector, or the output of one of the libraries here, with the exact command you ran. If Voxel Max itself behaves differently, give the app version and what it did.
3. **Say what is wrong**: the text is wrong, two passages contradict each other, or a case is missing.
4. **Propose wording** if you can. Keep it to the smallest change that fixes the problem.
5. **Choose the channel**:
   - A clear error or ambiguity with evidence: open a pull request that edits only the affected sentences, and put the evidence in the description.
   - A change to how the format works, or anything you are unsure of: open an issue. Format changes are decided by Voxel Max, not by pull request.
