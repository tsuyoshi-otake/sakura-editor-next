# Integrated Terminal

## Runtime and process lifetime

- Share one `CTerminalRuntimeService` per editor. Panels and [task tabs](../../docs/subsystems/terminal.md#session-shutdown-and-task-tabs)
  project existing instances. Only one owner drains output at a time.
  Keep the final task frame and status. Rerun through the task service.
- `CTerminalSession` owns bounded I/O and shutdown. Keep ConPTY handles
  behind `ITerminalBackend`. Never block the UI or detach workers.
  `BeginClose` is idempotent. Self-waits leave finalization to an external
  owner. Publish completion once after quiescence. EOF cannot prove Job exit.
- [SwitchWorkspace](../../docs/subsystems/terminal.md#workspace-switching-and-session-restore)
  detaches and restores projections by canonical workspace identity.
  Keep live sessions, roll back failed attachment and start hidden empty
  workspaces lazily. [TerminalGroupLayout](../../docs/subsystems/terminal.md#group-edits-and-menus) owns recursive splits and focus
  order. [The window](window/CLAUDE.md) projects the active group.

## Trust boundaries

- Authenticate the [Harness Bridge](../../docs/subsystems/terminal.md#harness-bridge-and-tmux)
  by user, capability, runtime coordinates, PID creation time and Job.
  Only local interactive children receive capabilities and the tools path.
  Reject unsupported tmux options. Keep diagnostics metadata-only.
- Resolve PowerShell from trusted installations before absolute PATH entries.
  Never probe a CWD candidate. Keep [Linux PTYs](../remote/terminal/CLAUDE.md)
  separate. Keep vendor compatibility shims narrow and ETW tracing excluded.
- [Clipboard](../../docs/subsystems/terminal.md#clipboard-links-and-mouse)
  priority is text, file paths, then temporary PNG paths. OSC 52 is write-only.
  Activate only complete HTTP(S) links on deliberate Ctrl+click.

## Input and rendering

- Deliver text and IME commits once before legacy accelerators. Drop pending
  input on rebind. Preserve application mouse reporting and Shift override.
  The [Screen prefix](../../docs/subsystems/terminal.md#keyboard-and-ime)
  is a fork default. A doubled prefix sends the literal control byte.
- Never publish zero extents or [placeholder grid sizes](../../docs/subsystems/terminal.md#paint-and-resize). Share measured cells
  across PTY geometry, IME, paint and hit tests. Publish post-paint damage
  even without parent layout. Keep DirectWrite bound to the full client.
- Consume each [scrollback change](../../docs/subsystems/terminal.md#scrollback-and-column-reflow)
  once. Anchor scrolled content, preserve wide cells and reflow history separately
  so ConPTY repaint cannot overwrite it.

Run the affected `*Terminal*:Tmux*:*Capture*` suites. For live probes use
targeted window messages and an isolated profile, never foreground `SendInput`.
Check native pixels across streaming output, hide/show and resize.
