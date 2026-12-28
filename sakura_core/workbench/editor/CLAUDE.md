# Editor inputs and working copies

Native adapters call the coordinator. Models and codecs have no window, legacy
document, filesystem, IPC or profile-path dependencies.

- [Editor Core](../../../docs/subsystems/workbench/editor.md#identity-and-ownership) owns group order, active input and close selection. An empty group
  is ready. Each `typeId` plus canonical URI or opaque Untitled ID identifies one
  shared working copy. Inputs and resolver references have separate lifetimes.
- [SelectionSession](../../../docs/subsystems/workbench/editor.md#scope-and-dependency-direction) owns the typed anchor. `End()` retains it, `Clear()` resets
  it. Only `CViewSelect` mutates native selection and previous paint ranges.
- Operations finish once. Replay only identical requests. Fence completions by
  identity and monotonic content version. Distinguish pending saves, conflicts,
  orphaned files, cancellation and I/O errors. Preserve newer edits.
- Stage [native revert](../../../docs/subsystems/workbench/editor.md#working-copy-state-and-operations) under a stable read lease. Recheck identity, revisions and
  resource before swap. Roll back on rejection. Close prepares first and clears
  backing content only after Core commits. A rejected close keeps both input and
  document.
- Capture [lifecycle tokens](../../../docs/subsystems/workbench/editor.md#lifecycle-integration-boundary) before save or close. Notify the bridge after commit.
  Separate [backups, session and layout](../../../docs/subsystems/workbench/editor.md#backup-and-session-persistence). Recover inactive, commit native content,
  then select the exact input. Roll back failed adoption.
- Register [readonly inputs](../../../docs/subsystems/workbench/editor.md#readonly-tabs) inactive, bind the native root, then activate.
  Revoke only the exact cohort. Unbind before destruction. Preserve the hidden
  document's dirty state and close prompts. SCM validates [Git revisions](../../../docs/subsystems/workbench/editor.md#git-revision-and-comparison-tabs-455-464).
- [Structured documents](../../../docs/subsystems/workbench/editor.md#structured-documents-and-text-resources) grant no files, images, links or script execution.
  Recheck the complete broker scope on use. Read one bounded chunk at a time
  outside paint. Composition owns deadlines and cancellation. Clear on expiry.

Exercise working-copy, persistence and native rollback tests. Include
`SenpReadonlyWorkbench`, `SenpReadonlyEditorControllerTest.Git*` and the affected
readonly probes in `tools/verify-senp-view-rendering.ps1` for surface changes.
