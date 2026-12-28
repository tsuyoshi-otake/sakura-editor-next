# SENP packages and runtime

Keep VS Code View and ViewContainer identities. SENP accepts its own package
format only. [Unavailable builds](../../docs/subsystems/senp.md#compatibility-boundary)
must report that state and execute nothing. The UI presents explicit user decisions.

## Package admission

- Rust `sakura_senp` owns [validation, trust and installation](../../docs/senp-package-format.md).
  Management discovers profile packages and runs the tool without executing extensions.
  Reject duplicate JSON members, trailing input, unsafe ZIP paths, reparse points,
  size violations and incomplete checksum coverage. Verify and consume the same bytes.
- Keep [schema dispatch](../../docs/subsystems/senp.md#archive-and-installation) strict.
  Schema 2 requires a runtime. Bump WIT, ABI constants and fixtures together.
  Rust reports incompatible installed packages individually. Deny activation and tools.
- Pin built-ins, require publisher signatures and start unsigned developer copies disabled.
  Serialize mutations with the bounded store lock. Preserve disabled states and uninstall
  tombstones across updates. Only explicit built-in reinstall clears a tombstone.

## Execution and publication

- `CSenpRuntimeService` runs approved modules per editor. Recheck the module digest.
  Use [LaunchSenpChildProcess](../../docs/subsystems/senp.md#host-isolation) with declared stdio,
  executable-directory cwd, SystemRoot/windir only and an atomically assigned, verified
  kill-on-close job. Bound memory, fuel, I/O, queues and time. Never wait in paint or input.
- For v2, activate on declared View demand. Prepare [native publication](../../docs/subsystems/senp.md#native-publication)
  transactionally. Preserve the old owner on rejection. Reserve terminal capacity,
  poll before pumping and recheck owner, workspace and account at delivery.
  Collapse retains ownership. Revoke before stop and confirm exit before freeing capacity.
- Finalize each invocation once. Isolate non-activation cancellation, timeout or guest
  rejection to that invocation. Revoke a failed v2 host without automatic restart.
  Retire a v1 decoration host on its third crash within five minutes.

## Broker

Control checks the observed session, peer PID, live grant, enabled package digest,
capability and generations on every [resource access](../../docs/subsystems/senp.md#tool-grants).
Revoke on scope loss. Handles alone confer no access. Keep [GitHub reads](../../docs/subsystems/senp.md#github-cli-policy)
to fixed operations on the authenticated host through verified GitHub CLI. Scrub tokens.
Keep unknown auth distinct from signed out. [Deduplicate reads](../../docs/subsystems/senp.md#read-scheduling),
respect cooldowns and never poll for hidden subscribers.

Run `python tools/verify-senp-runtime.py --offline` and relevant `SenpBuiltInStartup.*`,
`SenpChildJob.*`, `SenpTextResource.*` or [wire fixtures](../../rust/senp/fixtures/README.md).
