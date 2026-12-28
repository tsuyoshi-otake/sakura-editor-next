# Process composition

`CProcessFactory` is the sole process and profile bootstrap entry point. Keep new
revisioned data in [Control IPC](../platform/controlipc/CLAUDE.md) and preserve the legacy shared-memory ABI.

## Control

- Require a newly created mapping even after winning the mutex. Only
  `ControlSharedDataStillInUse` permits [bounded startup retry](../../docs/subsystems/platform.md#control-startup).
  Reuse the ready event, cap attempts at four and retain jittered backoff.
- Lock the final profile authority candidate. Open and lock storage before committing
  authority. Start the registry and publish readiness only after the endpoint accepts.
  Never replace a failed store or identity. The launcher alone presents child errors.
- Reverse startup on failure or stop. Drain the host and withdraw the endpoint before
  saving the registry, closing storage and releasing authority. Report timeout or forced exit.

## Editor

- Only real editors start a client. Before creating plugins or a window, freeze the
  trusted endpoint, confirm identity and generation via Hello, load the full snapshot
  and select a user profile via Profile RPC. Keep [Control and Settings identities](../../docs/subsystems/platform.md#profile-selection)
  distinct. Never open durable stores directly or persist PIDs.
- A loose document cannot authorize folder discovery. `-FOLDER` and `-WORKSPACE` are
  exclusive. Preserve workspace read/parse errors. For explicit New Text File in an
  occupied editor, `-NEWUNTITLED` skips adoption. Explicit files take precedence.
- `CEditApp` owns the [working-copy lifecycle](../../docs/subsystems/platform.md#working-copy-recovery).
  Restore layout before window creation and eligible recovery before initial document load.
  Acknowledge save/close tokens only after commit. Preserve invalid data and conflicts.
- Flush with the document alive. Destroy the window before the single changed-layout
  save via CAS. Stop the bridge and dependencies, then the workbench, then the client.
  The workbench owns Task sessions and joins them before stopping catalogs.

Exercise `ControlProcessStartup.*`, `WinMainFuncTest.CreateControlProcess104` and
[bootstrap failure paths](../../docs/subsystems/platform.md#control-startup) with isolated profiles.
