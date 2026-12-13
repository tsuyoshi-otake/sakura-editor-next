# Remote integrated terminals (#318)

Read `CTerminalTool::BindRemoteWorkspace` for the switch, `RemotePanel`
for readiness and `remote/terminal/RemoteTerminalBackend.h` for the Linux PTY.
The panel accepts a verified workspace, session identity and epoch. Rebinding
that exact connection preserves panes. A new epoch or authority closes its old
panes and opens fresh shells only when the panel is active or the user requests
one. A disconnected or unverified workspace leaves the panel offline.
`ReturnToLocalWorkspace` is the sole transition back to the previous local tabs.

The Windows runtime is registered with the local Harness Bridge and trusts
Windows process identity. Linux PTYs have neither Windows Job membership nor
that identity. Keep the Windows manager and its groups parked and the active
Linux runtime private to its authority. Pass no PowerShell profile, Windows
environment, local task launch, agent restore command, or local path to Linux.
Continue tab IDs across manager changes and fence wakeups by authority. Never
carry a keyboard prefix, IME composition or a queued input retry to a new PTY.

The current agent supports interactive `/bin/bash` in the bound project root.
Shell integration, selectable Linux profiles, Harness routing, multi-client
attachment and PTY persistence are unavailable. Retention is zero. Disconnect,
workspace replacement, explicit close and app exit release the owning runtime.
There is no replay, lease renewal or claim that the previous process resumed.
Panel hiding leaves the running PTY alone. The backend reports local cleanup,
Linux exit confirmation and signal separately. A lost connection alone cannot
prove the shell or all its descendants stopped.

The status strip takes its authority from the verified connection. OSC titles
do not identify the host or establish a working directory. File links and
OSC 8 remain outside the supported link contract. `ResolveRemoteTerminalWebLink`
accepts ordinary HTTP(S) links and requires a live Ports lease for localhost
or 127.0.0.1. The current forwarding service targets IPv4 only. Reject IPv6
literals and ambiguous host spellings instead of opening a Windows loopback
endpoint. Never log URL text. Text paste uses the existing VT input path.

## Linux task terminals (#318 F10, #453)

The verified remote panel owns a single private runtime. Use
`RemoteTaskRuntime(epoch)` for the remote task service only while that exact
window and connection are current. Instance IDs are scoped to the returned
runtime. A delayed callback must check the original owner as well as the
epoch because different window sessions can have equal epoch numbers.
Changing authority closes both interactive and task instances and rejects
further creation on a retained runtime. Session factories refer weakly to
the panel so a task service cannot keep the window alive.

The runtime selects `CreateRemoteTaskBackend` for a Task-origin request,
with explicit Linux executable, arguments and working directory. The host
uses `AttachRemoteTaskTerminal` for the already-launched instance. Its
PTY status is looked up by assigned instance ID, independent of launch or
attachment order. The existing Task projection owns output from the first
read, reveal policy, exit status and close-on-exit. Attaching never creates
an interactive shell. The local attach path refuses a remote projection.
The menu uses `workbench.action.tasks.runTask` and
`workbench.action.tasks.build` on a connected project. The native terminal
accepts ordinary input and resize after confirmed launch. Task reruns go
through the task service. The Bash-only file transfer action is unavailable
on task PTYs, even if the configured task executable happens to be Bash.

## Remote image paste and file drop (#318 F08/T4, #464)

The installed VS Code desktop workbench at revision `69047191fc` uses
`workbench.action.terminal.paste` for text. A file drop calls
`sendPath(resource, false)` on the chosen terminal, with shell-specific
path preparation and no Enter. A Windows image or file has no local Linux
path that can safely follow that path. This fork adds a transfer step and
requires separate confirmation because the program reading the PTY may
have changed by the time the upload completes.

- The viewport selects the remote capture sink at creation. `RemotePasteCapture`
  gives CF_HDROP priority over clipboard text that might expose a Windows
  path. Next come nonblank Unicode text on the ordinary VT input path, PNG,
  then uncompressed DIBV5 or DIB. A file or image snapshot never uses local
  PNG staging or Windows path substitution. Capture admits two snapshots
  per process. Each image dimension is at most 8192 pixels and its decoded
  data at most 64 MiB. Drops admit regular files on fixed or removable
  drives with a UTF-8 basename of at most 240 bytes. UNC and device paths
  and reparse-point leaves are rejected.
  `HandleRemoteCapture` reserves one operation per panel for its original
  tab, PTY status object, connection epoch and input generation. A new
  request while busy is refused. A retired viewport cancels its capture.
- The remote status strip reports capture, upload percentage, cancellation,
  pending paste, submission and terminal outcomes. The original pane offers
  **Paste paths** and **Cancel**. Shift+F10 or the Applications key opens
  the same actions while a transfer is active. The UI observes updates
  only during a transfer, with a slower lease check while awaiting consent.
  Each batch is bounded to 16 files and 64 MiB. Published files have a
  one-hour lease. The PTY service validates paths and the lease again
  before an input can be submitted.
- `ConfirmTransfer` requires the original live pane and a fresh user
  decision. It checks the viewport's IME, pending surrogate, backpressure,
  prefix state and runtime queues before and after the dialog. Ordinary
  typing, an input-method composition, a pane switch or rebinding fences
  pending input. An invalidated action cannot target another tab, even
  when that tab reuses the same numeric ID. File paths never enter the
  ordinary input retry buffer. Only a confirmed request carrying the
  matching transfer ID is passed to the PTY service.
- Input is limited to the original, verified interactive Bash receiver.
  A changed receiver or input stream can leave files pending. Cancel the
  batch if the original receiver is no longer available. No arbitrary
  CLI, nested SSH, container or multiplexer visibility is promised.
  The UI never appends Enter. Acceptance means only terminal input
  acceptance. Lost acknowledgement is shown as unconfirmed and never
  retried automatically.

Use `TerminalTool.Remote*` (including `TerminalTool.RemoteTask*`),
`TerminalTool.UnverifiedRemote*`,
`TerminalRemoteTransferTest.*` and `TerminalLink.Remote*` for the panel,
transfer and link contracts. An injected
backend tests routing and input ownership only. Real WSL and SSH PTY behavior
requires separate live verification.
