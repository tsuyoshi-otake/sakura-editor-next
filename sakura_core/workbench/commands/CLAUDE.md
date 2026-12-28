# Commands and context

- `WorkbenchCommandRegistry` owns window-local IDs, surfaces, enablement and
  executor selection. Register bounded, conflict-checked batches atomically.
  Dispose only the exact owner generation. Keep HWNDs, transport, legacy enums and
  integer aliases in native adapters.
- `WorkbenchContextKeyService` owns the immutable context snapshot. Protect
  `workbench.*` and `remoteName` from extension overlays. Evaluate `when` for the
  live palette and again with current context and enablement at dispatch.
  Unsupported or malformed expressions fail closed.
- Remote windows retain `wsl` or `ssh-remote` through disconnect. Apply identical
  gates to IDs and aliases. Require explicit Linux handlers for Open File, Save As,
  open and diff. Reject picker path operands. Never fall back to local handlers
  on denial, cancellation or failure.
- Register API commands in `RegisterBuiltinCommands`. Keep `vscode.open` and
  `vscode.diff` off user surfaces. Bound wire arguments, reject unknown fields
  and preserve omitted optionals. Remote submission precedes the read result.
- Match VS Code's [command surfaces](../../../docs/subsystems/workbench.md#command-surfaces) and default chords. A displaced Sakura
  command survives without the default key. Explorer accepts one URI and
  distinguishes trash from permanent delete. Its palette reuses menu titles
  until the descriptor supports separate titles.
- Executors commit the model, project a validated snapshot, then refresh context.
  End once with `Succeeded`, `NotApplicable`, `Disabled`, `UnknownCommand`,
  `Unsupported` or `Failed`. Never continue to legacy dispatch after a match.

Exercise palette-to-dispatch context changes and both handler configurations with
`WorkbenchCommandRegistry.LinuxOpenFile*` and `WorkbenchCommandRegistry.LinuxSaveAs*`.
