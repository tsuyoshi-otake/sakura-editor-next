# P3 Terminal and Task Backend Guidance

## Sakura-scoped tmux facade and Harness Bridge (Issue #277)

The editor process owns one shared `CTerminalRuntimeService` and one authenticated
Harness Bridge. Terminal panels and Task runs are projections/clients of that
runtime; they must not create a second terminal authority. The bridge is a
current-user, editor-local named-pipe boundary whose capability, immutable
profile/editor/runtime coordinates, PID creation time, and Job membership all
have to match. Missing or stale identity fails closed.

`terminal-tools/sakura-tmux.exe` and its byte-identical `tmux.exe` alias expose
only the documented tmux 3.7c command subset. This is a fork extension, not an
upstream tmux server and not a VS Code capability. `sakura-harness.exe` owns the
separate structured message/run namespace; do not advertise those operations as
tmux commands. Unsupported commands and options must terminate explicitly with
nonzero status instead of approximating a different Sakura action.

Only interactive integrated-terminal children receive the three capability
environment variables and a prepend of the package-owned `terminal-tools`
directory. Task children explicitly remove those variables and never receive
the shim path. Do not mutate the editor process, user, or system PATH. Terminal
content and structured payloads remain absent from diagnostics; queues, capture,
input, waits, frames, argv, stdin, and responses all retain hard bounds.

## tmux commands drive the panel (2026-11-08, #403)

Reported: an agent's `tmux new-window` / `split-window` created runtime panes
that the panel never showed, `kill-pane` / `kill-window` left their tabs behind,
`select-window` / `select-pane` did not move the panel, `-d` was ignored, a
command without `-t` acted on whichever pane the runtime selected last, and the
preset's ClosePane did nothing on a lone pane.

**The implicit target is the caller's pane (`$TMUX_PANE`).**

- `HarnessBridgeOperationDispatcher` passes the authenticated
  `request.target.paneId` as a `TmuxCallerContext`. It travels through
  `TmuxCli::Run` and `TmuxCommandDispatcher` into `TmuxTargetResolver::Resolve`.
- Without `-t`, a command targets the caller's pane, window and session.
- A selector with no session part (a bare window or pane index) is scoped to the
  caller's session and window. An explicitly named window still means that
  window's active pane.
- A caller with no live pane falls back to the active session, as before. Test
  harnesses and a pane closed in the meantime take this path.
- A caller-derived target counts as a stable identity (`usedStableIdentity`).

**IDs reach every session; `window.pane` needs no session.** The facade exists
so agents (Codex, Claude Code) can drive other windows and panes, and every
panel terminal is its own runtime session. So the resolver follows tmux's
`cmd-find` grammar for the forms agents write:

- `%N` and `@N` name one pane / one window in any session. `@N` with no
  session part searches every session and is a stable identity. `s:@N`
  still requires the window to be in `s`.
- `w.p` without a colon means window `w`, pane `p` (`0.1`, `@6.1`). The window
  is looked up in the caller's session. More than one `.` is a syntax error.
  As in tmux, a window *name* containing `.` is therefore never matched by
  name: `-t my.win` and `-t s:my.win` both mean window `my`, pane `win` (a
  window command ignores the pane part). Target such a window by `@N`.
- A no-session `@N` / `%N` still needs some current session to start from.
  With the real runtime that always exists: the model keeps an active session
  while any session exists, and an empty snapshot is rejected first.
- Test: `TmuxCompatibility.WindowIdsReachOtherSessionsAndWindowDotPaneNeedsNoSession`.

**`-d` is honored by the topology model.** For a detached create or split,
`TerminalCollectionModel` leaves the session's active window, the window's
active pane and the active session alone. The first window of an empty session
still becomes active.

**Topology changes are announced.** `CTerminalRuntimeService` publishes
`TerminalInstanceEventKind::TopologyChanged` after every successful
create/split/select/close that changed something.

- It publishes outside the runtime lock.
- It publishes only after the new instance exists, so a listener that rereads
  `CollectionSnapshot()` can resolve it.
- The event names no pane; listeners reread the snapshot.
- A create or split whose instance fails to start rolls its topology back and
  still publishes. That is deliberate: the revision moved twice, and a listener
  woken by another operation may have reconciled against the intermediate
  snapshot. The extra wake costs one no-op reconcile; skipping it could leave a
  tab for a pane that no longer exists.

**The panel reconciles; it never guesses.** The event reaches `CTerminalTool`
as one coalesced `kTopologyChangedMessage` (gate flag `topologyWakePending`).
`TerminalTabManager::ReconcileTopology()` does three things:

- It removes tabs whose pane is gone, without a close request: the runtime has
  already closed it.
- It adopts each untabbed pane of a session the panel already holds, walking
  windows in order and leaves in layout order.
- It reports the runtime's current pane when it changed since the last
  reconcile.

`CTerminalTool` applies the result with these rules:

- A tmux window is a terminal group, as the preset digit chords already assume.
- A runtime split becomes a split in its sibling's group, on the runtime
  orientation.
- Selection follows `select-window`, `select-pane` and attached creates.
- When the active terminal is removed, the `DeleteTerminal` successor rule
  picks the next one.
- Keyboard focus moves only if it was already in a pane, so a background agent
  never takes it from the editor.

**Closing a panel terminal closes only its pane.** A session can now hold
tmux-created siblings, so `DeleteTab` and `RestartTab` close only the tab's own
pane. They try `ClosePane`, then `CloseSession` for a lone pane, then the
instance itself. `ClearTabs` still closes everything.

**Pane lifetime (#460).** On successful pane, window or session removal,
`CTerminalRuntimeService` stops accepting new lookups for the removed panes
and releases their capture indexes. A pane renderer pins its exact instance
through `AcquireProjection` until both borrowed pointers are unbound. The
service releases the instance once removal and completion have both happened,
in either order. Keep the small completion record for late
`WaitForInstanceClose` calls. An exit by itself keeps the final frame.
Hiding a panel and detaching a workspace keep their existing session lifetime.

**Preset ClosePane closes a lone pane.** tmux `x` / Screen `X` on a group's last
pane closes that terminal instead of doing nothing. Like Kill on the last
terminal, this leaves the panel's empty placeholder renderer (tab 0).

Not covered, deliberately:

- Panel-created splits and groups are still separate runtime sessions. `tmux
  list-panes` run from one of them does not list the others.
- A detached workspace projection is not reconciled until it is reattached.
- Preset CloseTerminal (tmux `&`) still closes only the focused pane, not the
  whole group.
- A tmux-created pane starts in the runtime's default working directory (the
  editor process's), not the session's start directory. The E2E found this; it
  is a separate issue.
- Every reconcile rebuilds the pane renderers, even for a background
  `new-window -d`. Pane HWNDs are not stable across topology changes.

Verified 2026-11-08 on x64 Debug:

- **Fail-before.** Each of the 9 new tests failed with its fix disabled and
  passes with it:
  - the bridge wiring;
  - the resolver (`TmuxCompatibility.ImplicitTarget*`, `CommandsWithoutTarget*`;
    `WindowIdsReachOtherSessions*` fails without the global `@N` lookup and,
    separately, without the `w.p` split);
  - `detached` (`TerminalCollectionModel.DetachedWindowAndSplit*`);
  - the publish (`TerminalRuntimeService.TopologyChanges*`);
  - the panel (`TerminalTool.TmuxCreatedWindowsAndPanes*`,
    `TmuxWindowCommandsFromThePanelTerminal*`);
  - the preset (`TerminalTool.TmuxPresetClosePane*`).
- **Real window.** A throwaway `-PROF=` profile was driven with PostMessage
  only. All 11 checks passed:
  - `split-window -h` gives two side-by-side panes in one group;
  - `display-message -p '#{pane_id}'` answers per caller;
  - `send-keys` without `-t` from the left pane runs in the left pane's pwsh,
    while the right pane is the runtime's current pane;
  - `new-window -d` keeps the visible group;
  - `new-window` switches to a new group, and `select-window` switches back;
  - `kill-pane` removes its pane;
  - `kill-window` removes its windows, and the list hides again (the pane
    regains its single-terminal width);
  - a second panel terminal is its own session (`$2` beside `$1`); from it,
    `select-window -t '@1'` brings T1's group back, and from T1
    `kill-window -t '@4'` removes the second terminal;
  - `Ctrl+A X` closes the lone terminal, and no shell restarts.
- **Probe pitfalls:**
  - Pane HWNDs are recreated on every topology change. Locate panes by position
    and identify each one by asking it for `#{pane_id}`.
  - In pwsh, a bare `@1` is splatting, so quote window IDs (`-t '@1'`).
    Unquoted, the command silently loses its target.

## Ownership

The terminal session service owns PTY/process creation, environment, input,
output, resize, exit, cancellation, and restore. A panel is a view of a session;
hiding or destroying the panel must not accidentally kill or orphan it.

Each launch reaches exactly one terminal outcome, including spawn failure,
normal exit, signal/forced exit, cancellation, host loss, and shutdown timeout.
Bound output queues and background work, and never block the UI thread on PTY
I/O. Tasks compose terminal sessions and problem matchers through stable
services, with deduplicated launch and bounded retry/cancellation.

No terminal here is reachable from an extension. `TerminalTabManager::Impl::Tab`
co-owns the input adapter, model, parser, and `CTerminalSession`, so the UI tab
is currently the authority for process lifetime and there is nothing an
extension-facing service could borrow. The VS Code Terminal API therefore fails
closed with `UnsupportedCapability`; the reasoning and the gating conditions are
recorded in [`../../src/exthost/CLAUDE.md`](../../src/exthost/CLAUDE.md).
Extracting a runtime-owned terminal-instance authority — shared with Task
execution, with this manager and the panel becoming projections of it — is the
prerequisite for changing that, and it is a larger change than wiring an RPC to
`CTerminalTool`.

## Verified Terminal Boundary (2026-07-31)

`CTerminalSession` already isolates the ConPTY backend behind
`ITerminalBackend`, bounds input/output queues and drain work, and exposes
explicit Idle/Starting/Running/Closing/Exited/Failed states. Keep ConPTY handles
private to the backend.

## MinGW vendor compatibility (Issue #83)

The experimental MinGW build compiles the same Sakura-selected Windows Terminal
parser/input/Unicode subset as MSVC. Its compiler boundary is owned by
`terminal/vendor/windows_terminal/sakura_compat`: MinGW-only `__assume`, ETW
declarations, and the minimal WIL surface (handle/string helpers and the flag
operations reached by the input files) are kept there while imported vendor
files remain textually unchanged. The ETW tracing implementation is still
excluded, so no telemetry capability is implied. Do not add a broad WIL shim or
silently disable terminal code to make a new MinGW error disappear; stop at the
closed subset and record a separate compatibility decision.

The Task configuration catalog is owned under
`workbench/tasks/CLAUDE.md`. A catalog entry is not an execution session.
Execution must inject its terminal/session factory, preserve argument
boundaries, assign stable run IDs, bound concurrently active runs, and own
cancel/Stop cleanup independently of panel visibility. Process tasks and shell
tasks require different launch-policy paths; do not concatenate a shell command
inside the catalog.

`CTerminalSession` now supplies the lifecycle shape required by
`ITaskExecutionSession`: `BeginClose()` is nonblocking and idempotent, and
`WaitForClose(absoluteDeadline)` returns `Closed` or `DeadlineExceeded` only
after the backend and all workers are quiescent. A callback/worker self-wait
returns `InProgress` and leaves finalization with an external owner. Start is
fenced by a concurrent close request, and callback-origin destruction retains
the shared implementation until the close worker completes. Never reintroduce
a live-worker detach or reinterpret a reporting deadline as permission to
release active backend work.

`ITerminalBackend::WaitForExit` now returns a typed `Exited`, `TimedOut`, or
`Failed` result. ConPTY caches the root process exit code and reports `Exited`
only after both the root and its job-owned descendants have terminated; output
EOF alone is never treated as process exit. `TerminalSessionCallbacks::completed`
fires exactly once after backend close and reader/writer quiescence and
distinguishes natural exit, requested close, and failure. Keep the real exit
code at this post-quiescence boundary.

`CreateRuntimeTaskTerminalSessionFactory` binds workbench tasks to the shared
terminal runtime. `CTaskTerminalSessionFactory` also supports an injected
standalone session. Process tasks preserve
the executable and argument vector. Shell tasks pass through the injected
PowerShell launch policy, which is the only owner allowed to serialize argument
tokens. Cancellation and close remain distinct, and an explicit service-owned
close does not race a second session-exit publication.

PowerShell auto-discovery never uses process CWD as an executable search root.
The shared Windows resolver parses PATH itself, ignores empty and relative
entries, and returns only an absolute existing candidate. Explicitly configured
and known-installation candidates may use the existing bounded version probe;
an automatically discovered PATH candidate without file version metadata is
not executed merely to discover its version. Known installation sources run
before PATH so an untrusted duplicate cannot suppress them.

### Task tab ownership (#453)

`TerminalTabManager::AttachTaskTab` projects an existing Task instance without
creating an interactive session or a topology pane. The raw output observer
is installed before the reader starts. It receives each read for problem
matching, including output emitted before Start returns. The parser and model
stay on the instance. While unbound, the reader drains the bounded session
queue there. Acquiring the task projection crosses a mutex barrier before
the renderer can borrow the model. Only the UI drains frames while bound.
Unbind renderers before releasing this lease. A detached workspace can keep
receiving output and reacquire the same model.

Terminal completion and presentation can run in either order. Reannounce
pending output on attach and after each partial UI drain, including when
session callbacks have already been cleared. Keep the task label, exit
status and final frame until the user closes the tab or `presentation.close`
requests removal. Task reruns enter through the task service. Never relaunch
a task as an interactive profile or reuse a task as an idle shell. See
`../workbench/tasks/CLAUDE.md` for reveal policy and compatibility limits.

Terminal output can paint a single row without any parent layout redraw.
The native composition target then needs its own post-paint publication.
`CTerminalWnd` posts one coalesced commit after `EndPaint`. The surrounding
layout transaction can commit first. If the viewport still has unpainted
damage, its next paint owns publication. The terminal keeps uncollected
compact damage across replacements in the CPU worker mailbox. A trace with
matching PTY reads, UI drains and model damage only establishes that the
rows reached the viewport. Check native pixels separately, as in
`TerminalSurfaceAdapter.StreamingRowsPublishNativePixelsWithoutAnotherParentLayout`.

## Workspace Transitions and Native IME

An in-place folder transition is a terminal projection boundary. Compare the
canonical `workspaceIdentityKey`; aliases of the same folder do not cross the
boundary. `CTerminalTool::SwitchWorkspace` is the window-owned API for this
transition: callers supply the old key, new key, new default CWD, and whether
the Terminal View should be visible after the switch.

`CTerminalTool` keeps a process-local registry keyed by
`WorkspaceContextSnapshot::workspaceIdentityKey`. Switching workspaces detaches
the current tab projection by typed runtime coordinates and reattaches the
target projection without closing or restarting live PTY/runtime instances. The
registry preserves terminal tab order, selected tab, terminal groups, recursive
split layout, focused pane, and default CWD for future terminals in that
workspace. A hidden target workspace with no saved terminal state stays
process-free until Terminal is revealed.

Every switch failure returns a typed `TerminalWorkspaceSwitchOutcome`. A target
attach or first-session start failure must restore the old projection before
the caller commits the workspace transition. Do not call `ClearTabs` or restart
sessions as part of a normal workspace switch; destructive close remains an
explicit terminal-close operation.

Verified 2026-09-02 with 38 x64 Debug and Release `TerminalTool.*` tests:
A->B->A preserves runtime instance IDs and recursive split/focused-pane state,
hidden B with no state starts no process until reveal, a B start failure
restores A before returning, destructive resets retain their old close contract,
and tool close terminates detached sessions. `CEditWnd` prepares the keyed
terminal projection before committing Folder or `.code-workspace` Project
activation and restores it when workspace validation fails. Full native
end-to-end Project-switch parity still depends on the Editor boundary documented
by the owning workbench subsystem; terminal tests alone do not prove it.

The native terminal owns Unicode IME commit delivery. Handle
`WM_IME_COMPOSITION`/`GCS_RESULTSTR` explicitly and encode the complete UTF-16
result once as UTF-8. Keep `WM_IME_CHAR` as the fallback for IMEs that use it,
and do not depend on `DefWindowProc` synthesizing `WM_CHAR`: that behavior varies
between IMEs and native full-screen TUI states. Session rebinding must cancel
composition and discard partial surrogate/backpressured input so old text can
never enter a replacement session.

## The terminal owns its own text keys (2026-08-07)

`CEditWnd::MessageLoop` runs `TranslateAccelerator` against the legacy
key-assignment table *after* the workbench `PreTranslateMessage` chain, and it
does so regardless of which child window has focus. A translated accelerator
consumes the `WM_KEYDOWN`, so `TranslateMessage` never runs and the `WM_CHAR`
this terminal converts into shell input is never produced. The default
assignment in `func/CKeyBind.cpp` binds bare `Space` to `F_INDENT_SPACE` and
`Shift+Space` to `F_UNINDENT_SPACE`, which is exactly why Space could not be
typed into the terminal while every other printable key worked: only Space has
an unmodified default binding, and the keys that do have one (`Tab`, `Enter`,
`BkSp`, `Esc`, arrows, `F1`–`F12`) are already claimed by `EncodeTerminalKey`.

`CTerminalWnd::PreTranslateMessage` therefore finishes the text-input path
itself: when `TerminalKeyNeedsTextDelivery` accepts the event it calls
`TranslateMessage`/`DispatchMessageW` and returns `true`, so the accelerator
never sees the key. The predicate is pure and lives beside the other encoders;
the Win32 half is only "does this virtual key map to a character", answered by
`MapVirtualKey(vk, MAPVK_VK_TO_CHAR)`. Modifier keys, `VK_APPS`, and the
`VK_PROCESSKEY` an IME sends while composing all map to zero and keep their
existing routing.

This matches VS Code, where terminal input goes to the shell unless the binding
opts out through `terminal.integrated.commandsToSkipShell`. Do not widen the
claim to `Ctrl`/`Alt` combinations: those belong to `EncodeTerminalKey` and the
Alt-printable path, and widening it would swallow the host commands that are
still reached through the accelerator.

Verified on 2026-08-07 against x64 Debug with a throwaway `-PROF=` profile. The
same probe typed `echo a b c` into the terminal and pressed Enter, disabling the
claim in place for the control run: with the claim enabled the shell received
`echo a b c` and printed `a b c`; with it disabled the shell received `echoabc`
and reported an unknown command. Every space, and only the spaces, disappeared.

Drive that probe with `PostMessage` to the `SakuraNativeTerminalWindow` child
and capture with `PrintWindow(hwnd, dc, PW_RENDERFULLCONTENT)`. Do **not** use
`SendInput`: it types into whatever currently holds the foreground, so the
moment the editor loses it the keystrokes land in an unrelated application, and
a lost-foreground run is indistinguishable from a key that did nothing. Posting
to the window exercises the same `GetMessage` → `PreTranslateMessage` →
`TranslateAccelerator` path this fix lives on, without touching global input
state or requiring the window to be unoccluded.

Known remaining divergences at this boundary, none of them faked: `Ctrl+/`
(`^_`), `Ctrl+,`, `Ctrl+.`, `Ctrl+;`, `Ctrl+:`, `Ctrl+-`, and `Ctrl+1`–`Ctrl+7`
are still claimed by the accelerator instead of reaching the shell, because
`EncodeTerminalKey` covers only `Ctrl`+letter, `Ctrl+Space`, and
`Ctrl+VK_OEM_4..7`. Conversely `Ctrl+B` and `Ctrl+J` reach the shell as `^B` /
`^J` and therefore do **not** toggle the Side Bar or Panel from a focused
terminal, although VS Code lists both commands in its default
`commandsToSkipShell`. Closing either gap requires a real
`commandsToSkipShell`-shaped policy rather than more special cases here.

### Workbench direct bindings yield to a focused terminal (2026-10-23, #372)

`CEditWnd::PreTranslateWorkbenchMessage` resolves the workbench's own
single-stroke bindings (`WorkbenchKeybindingState::DirectCommandId`:
`Ctrl+Shift+V`, `Ctrl+Shift+X`, `Ctrl+R`, `Ctrl+W`) before the Panel's terminal
sees the key. It used to do so regardless of focus, and a resolved binding is
consumed even when its executor declines. So `Ctrl+Shift+V` in a focused terminal
toggled the Markdown preview instead of pasting, `Ctrl+W` closed the active
editor, and `Ctrl+R` opened Recent instead of reaching the shell.

In VS Code, while a terminal instance has focus, a workbench keybinding fires
only when its command is in `terminal.integrated.commandsToSkipShell`. None of
these four commands is in the default list, and the `when` clause of
`markdown.togglePreview` also requires `!terminalFocus`. On Windows, terminal
paste is bound to both `Ctrl+V` and `Ctrl+Shift+V`.

`WorkbenchKeybindingState::HandleKeyDown` now takes a `WorkbenchKeyFocusContext`.
With `terminalFocus` set, every direct binding passes through to the terminal.
`Ctrl+K` chords still dispatch, because `terminal.integrated.allowChords`
defaults to true.

`terminalFocus` is `CTerminalTool::IsTerminalInstanceMessage(message)`. It is true
when the key targets a pane renderer or one of its children, and false for the
tabs list. It tests the key's target window rather than `GetFocus()`, because the
target decides whether the pane's own `PreTranslateMessage` claims the key
further down the chain. That is the same pane test, `IsPaneMessage`, that the
tool's terminal UI routing already uses.

This is only the minimal case of the policy. There is still no skip list, and so
no user setting, which is why `Ctrl+B` and `Ctrl+J` still reach the shell (see
above).

Known remaining gap: in VS Code, `markdown.togglePreview` also requires
`editorFocus` on a Markdown resource. With focus in another view, such as
Explorer, Sakura still toggles the active Markdown document's preview.

Verified 2026-10-23 on x64 Debug:

- **Unit, fail-before.** `WorkbenchKeybindingState.FocusedTerminalReceivesDirectBindingsNotInCommandsToSkipShell`
  failed before the gate existed (it got `ExecuteStableCommandAndConsume`, not
  `PassThrough`) and passes after. `FocusedTerminalStillDispatchesCtrlKChords`
  is the regression guard for `allowChords`.
- **Real window, before and after the fix.** An isolated `-PROF` profile was
  launched with this repository's `CLAUDE.md` open and the Terminal shown. Keys
  were posted with `PostMessage` to the target HWND after
  `AttachThreadInput` + `SetKeyboardState` set the modifiers. No `SendInput` was
  used and no foreground window was needed.

  | Check | Before | After |
  |---|---|---|
  | `Ctrl+Shift+V` in the editor toggles the preview on, then off | yes | yes |
  | `Ctrl+Shift+V` in the terminal pastes a command that writes a marker file | no | yes |
  | Preview visible after the terminal `Ctrl+Shift+V` | toggled on | stays off |
  | Editor still open after the terminal `Ctrl+W` | closed | open |

- **Real window, `Ctrl+R` and `Ctrl+Shift+X`, after the fix only.** A second
  probe uses the same profile and key method. A terminal `Ctrl+Shift+X` left the
  set of visible child windows unchanged, so Extensions was not revealed. A
  terminal `Ctrl+R` opened no `#32768` popup menu, so Open Recent did not
  appear. Positive controls show that both detectors work: the same keys sent to
  the editor did reveal Extensions and open the Open Recent menu. No before run
  was made for these two keys. Their fail-before evidence is the unit test.

## DirectWrite Damage Rendering

### Native font line boxes (Issue #295)

`CalculateTerminalFontMetrics` supplies nominal em size, fixed cell advances,
and minimum line height. When `CTerminalWnd` realizes its regular and bold GDI
fonts, raise the shared `cellHeight` to at least both realized `tmHeight`
values. Measure once at font creation/DPI change, not during painting. The
same height must drive PTY rows, paint rectangles, caret/IME placement, hit
testing, and invalidation. Never fix descender clipping by shifting text above
the cell: that can clip accents instead.

This follows the measured-font boundary in VS Code's xterm.js
[`CharSizeService`](https://github.com/xtermjs/xterm.js/blob/master/src/browser/services/CharSizeService.ts),
which derives height from font bounding ascent plus descent. Native GDI has
different line metrics from browser/DirectWrite typography: the installed
Cascadia Mono at a 12-pixel em has a 16-pixel GDI line box, exceeding the old
14-pixel estimate. The native grid therefore reserves 16 pixels at 96 DPI
rather than shrinking the 9-point font or cutting its glyphs. Column advances
remain unchanged. Fallback clusters remain bounded by the primary grid and do
not resize the PTY opportunistically during a paint.

Terminal render-plan rectangles use absolute client coordinates. Bind the
`ID2D1DCRenderTarget` to the stable full client/back-buffer rectangle even when
Win32 reports a one-row `PAINTSTRUCT::rcPaint`; keep the render plan, HDC clip,
and final `BitBlt` limited to the dirty rectangle. Binding DirectWrite only to a
non-zero dirty row changes the target geometry and can clip shaped fallback
glyphs (notably Japanese) until a later click, move, or full repaint. Preserve
the pixel regression that draws Japanese below row zero and immediately copies
only that damaged row.

## VS Code terminal padding (Issue #173)

Upstream VS Code reserves a fixed 20 CSS-pixel left gutter on `.terminal.xterm`
for command decorations; top, right, and bottom stay flush with the client.
Sakura keeps that same 20 DIP budget but apportions it across all four sides
(`TerminalViewportGeometry::kPaddingDip = 5`), so the character grid is inset
uniformly. This is an intentional divergence: Sakura does not yet own a
decoration gutter, and uniform inset matches the requested native padding
behavior. Scale the per-side padding with the window DPI (5/8/10 physical
pixels at 96/144/192 DPI) and use the same shared geometry for PTY column and
row sizing, render-plan rectangles, caret placement, native IME composition
placement, pointer/selection/mouse-report coordinates, and dirty-row
invalidation. A pointer in the padding clamps to the nearest grid edge.

Keep the full client rectangle filled with the terminal default background and
bound to DirectWrite; only the terminal grid starts inside the padding. The
overlay scrollbar remains pinned to the full client's right edge. A client
narrower or shorter than twice the padding can have a zero-extent grid, but the
existing terminal size contract still reports at least one row and one column.
Do not introduce a separate coordinate calculation at one of these consumers, or
a resize/input path will diverge from what was painted.

Verified on 2026-08-15 with x64 Debug and a throwaway `-PROF=` profile against
the earlier left-only gutter: opening `F_NEW_TERMINAL` produced its first prompt
pixel at x=20 on a 96-DPI terminal; the first 20 pixels were background-only.
Two unoccluded captures each compared `Graphics.CopyFromScreen` against
`PrintWindow(PW_RENDERFULLCONTENT)` with zero different pixels, and the profile
plus every run-owned Sakura process was gone afterward. Re-verify the
apportioned four-side inset the same way after this change.

Interactive terminal output uses event-driven leading-edge delivery. The
notification gate keeps at most one queued wake per tab; the UI thread consumes
that wake before draining the latest available output once, so output arriving
during the drain can own the next wake without flooding the message queue. A
key echo or short response is therefore never held behind low-priority
`WM_TIMER` dispatch, and sustained output does not create an unbounded backlog.
Do not reintroduce a fixed 16 ms application frame timer: presentation cadence
belongs to the workbench frame coordinator, while terminal timers remain
limited to protocol retry and synchronized-output expiry work.

## Bounded scrollback and viewport anchoring (Issue #250)

Use VS Code's stable `terminal.integrated.scrollback` configuration key and its
1000-line default. Profile, workspace, and folder changes apply immediately to
every existing model and are retained for future or restarted terminals; never
restart a PTY just to change its history limit. Setting zero disables retained
history, and reducing the limit discards the oldest rows first.

Sakura accepts 0 through 100000 lines. The 100000-line ceiling is an intentional
divergence from VS Code's wider configuration range. Full-width output and
frequently changing colors can still fill every column and create a run per
cell. Keep this limit even when short lines need much less storage.

The mutable screen and saved main screen use full-width cells and per-column
attributes. Scrollback keeps the written prefix (including literal spaces
and wide continuations) and attribute runs over the entire width (#460).
Use `TerminalRow::Columns()`, `CellAt()` and `AttributesAt()` for logical
coordinates in selection, capture, links, rendering and reflow. An unwritten
cell can have a background color even when it has no stored glyph. Preserve
the distinction between written end for wrapped rows and content end for
the last row of a logical line. Recycle history slots separately from the
mutable screen and compact reflowed history as each new row is emitted.
An occasional short line should reuse a large slot. Two consecutive small
occupants let the slot return oversized cell and attribute buffers.

`TerminalScrollbackChange` is the single model-to-viewport account of appended,
evicted, and cleared history. Consume it exactly once with the matching output
or configuration mutation. A viewport at offset zero follows the live bottom.
A scrolled viewport increases its offset by newly appended history so the same
retained content stays visible, then clamps only when that content has actually
been evicted. Shift selection coordinates by evicted rows and clear selections
whose complete range was discarded. While scrolled, repaint the bounded visible
viewport after history mutation; at the live bottom, keep ordinary dirty-row
damage and invalidate only the overlay scrollbar strip.

`CTerminalSession` destruction is also nonblocking. A live session pre-admits a
fixed slot in `TerminalWorkerRetirementService`; the lifecycle worker joins the
ConPTY reader/writer workers, and callback-origin destruction transfers its own
join handle to the four-thread bounded reaper. If lifecycle-thread creation
fails, the same close body runs as a fixed-slot reaper task. No terminal worker
is detached, and a UI destructor never waits on a backend. Explicit
`Close()`/`WaitForClose()` remains the external quiescence API for callers that
need a completion result.

## VS Code terminal groups and terminal list (Issue #174)

`TerminalTabManager` owns the independent terminal sessions.
`TerminalGroupLayout` (`window/TerminalGroupLayout.{h,cpp}`, #415 Phase 2) owns
the ordered groups, each group's recursive split tree (orientation, weights,
leaves as tab ids) and the active group. It is HWND-free and unit-tested by
`TerminalGroupLayoutTest`; every tree query and mutation goes through it, and
`CTerminalTool.cpp` holds none. `CTerminalTool` keeps the renderers, focus,
painting and gestures: it projects the active group's leaves and creates one
native `CTerminalWnd` per leaf in that group. The workspace projection registry
moves one model per workspace. Do not
reintroduce a primary/secondary terminal model or a pane-count cap. Splitting
inserts a new session immediately after the focused pane, and closing a
focused split removes only that pane until its final pane is gone.
`Alt+Left` / `Alt+Right` (and `Alt+Up` / `Alt+Down`) move focus between adjacent
panes; `Ctrl+PageUp` and `Ctrl+PageDown` move between terminal groups.

Restoring a Project's layout (#415 Phase 3) is a model-first transaction:
`TerminalGroupLayout::InstallGroup` validates a whole group (every tab once,
no empty group, splits with at least two children and matching positive
weights, `tabIds` equal to the depth-first leaf order) and appends it
without partial mutation; `CTerminalTool::GroupLayoutSnapshot` exports the
current projection's groups as plain data for the record, and
`CTerminalTool::RestoreTerminalGroupLayout` installs planned groups —
one terminal per leaf, each tree through `InstallGroup`, renderers rebuilt
once, the planned active leaf selected. A leaf whose terminal cannot be
created collapses out of its tree and is counted; a rejected group's
terminals are rolled back (a reused shell returns to a single-pane group,
created ones are deleted) so no half-built layout remains. A restored
shell leaf is a *new* shell started in its recorded directory (or the
Project folder when that directory is gone) — Sakura spawns it fresh where
VS Code revives processes — and a group that held only shells is never
recreated.

The terminal list's row order is the group layout's, not creation order
(#415 Phase 4): `TerminalGroupLayout::InstancesInOrder` yields the groups in
panel order, each contributing its terminals in depth-first leaf order —
upstream `terminalTabsList.ts`' `instances`. A row of a split group carries
the tree-glyph prefix inside its label (`TerminalSplitPosition` +
`TerminalSplitPrefix`: U+250C first, U+251C middle, U+2514 last); a
single-terminal group's label stays bare. Painting (`PaintTerminalTabs`),
hit testing (`TerminalTabAtPoint`), the list's Up/Down navigation,
scroll-into-view (`EnsureTerminalTabVisible`), and the context menu's
Sessions submenu all read the one ordered projection
(`OrderedListTabs`/`TerminalListRows`, exported for tests as
`CTerminalTool::TerminalListRows`); a tab not yet installed in a group sorts
after the grouped ones in creation order.

Unsplit, Join and Swap (#415 Phase 5) are `TerminalGroupLayout` operations,
each one transaction that reports `TerminalLayoutEdit::Unchanged` when it would
change nothing (the tool then rebuilds nothing):

- `Unsplit(tab)` is upstream `TerminalGroupService.unsplitInstance`: a leaf of a
  group with two or more leaves moves to a new group appended at the end, and
  the old group stays active. When the moved terminal was the active one, the
  old group's successor becomes active (DeleteTerminal's rule, upstream
  `TerminalGroup.removeInstance`).
- `Join(tabs)` is upstream `joinInstances`: the candidate is the group of the
  first listed terminal that is alone in its group, else a new group appended
  at the end; every other terminal leaves its group and is inserted right after
  the candidate's original leaf on the horizontal axis (upstream `addInstance`
  splices at `activeIndex + 1` without moving the active index, so later
  terminals land before earlier ones). The first listed terminal becomes active.
- `Swap(a, b)` exchanges two leaves' places; the weights stay with the places,
  as tmux `swap-pane` keeps the cells' sizes. `RelativeLeaf` gives the previous
  or next leaf of a group, wrapping.
- `CTerminalTool::CommitLayoutEdit` installs an edited copy and rebuilds the
  renderers once; a failed rebuild restores the previous layout and selection.

Surfaces:

- `workbench.action.terminal.unsplit` ("Terminal: Unsplit Terminal") and
  `workbench.action.terminal.join` ("Terminal: Join Terminals...") are
  registered by `RegisterTerminalCommands` (see
  `sakura_core/workbench/commands/CLAUDE.md`). Join offers every terminal that is
  not active and is alone in its group (`CTerminalTool::JoinCandidates`, list
  order) and joins the pick with the active terminal, the pick first, as
  upstream. `workbench.action.terminal.joinActiveTab` acts on the list's
  multi-selection, which this list does not have, so it is not registered.
- The terminal tool's own context menu offers "Unsplit Terminal" only for a
  terminal in a split, as upstream `terminalMenus.ts` hides it otherwise. It acts
  on the right-clicked list row, else the focused terminal, and calls the tool
  directly like the menu's other entries. Upstream has no menu entry for Join,
  so none is added.
- tmux preset (upstream tmux defaults): `{` is `swap-pane -U` and `}` is
  `swap-pane -D`, swapping the active pane with the previous or next pane of its
  group, wrapping, focus following the moved pane; `!` is `break-pane`, which
  unsplits the active terminal and selects it in its new last group. A lone pane
  makes all three a no-op. GNU Screen binds no swap or break by default, so the
  screen preset gains nothing.
- Divergence: upstream Join warns through its notification service
  ("Insufficient terminals for the join action", "All terminals are joined
  already"). This fork has none, so the two texts are the command's
  `NotApplicable` detail.
- The panel layout stays a view. Moving a terminal never changes its runtime
  pane id, so `select-pane`, `kill-pane`, `kill-window` and a later
  `split-window -t` keep acting on the right tabs wherever the panel shows them
  (`TerminalTool.TmuxPaneIdentitySurvivesUnsplitAndWindowClose`). A local panel
  selection now also records the runtime's current pane
  (`TerminalTabManager::SelectTab`), so a later external `select-pane` back to
  the previously current pane is still seen as a change.

### Drag and drop of terminals (#415 Phase 6)

Model operations (`TerminalGroupLayout`, one transaction each, `Unchanged`
when nothing would move):

| Drop | Operation | Result |
|---|---|---|
| Row of the same group | `MoveGroup` → `MoveInstance` | The leaf moves before the target when dragged up, after it when dragged down |
| Row of another group | `MoveGroup` (upstream `moveGroup`) | The whole group, tree unchanged, lands next to the target's group |
| List empty area | `MoveGroupToEnd` (upstream `moveGroupToEnd`) | The source's group becomes the last group |
| Pane edge | `MoveInstance(source, target, axis, side)` (upstream `moveInstance`) | The leaf lands immediately before/after the target, joining the target's group |

- Upstream's `moveInstance` index arithmetic (`indexOf + 1`, then `+ 1` again
  for `after`) does not always leave the source beside the target. The fork
  implements what the drop overlay promises: the source ends immediately
  before or after the target. The leaf joins the target's sibling row when that
  row lies on the drop axis, else a new two-child split replaces the target
  leaf, as `InsertPaneSplit` does. This was decided from the upstream source
  and the overlay's meaning; it has not been compared against a running
  VS Code.
- After a drop, the source's group becomes active and the source is selected
  (`CommitLayoutEdit`). A grabbed pane also takes keyboard focus; a dragged
  list row leaves focus in the list.

Gesture (`TerminalDragGesture`, `TerminalDragDrop.h`, pure and tested):

- A list row press arms the drag. It starts after the pointer leaves the
  `SM_CXDRAG`/`SM_CYDRAG` rectangle, as upstream `terminalTabsList` drags.
- **Fork extension: long-press pane grab** (owner request). A left press held
  on a pane body for 500 ms inside the drag rectangle grabs that pane. Moving
  first disarms it, so a normal drag still selects text. Upstream drags only
  the list row and the header label. A grab is offered only when something can
  take the drop (`CanDragTerminals`: at least two terminals, and either a
  visible list or two bound panes); otherwise the press stays an ordinary
  press. When the application had mouse reporting on and already received the
  press, the grab sends the matching release first, so a TUI never sees an
  unpaired press.
- The terminal tool holds capture for the whole drag. Esc, a right press, loss
  of capture, a lost left button, or the dragged terminal closing all cancel
  without changing the layout.
- Resting on a list row for 500 ms activates that terminal (upstream), so a
  pane of another group can then take a drop. Hovering near the top or bottom
  of a long list auto-scrolls it one row every 100 ms.

Feedback:

- **Fork extension: four drop zones.** A pane accepts a drop on its nearest
  edge (`HitTestPaneDropTarget`); ties prefer left/right, upstream's horizontal
  Panel axis. Left/right are upstream's `before`/`after`; top/bottom do the
  same on the vertical axis. Upstream has two halves on the Panel's one axis.
  The fork's groups nest both axes, so a two-zone pane could not express a
  stacked drop.
- The target half is painted by `TerminalDropOverlay`, a layered, click-through,
  non-activating popup owned by the frame, in `terminal.dropBackground`
  (upstream default `editorGroup.dropBackground`, alpha kept). The dragged pane
  is dimmed by a second overlay in the panel background at alpha `0x80`
  (fork addition, which shows what is moving).
- The list paints `list.dropBackground` on the target row, or on the whole list
  for a drop at the end. High Contrast uses the system highlight color, because
  upstream registers no HC value for this role.
- The cursor is `IDC_SIZEALL` over a valid target and `IDC_NO` elsewhere
  (Win32 stand-in for the HTML drag cursor).

Verified 2026-11-16, x64 Debug:

- `TerminalDragDrop.*` covers the zone hit test and every gesture exit.
  `TerminalGroupLayout.*` covers the three operations.
- `TerminalTool.*` covers the row move, the list end, hover then pane edge,
  long press then drop, the cancel paths, and the TUI release.
- Fail-before, by disabling one part at a time: the drop (4 tests fail), the
  TUI release and Esc cancel (2 tests fail), the long press (3 tests fail).
- Real window, throwaway profile, posted mouse messages: long press → hover
  over T1's row → drop on T1's left half joins the group with the moved
  terminal on the left. The overlay is exactly the left half. No overlay or
  capture remains afterward, and six grab+Esc cancels keep the layout.
- Dual capture, excluding the outer 8 px (DWM border and Windows 11 rounded
  corners, which `PrintWindow` never renders and which account for a constant
  2.15% of the whole window):
  - After the drop: 0.017%.
  - All six cancels and a forced-redraw noise floor: 0.003%.

The active group is a recursive split layout. Upstream VS Code keeps bottom-
Panel splits on one axis (side-by-side); nested panes and vertical splits are
an explicit Sakura multiplexer extension. A split on the same axis as the
focused pane's immediate parent joins that sibling row/column and equalizes
the whole row/column. An orthogonal split replaces only the focused leaf with
a two-child local split, so a left full-height pane can sit beside two stacked
panes on the right:

- `workbench.action.terminal.split` / `Ctrl+Shift+5` / the Split header action
  add a horizontal (side-by-side) pane.
- `SplitTerminalDown` / `Ctrl+Alt+5` / Alt+Split header action / the Split
  Down header button / the context menu "Split Terminal Down" entry add a
  vertical (stacked) pane.

The Split Down header button (owner request, 2026-11-07) is a fork extension:
VS Code's terminal view title has only Split, whose Alt variant is the
orthogonal split. It sits between Split and Kill, shares their
`inlineActions` visibility, and Alt+click on it splits right, mirroring Split.

`TerminalPaneLayout` is the one geometry authority: it uses a 4-DIP inter-pane
divider, honors the 80-DIP minimum along each split axis when the available
extent permits it, and distributes any remaining extent from each internal
node's positive weights. Newly-created same-axis siblings start with equal
weights; divider dragging changes only the local split node. The typed
`terminal.integrated.tabs.location` policy selects the left or right list
boundary; the resulting pane/list rectangles still come only from
`TerminalPaneLayout`. When a group must be rebuilt, suppress parent-focus
handling until every child has been detached. Closing a focused native child
synchronously transfers focus and may otherwise re-enter layout against a
pane that is being destroyed.

The terminal list is a right-side projection of all `TerminalTabManager`
sessions. It is hidden for zero or one session and, for two or more sessions,
uses the VS Code normal-list policy of 120 DIP preferred width, 80 DIP minimum
width, and a 1-DIP separator. A list row is selected by single click and focused
by double click (`Ctrl+Shift+\\` focuses the list). When the list has more rows
than its height can display, it scrolls by mouse wheel and keeps the selected
row visible. It must never be modeled as
another terminal group or as the authority for process lifetime.

The typed visibility predicate implements VS Code's `tabs.enabled` and
`tabs.hideCondition` values (`never`, `singleTerminal`, `singleGroup`); its
`singleGroup` branch uses the number of terminal groups, never the number of
terminal sessions in one split group. The pure `ShouldShowTerminalTabPolicy`
helper resolves a `showActions`/`showActiveTerminal` condition against the
current number of terminal groups (not split panes) and the narrow-list state.
The header uses the separate `ShouldShowActiveTerminalHeader` projection: when
the active group is split, the focused pane's identity remains visible under
`singleTerminalOrNarrow`, as in the observed VS Code split-terminal chrome.
Explicit `always`, `singleTerminal`, and `never` settings remain authoritative.
This is an intentional fork-side presentation choice because the split panes
otherwise lose their compact active-pane identity while the terminal list is
present.

Header title actions follow VS Code's view-title `when` clauses, and a false
clause means the action is absent, never a disabled placeholder (2026-10-22).
`CTerminalTool::HeaderActionVisibility()` is the one projection used by every
header layout, paint, hit test and click, through
`CalculateTerminalHeaderLayout(..., TerminalHeaderActionVisibility)`; a hidden
action gets an empty rectangle and leaves its space to the actions to its left.
- Active-terminal entry (Profile slot, VS Code's single-tab Focus item):
  `ShouldShowTerminalHeaderActiveTerminal`, always present when `tabs.enabled`
  is false (VS Code's switch-terminal select box takes that place).
- Split, Split Down (fork extension) and Kill: `ShouldShowTerminalHeaderInlineActions`, VS Code's
  `shouldShowViewInlineActions`. They are absent when `tabs.hideCondition` is
  `never` (the visible list has its own inline actions), present when
  `tabs.enabled` is false, otherwise decided by `showActions`.
- New, the launch-profile dropdown and More are always present; More is VS
  Code's view-title overflow menu and is not governed by `showActions`.
With the defaults, adding a second terminal group therefore collapses the
header to `+ v ... | maximize close`. Before this change the Profile icon,
Split and Kill stayed in place, drawn in the border color, which looked broken.

The row projection now resolves the
default `terminal` codicon through the existing ThemeIcon/Codicon infrastructure
and paints it in the geometry-owned icon slot; `defaultIcon`/`defaultColor`
customization remains deferred because Sakura has no terminal-profile icon/color
source yet.
All nine tab policy keys are read in one coherent configuration snapshot by
`CEditWnd` and pushed as plain data through `CTerminalTool`. Configuration
notifications marshal to the UI thread and invalidate layout/paint without
restarting a PTY or entering `TerminalTabManager`. Nested/grid terminal
arrangements are part of the recursive terminal-group contract above; they
remain a fork extension rather than a claim of upstream VS Code bottom-Panel
parity.

## Clipboard and Selection Interaction

On Windows, the native terminal follows the VS Code/Windows Terminal host
selection convention: with terminal mouse reporting disabled, right-click copies
and clears a non-empty selection, while right-click with no selection pastes
through the existing bracketed-paste encoder. Paste preference is:

1. Non-empty Unicode text (unchanged VS Code/Windows Terminal behaviour)
2. `CF_HDROP` file paths from Explorer (quoted when needed)
3. Clipboard image (`PNG` / `CF_DIB` / `CF_DIBV5`) saved as a temp PNG under
   `%TEMP%\sakura-editor\terminal-paste\` with the absolute path pasted. After
   each successful save the folder keeps only the newest
   `kMaxRetainedTerminalPasteImages` (32) PNGs so a long session cannot fill
   Temp unbounded. Files still live long enough for multi-image Claude Code /
   Codex turns within that window.

Step 3 is a Sakura-native helper for Claude Code, Codex, Cursor CLI, and similar
tools that accept image *paths* rather than raw bitmaps. Stock VS Code does not
do this without an extension; do not claim upstream parity for it. When a TUI
has enabled mouse reporting, preserve the application's right-click event;
`Shift` explicitly opts into host selection/clipboard handling. Selection ranges
are stored as half-open cell intervals, but mouse endpoints must be normalized to
include both drag endpoints and the complete continuation cells of wide graphemes
before painting or extracting clipboard text.

### Double-click messages, word selection, and keyboard copy (2026-10-22)

The terminal window class has `CS_DBLCLKS`, so a press that follows a click
within the system double-click time arrives as `WM_xBUTTONDBLCLK` instead of
`WM_xBUTTONDOWN`. Treat every `DBLCLK` as a press (selection start, mouse
report, link gesture). Dropping it was the reported "sluggish copy": a quick
click followed by a drag made no selection, so the next right-click pasted
instead of copying. Measured on x64 Release with a throwaway `-PROF=` profile
(posted messages, then clipboard read): 3 of 3 rounds pasted before the fix and
3 of 3 copied after it. The input handlers themselves measured sub-millisecond,
so do not look for this class of symptom in paint cost first.

A left double-click selects a word with `SelectTerminalWord`, using VS Code's
default `terminal.integrated.wordSeparators`
(`` ()[]{}',"`─‘’“”| `` plus space); a separator or empty cell selects only
itself, and the result is built as a half-open range directly — passing it
through `NormalizeTerminalSelection` would include one cell too many because
that helper treats the end as inclusive. The setting is not configurable yet.

Keyboard copy follows VS Code on Windows: `Ctrl+C` with a selection is
`workbench.action.terminal.copyAndClearSelection` (so a second `Ctrl+C` reaches
the shell as SIGINT), `Ctrl+Shift+C` is `copySelection`, and `Ctrl+C` without a
selection sends `^C`.

Host clipboard paste goes through `EncodeTerminalClipboardPaste`, which applies
xterm.js `prepareTextForTerminal` (CRLF and LF become CR) and, inside bracketed
paste, `bracketTextForPaste` (ESC becomes U+241B so pasted text cannot close the
bracket). `EncodeTerminalPaste` keeps raw bytes on purpose: the tmux facade's
`PasteText` path depends on them.

### OSC 52 is write-only (documented divergence)

VS Code loads the xterm ClipboardAddon, which both writes the clipboard on
`OSC 52 ; Pc ; base64` and answers the `?` read query. Sakura implements the
write and deliberately ignores the read: answering it hands the user's
clipboard to any program that can print an escape sequence, including `cat` of
an untrusted file. `TerminalDispatch` decodes base64 (malformed input writes an
empty string like xterm; requests over 1 MiB decoded are dropped), converts
UTF-8 with U+FFFD replacement, and stores only the latest request in
`TerminalModel`. The drain carries it out as `clipboardWrite`, and
`CTerminalTool::HandleOutput` writes it on the UI thread through the shared
`WriteTerminalClipboardText`. The selector `Pc` is not interpreted; every write
goes to the Windows clipboard.

This is what makes a TUI's own selection copy work: Claude Code (mouse
reporting on) handles the drag itself and copies through OSC 52. Verified
2026-10-22 on x64 Release: after a drag inside Claude Code the Windows clipboard
held the selected row, including U+00B7. Right-click inside such a TUI is still
delivered to the application (see above); Claude Code then reads the clipboard
itself, which measured 0.7-0.9 s versus 20-35 ms for a host paste. `Ctrl+V` or
`Shift`+right-click uses the host paste path.

## Terminal Web Links (Issue #310)

`TerminalLink` detects HTTP(S) URLs in the model's cell coordinates. It joins
soft-wrapped rows, preserves wide/combining grapheme coordinates, and shares
`GetTerminalRow` with selection so scrollback and the alternate screen have the
same meaning. Detection is linear in the clicked logical line, bounded to 8192
cells and UTF-16 units. Oversized or incomplete lines return no link; never open
a truncated prefix. Mouse movement does not scan the full scrollback buffer.

`CTerminalWnd` owns the Ctrl+left-click gesture and the native browser boundary.
Only a release over the original target opens it, once. Dragging, release without Ctrl,
capture/focus loss, resize, output publication, scrolling, and session/model
rebinding cancel activation. A consumed down retains release ownership even
after cancellation, preventing an unmatched PTY mouse-up. Plain clicks and
selection continue through the existing input path. `SetLinkOpener` is the
injectable activation boundary; false reports failure without a retry. The
default calls `ShellExecuteW` with the detected URL as its sole target and no
command arguments. The injected callback receives only the URI; the native
window handle and registration callback stay in the viewport implementation.
Callback configuration and link-gesture state are private to that owner.
Ctrl-hover uses the hand cursor.

This implements the HTTP(S) subset of VS Code's terminal URI links:
https://code.visualstudio.com/docs/terminal/basics#_links . The native terminal
does not yet own an editor/file link resolver, arbitrary protocol policy, OSC 8
target metadata, or link-hover decoration/tooltip state. Those capabilities
remain unsupported; do not route them to arbitrary shell handlers or advertise
full VS Code link-provider parity. Their contracts must be added at the owning
boundary before broadening this web-link type.

Detector and native mouse/cancellation contracts are together in
`src/test/cpp/tests1/terminal/window/TerminalLinkTest.cpp`.

## Multiplexer Keybinding Presets (fork extension, documented divergence)

The terminal menu offers a `ショートカット` submenu with `なし` / `tmux (Ctrl+B)` /
`GNU Screen (Ctrl+A)`. Stock VS Code has no such feature and no such setting, so
this is an explicit fork extension, not upstream parity. Never present it as a
VS Code capability.

- **`screen` is the default (owner decision, 2026-08-20).** The registered
  default of `sakura.terminal.shortcutPreset` is `screen`, and
  `CTerminalTool`'s own initial value and `CEditWnd`'s read fallbacks all say
  `Screen` so a window with no readable setting behaves like one that read the
  default. The three sites must stay in agreement.
  Consequences the user accepted: `Ctrl+A` is claimed by the panel, so readline's
  beginning-of-line no longer reaches the shell on a bare press — `Ctrl+A`
  `Ctrl+A` sends the literal byte — and a real `screen` running inside the shell
  needs that doubled prefix too. `なし` in the submenu restores an unclaimed
  `Ctrl+A`, and the selection persists to the profile's `settings.json`.
- The chord table lives in `terminal/input/TerminalShortcutPreset.{h,cpp}` as
  pure logic with no Win32 windowing: `ResolveTerminalPresetKey` maps
  `(preset, prefix-armed, key)` onto a `TerminalPresetAction`. It is unit-tested
  in `src/test/cpp/tests1/terminal/TerminalShortcutPresetTest.cpp`.
- Every action maps onto a capability the panel already owns (new terminal,
  split right/down, close pane, close terminal, swap/break pane, focus pane/group,
  select group, focus the terminal list). A preset must never invent a capability, and must
  never approximate a missing one with unrelated state.
- Close pane (tmux `x`, Screen `X`) closes the focused pane even when it is the
  group's last one, so that terminal closes. It used to require a split and did
  nothing on a lone pane (#403).
- Pressing the prefix twice is deliberately reported as *not consumed*, so the
  ordinary encoder delivers the literal control byte. That is tmux's
  `send-prefix` and Screen's `C-a a`, and it is what a nested multiplexer needs.
- An armed prefix followed by an unbound key is swallowed rather than forwarded.
  Leaking `%` or `"` into the shell after a prefix is worse than doing nothing.
- Digit chords select terminal *groups*, because a tmux/Screen window is a group
  here rather than a pane, and both are treated as 0-based.
- Punctuation chords accept the US and JIS spellings of the same character
  (`"` is `Shift+VK_OEM_7` or `Shift+2`), and letter chords ignore Shift, so a
  layout or Caps Lock state cannot silently drop a binding.
- The selection persists as `sakura.terminal.shortcutPreset`
  (`none` / `tmux` / `screen`). The key is deliberately outside the
  `terminal.integrated.*` namespace: those identifiers must keep upstream
  semantics, and this concept has no upstream identifier to reuse.
- The panel never persists the value itself. `CEditWnd` reads the effective
  setting through `ApplyTerminalShortcutPresetSetting()` and writes a menu
  selection back through `PersistTerminalShortcutPresetSelection()`, the same
  split the color theme selection already uses.

## Tab presentation is resolved, not stored (Issue #232, PR 1A)

The tab list used to render whatever the process put in its OSC 0/2 title:
`DrainOutput()` overwrote `Tab::label` with `TerminalModel::Title()` and the
painter drew that field. pwsh reports its working directory that way, so every
row read `C:\Program Files\...`. VS Code's default is
`terminal.integrated.tabs.title` = `${process}`.

The manager now stores only raw data — `processName`, `profileLabel`,
`sequenceTitle`, `initialWorkingDirectory` — and `TerminalDrainResult` reports
`sequenceChanged`, not `titleChanged`, because an OSC title change no longer
implies the displayed title changed. `TerminalTabPresentation` is the pure
resolver that turns settings plus a context into a title and a description; the
tab list, the session dropdown, and the compact active-terminal label in the
panel header must all go through it, and nothing below `CTerminalTool` may hold
a display string. This keeps a recognized Agent CLI title visible even when the
single-terminal policy hides the tab list.

Rules for that resolver:

- It tokenizes into Text / Value / Separator. `${separator}` is conditional, so
  a chain of `wstring::replace` calls cannot implement it: an empty variable
  between two separators has to collapse the pair into one, and a separator at
  either end has to disappear.
- A **known but unavailable** variable resolves to empty and collapses. An
  **unknown** variable is omitted, matching VS Code's `labels.template`
  tokenizer; an all-unknown title therefore reaches the normal process-name
  fallback.
- `${task}` comes from the actual task label and is empty for ordinary shells.
  Never fabricate a value from a neighbouring one. `${cwdFolder}`,
  `${shellCommand}`, `${shellPromptInput}`, and `${progress}` stay
  empty until the subsystem that really owns them exists; guessing them from the
  OSC title becomes a compatibility break once shell integration lands.
- Titles and templates are attacker-influenced (the process writes the OSC title,
  the user writes the template), so both resolved fields strip C0 controls and
  are bounded by `kMaximumTerminalTabTextLength`.

`terminal.integrated.tabs.allowAgentCliTitle` (default `true`) is why the
existing `Claude Code` contract survives the change: for a recognized Agent CLI
the title template is replaced by `${sequence}` exactly once, before expansion,
so a configured title can never be half-merged with the sequence title. The
recognition list is deliberately tiny and rejects any path-shaped title, which
is what keeps pwsh's directory title out. Widening it needs evidence that the CLI
in question really announces itself that way.

The defaults live in `TerminalTabPresentationSettings`. `CEditWnd` owns the
configuration service boundary and pushes a coherent snapshot through
`CTerminalTool` as plain data — `TerminalTabManagerDependencies` owns session
lifetime and must not gain a configuration dependency. Paint reads only the
already-projected settings; it never calls the configuration service.

## A client with no extent is not a size (2026-08-26, #266)

Reported symptom: minimize the window and restore it, and the integrated
terminal comes back blank.

Root cause: `WM_SIZE`/`SIZE_MINIMIZED` gives the frame `cx = cy = 0`, and that
zero extent cascades unchanged down `CEditWnd::OnSize2` ->
`CalculateWorkbenchLayout` -> `CWorkbenchPanelHost::LayoutTool` ->
`CTerminalTool::Layout` -> `CTerminalWnd::Layout` -> `NotifySize`. `NotifySize`
derived a grid from that client rectangle, the `std::clamp(..., 1, 65535)` floor
turned it into 1x1, and the resize sink published it to
`TerminalTabManager::ResizeTab`, which calls `TerminalModel::Resize`. That
resize does `row.cells.resize(columns)` over the retained rows, so **every row
was truncated to one column before the window was ever restored**. Restoring
then resized an already-destroyed model back to the real grid. The same path is
reached with no minimize at all: hiding the bottom Panel sets its extent to
zero (`WorkbenchLayout.cpp`'s `IsShown(request.bottomPane) ? ScaleDip(...) : 0`),
so `Ctrl+J` twice destroyed the session's text just as thoroughly.

Fix: `TerminalViewportGeometry::MeasureGrid` returns `std::optional` and answers
`nullopt` for a client with no extent, and `NotifySize` returns without
publishing anything in that case. This is VS Code's own behavior:
`TerminalInstance._evaluateColsAndRows()` returns null when the terminal element
reports a zero dimension, and the instance keeps its last known cols/rows.

Two details are load-bearing and must not be "simplified" away:

- `terminalSizeMeasured` distinguishes a real measurement from the `{1, 1}`
  placeholder a viewport starts with. Without it, the first real `NotifySize`
  after the fix could match the placeholder and publish nothing at all.
- `SetResizeSink` replays the retained size **only** when it was measured. A
  pane renderer is created and bound before its first `Layout()`, so an
  unconditional replay would resize an existing model to 1x1 during a group
  rebuild -- reintroducing the same truncation through a different door.

Verified 2026-08-26 (x64 Debug, throwaway `-PROF=` profiles, driven with
`PostMessage(WM_COMMAND, F_NEW_TERMINAL/F_TOGGLE_BOTTOM_PANEL)`). The metric is
non-background pixel count ("ink") in a `PrintWindow(PW_RENDERFULLCONTENT)`
capture of the `SakuraNativeTerminalWindow` client after `echo`ing a probe line:

| Gesture | Before | After |
|---|---|---|
| baseline | 6599 / 6613 | 6017 / 6031 |
| minimize + restore x1 / x2 / x3 | 396 / 300 / 240 | 6017 / 6017 / 6017 |
| Panel hide+show x1 / x2 (no minimize) | 1860 / 1764 | 6031 / 6017 |

Screen-versus-`PrintWindow` after three minimize cycles measured 0.000%, so the
restored text is really composited and not merely present in the model. Note
that the occlusion sampler needs the probe to take the foreground through
`AttachThreadInput` + `HWND_TOPMOST`; without it a foreground-locked window
above ours makes the comparison unavailable, not merely noisy.

`MeasureGrid` is pinned by
`TerminalRenderMapping.MeasuresNoGridForAClientWithoutExtent`. Keep the decision
in the pure geometry header so geometry tests do not require native HWND
fixtures. `CTerminalWnd` interaction contracts use native-window fixtures, as
demonstrated by `TerminalLinkTest.cpp`.

## A row shrink keeps the cursor's line (2026-10-23, #374)

Reported symptom: right after startup, an open Terminal showed no prompt. A
small resize of the Panel made it appear.

Root cause:

- The first session starts at the 120x30 fallback (`CTerminalTool::CurrentSize`)
  before the Panel has been measured.
- pwsh prints its prompt on row 0.
- The first real `NotifySize` (about 13 rows) reached `TerminalModel::Resize`.
  `Resize` used to shrink by moving rows off the **top** into scrollback,
  wherever the cursor was. So the prompt became history, and the cursor was
  clamped onto a different line.
- ConPTY does not reliably repaint after that shrink, so the screen stayed blank
  until a later resize made it reprint.
- Evidence: the scrollbar thumb in the report measured 13/30.

The rule is now xterm.js `Buffer.resize` (`src/common/buffer/Buffer.ts`, checked
at commit 991857a1b; VS Code consumes it as `@xterm/xterm`):

- Rows below the cursor are dropped from the bottom first.
- A top row leaves the screen only once the cursor is on the last row.
  - On the main screen it becomes history. It honors
    `terminal.integrated.scrollback` and is recorded in
    `TerminalScrollbackChange`.
  - On the alternate screen it is discarded.
- The cursor and the DECSC saved cursor move up by the number of rows that left
  the top, so both stay on their lines. xterm.js keeps `savedY` as an absolute
  line.
- While the alternate screen is active, the saved main screen shrinks by the
  same rule with its own cursor. Its top rows become main-screen history, because
  xterm.js `BufferSet.resize` resizes both buffers.
- Every resize, shrink or growth, resets the scroll region of both buffers to
  the full screen. Before #374 the saved main screen kept its old DECSTBM region
  through a resize under the alternate screen. After the TUI exited, a line feed
  on the last row then rotated a partial region and lost the line instead of
  scrolling it into history.
- Growth still only appends blank rows. That is xterm.js's Windows-PTY branch
  ("conpty reprints the screen"). Do not pull rows back out of history.

Not changed by #374:

- The session still starts at 120x30 before the Panel is measured.
- A column change truncated/padded cells with no reflow; #445 step 2 added
  reflow (see "Column reflow keeps history and screen apart"). For a Windows
  PTY, xterm.js enables reflow only for ConPTY builds 21376 and later.
- `ScrollUp` does not move the saved cursor the way xterm.js's absolute `savedY`
  does. This divergence predates #374.

Verified 2026-10-23 on x64 Debug with seven `TerminalModel` resize tests:

- Five `ResizeShrink*` tests failed before the shrink fix. The prompt case had 17
  history rows and an empty row 0, which is exactly the reported state.
- `ResizeUnderTheAlternateScreenResetsTheMainScreenScrollRegion` failed before
  the scroll-region reset. The line went nowhere: there was no history row.
- `ResizeShrinkWithTheCursorOnTheLastRowScrollsTopRowsIntoScrollback` passed both
  before and after. It is the regression guard for the unchanged case.

## Metadata-only live loop diagnostics (2026-08-28, #276)

`TerminalSession` owns the opt-in PTY trace because it is the only boundary that
can distinguish fresh backend reads, terminal-protocol writes, applied resizes,
and UI drains without guessing from paint activity. `TerminalTabManager` adds
bounded model/scrollback summaries, and `CTerminalWnd` adds the resulting
viewport projection. Preserve these invariants:

- Never write terminal bytes, launch arguments, titles, or working-directory
  text. Byte sequences are represented only by counts and SHA-256 digests.
- Keep normal-session overhead to scalar cumulative counters and a throttled
  activation-event probe. Hashing and file I/O are trace-only work.
- The JSONL writer stays off the PTY and UI threads, uses a bounded event queue,
  and retains only two 8 MiB generations per session. Shutdown owns and cancels
  a stalled synchronous writer; it must never detach.
- A live process is activated through
  `Local\SakuraEditorNext.TerminalTrace.<pid>`; the helper is
  `tools/enable-terminal-trace.ps1`. Startup tracing uses
  `SAKURA_TERMINAL_TRACE_DIR`.
- A 1000-line scrollback limit is an amplifier, not a root-cause conclusion. It
  enters continuous eviction earlier. Preserve session-age, first/last eviction,
  cumulative append/evict, limit, and viewport fields so a trace can prove which
  boundary is actually cycling.

## The terminal menu dispatches its own result (2026-11-07)

Reported symptom: with one terminal open, the header `...` menu (and a right
click on the Panel header) showed "New Terminal", "Split Terminal", and "Split
Terminal Down", but choosing any of them did nothing.

Root cause: `ShowContextMenu` is shared by the tool window and the hosted Panel
header. From the header its owner is the `SakuraBottomPanel` window, and the
menu used notify mode, so the chosen ID arrived as `WM_COMMAND` at
`CBottomPanelTool`, which does not know the terminal IDs and dropped them. Only
the tool window's own `WM_COMMAND` case dispatched them.

Rule: the menu uses `TPM_RETURNCMD | TPM_NONOTIFY` and runs the returned ID
through `ExecuteContextMenuCommand`, so the owner HWND only positions and owns
the popup and never decides whether a command runs. Do not reintroduce a
`WM_COMMAND` dispatch path for these IDs. Every other `TrackPopupMenu` call in
`sakura_core/` already returns its command (audited on the same day).

Verified 2026-11-07 on x64 Debug with a throwaway `-PROF=` profile. The probe
posted `WM_RBUTTONUP` to the Panel header, read the popup through
`MN_GETHMENU`, and selected the item with posted arrow/Enter keys. The metrics
were pwsh children of the editor and visible `SakuraNativeTerminalWindow` panes:

| Header-menu item | Before | After |
|---|---|---|
| Split Terminal Down (1 pane) | pwsh 1, panes 1 | pwsh 2, panes 2 |
| New Terminal | pwsh 1, panes 1 | pwsh 3, panes 1 (new group) |
| Split Terminal | pwsh 1, panes 1 | pwsh 4, panes 2 |

## Closing a pane keeps its own group (2026-11-07)

Reported during the same inspection: with T1 and T2 in separate groups, select
T1, split it (T3), then close the split. The panel switched to T2's group and
hid T1.

`DeleteTerminal` used to take `TerminalTabManager`'s successor, which follows
global creation order and can live in another group. It now follows VS Code's
`TerminalGroup` removal rule: when the removed terminal was active, activate
the one now at the same index in its group, or the last one when it was last.
Only when the group is emptied does selection move to the group that
`TerminalGroupLayout::RemoveTab` chose (same index, else the previous group); that group
has no per-group active-pane memory yet, so its first pane is selected. The
manager successor remains the fallback when neither applies.

Verified 2026-11-07: `TerminalTool.ClosingAFocusedSplitPaneKeepsItsOwnGroupActive`
failed before the change (active terminal 2 instead of 1) and passes after;
the 61 `TerminalTool`/`TerminalTabManager`/`TerminalPaneLayout`/
`TerminalShortcutPreset` tests pass. The same header-menu probe as above showed
T2 before and T1 after.

## Agent presence comes from the job, not from polling (2026-11-07, #402 Phase A)

The Projects view lists the AI agent CLIs running in this window's integrated
terminals, as child rows of the current Project. This is a fork extension:
VS Code has no such view. Phase A reports presence only, never Working/Idle.

**Evidence, in trust order:**

1. **Job membership.** `ITerminalBackend::ObserveJobProcesses` lists the
   job's live processes, bounded to `kMaximumObservedJobProcesses` (64). Each
   process is re-checked with `IsProcessInJob`, so a reused PID cannot pass.
   - A tab's agent is the earliest-created agent process, so Claude Code
     running `codex` as a tool is still Claude Code.
   - Image names are exact and case-insensitive: `claude.exe`, `codex.exe`,
     `devin.exe`, `opencode.exe`. OpenCode 1.19.5's npm package ships the
     native `bin/opencode.exe` (verified 2026-11-07); its title (`OpenCode`,
     `OC | <session>`) is not needed.
2. **The OSC title**, only when no agent process is observed. It covers
   node-hosted CLIs, which run as `node.exe` and therefore have no telling
   image name.
   - VS Code's own patterns (`TerminalAgentKindFromTitle`).
   - Pi's own title, checked first: Pi 1.3.0 writes `π - <folder>` or
     `π - <session> - <folder>` through OSC 0, with `π` as U+03C0
     (verified from its installed source). This is a fork extension on top of
     a fork extension. `TerminalAgentKindFromTitle` stays exactly VS Code's
     list because it is also the tab label's `allowAgentCliTitle` allow-list,
     so a Pi tab keeps VS Code's label while its Projects row says Pi.

Devin and Codex emit no OSC title, which is why title-only detection could not
see them.

**No timers, no polling (#400).**

- ConPTY associates an IO completion port with the job, but only when the
  session has a job-process listener, which means interactive terminals only.
  Task runs start no extra thread.
- The one notification worker per session blocks in
  `GetQueuedCompletionStatus(INFINITE)`. It filters on its own thread:
  - a process start passes only for an agent image name;
  - an exit passes only for a PID the UI last observed as an agent.
- A build that starts thousands of `cl.exe` processes therefore never wakes
  the UI thread. Wakes coalesce per tab (`jobWakePending`).

**Job notifications are hints.** Windows does not guarantee their delivery, so
an event never decides presence by itself. The UI thread re-observes the job:

- on a hint;
- on a session state change;
- on a workspace switch;
- on an explicit Projects refresh (`AgentPresence(true)`).

A closed tab is dropped from the tracker without touching any process. An
explicit refresh does not call the sink, so the page's own refresh cannot loop
back into it. Each re-observation is bounded by the tab count.

**Ownership and identity.**

- `CTerminalTool` owns the window-local `TerminalAgentPresenceTracker`.
  `CEditWnd` composes it into `ProjectsPageOptions`.
- A row's identity is `terminal-instance:<TerminalInstanceId>`, never a PID or a
  title. The tab ID only routes a double-click back to `SelectTerminal`, after
  `ActivateBuiltinWorkbenchView(Terminal)` reveals the Panel.
- Session restore (#448) is the one consumer of PIDs.
  `CTerminalTool::AgentProcesses(tabId)` returns the job-verified processes of
  the tab's resolved agent kind, oldest first (unknown creation time last), so
  the workbench can find the live session record that agent writes. A
  title-only agent has none. See
  [`../workbench/CLAUDE.md`](../workbench/CLAUDE.md), "Agent session restore".
- The tracker is window-owned on purpose. #402's checklist names a
  runtime-owned registry, but in Phase A nothing outside this window reads it.
  The shared registry belongs to Phase C, which aggregates other windows'
  agents. Phase B, structured Working / Needs You state from hooks, does not
  need it either. A detached workspace's terminals are not this window's
  current project's agents.

**The row shows the name; the session title is hover text (2026-11-07).**

- The Projects row is the product name alone, like Herdr's default agent row
  (state dot and agent name; its `terminal_title_stripped` is opt-in). The
  row used to append the resolved tab label. That label is `${process}`, so
  Devin's row read `Devin  pwsh`. It was also never refreshed, because a title
  change that kept the kind changed no presence, so a Claude row kept the title
  captured when `claude.exe` started.
- `TerminalAgentSessionTitle` turns the raw OSC title into the hover text:
  - it removes C0 controls and DEL, as the tab label does;
  - it strips leading status glyphs and blanks: `*`, `·`, `•`, `∙`, Geometric
    Shapes, Misc Symbols/Dingbats, and Braille. Claude Code animates
    U+25D0..U+25D3 while working and shows U+2733 when idle, so spinner frames
    never change the result. Pi's `π` is a letter and is kept;
  - it answers empty for an empty, path-shaped, or over-256-character title.
    A shell's directory title is therefore never hover text.
- `ApplyTitle` reports `true` when the presence changed, or when the session
  title of a tab that has a presence changed. A title change on a tab with no
  agent reports nothing, so ordinary shell prompts never wake the Projects
  page. The model hides the tooltip when the title only repeats the name, as
  Claude's idle `✳ Claude Code` does.
- The session title is the terminal's title with decoration removed; it does
  not prove which process wrote it. While a job-detected agent is present, a
  non-path title set by something else in that terminal becomes its hover text.

**Known limits.**

- An agent started through a wrapper that is not one of these images, for
  example `npx`, appears only once it announces itself through the title.
- A title-only agent (npm Claude Code, Gemini, Copilot, Pi) stays listed until
  the title changes, normally at the shell's next prompt. A Pi rebranded
  through `piConfigName` writes its own name instead of `π` and is not
  recognized.
- More than 64 job processes reports `truncated`. The observed prefix still
  decides presence.

## A resumed session runs in the shell still at its first prompt (2026-11-14, #415 Phase 1)

Reported: opening a Project with recorded agent sessions left one unused
default pwsh beside the restored terminals. Resuming from a Sessions row did
the same.

Root cause: the default terminal starts while the initial layout runs (or right
after an in-place switch commits). The #406 restore runs later, after
asynchronous discovery, and `AddTerminalWithInput` always opened a new terminal.

**Rule (owner decision, 2026-11-14).** `CTerminalTool::RunInFirstPromptTerminalOrAdd`
queues the resume command into a terminal that is still at its first prompt.
Only when no terminal qualifies does it open a new one.
`CEditWnd::ResumeAgentSessionInTerminal` uses it, so both the restore on open
and a Sessions-row resume take this path.

A terminal qualifies when all of these hold:

- `IsTerminalAtFirstPrompt` (pure, `TerminalTabManager.h`):
  - its session is `Running`;
  - it has accepted no interactive input since it started;
  - its start directory equals the session's folder. The comparison is
    case-insensitive and ignores trailing separators, and an empty directory
    never matches.
- It hosts no agent. Job membership is re-observed first, bounded by the tab
  count, as `AgentPresence(true)` does.

The active terminal is tried first, then list order. A terminal that refuses
the input is skipped. Restoring several sessions therefore puts the first one in
the default shell and opens new terminals for the rest.

For the Phase 3 batch restore this rule narrows to the first session leaf
only. `CEditWnd::InstallAgentSessionRestorePlan` sets `reuseFirstPrompt` on
the first session leaf alone, and `RestoreTerminalGroupLayout` consumes at
most one first-prompt shell however many leaves carry the flag; every other
leaf gets a new terminal. The reused shell
leaves its own group and takes the leaf's place in the restored tree —
`TerminalGroupLayout::RemoveTab` erases an emptied group, so no stray
single-pane group is left behind. A pane tmux created (open decision 2) is
recorded like any other leaf and restored as a plain shell unless the pane
hosted a resumable session of its own.

"Untouched" is decided from input, never from screen content. A profile banner
or a prompt theme changes what the first screen shows; whether anything was
ever sent to the shell does not change.

- `TerminalInstance` owns the fact (`interactiveInputAccepted`). Every
  interactive write reaches it through `TerminalInstance::QueueInput`: keys and
  paste from `CTerminalWnd`, `sendText`-style input, and tmux `send-keys`.
- Replies the terminal sends by itself are queued as
  `TerminalInputSource::Protocol` and do not count. Examples are a cursor
  position report and device attributes.
- **Focus reports are Protocol too.** ConPTY's first output is
  `ESC[?9001h ESC[?1004h` (measured 2026-11-14 with `SAKURA_TERMINAL_TRACE_DIR`:
  the 16-byte first read hashes to exactly that pair). Focus reporting is
  therefore on in every real terminal, and each focus change sends `ESC[I` /
  `ESC[O`. On the Interactive path, a click on a Sessions row, which blurs the
  terminal, would mark the shell touched, and a new terminal would open anyway.
  ConPTY consumes these reports itself and never forwards them to the prompt.
  `CTerminalWnd::SetReportSink` sends them as Protocol, and `CTerminalTool`
  wires it to `TerminalTabManager::QueueInput(..., Protocol)`.
  - A report goes into the renderer's pending buffer in two cases: while keys
    are backpressured (it queues behind them, keeping the byte order), and
    when the report sink itself answers QueueFull. The buffer is flushed as
    Interactive, so such a report marks the shell touched. The only effect is
    a new terminal instead of reuse, which is the conservative answer.
  - Mouse reports stay Interactive. ConPTY does not enable mouse modes; an
    application that does is being used.
- A restart creates a new instance, so a restarted shell is at its first prompt
  again.

This is a fork-side rule for a fork-only feature. The Sessions view and agent
restore have no VS Code counterpart. VS Code's nearest concepts are
`createTerminal` plus `sendText` (always a new terminal) and persistent-session
revive. Neither reuses a shell.

Not covered, deliberately:

- A Project with nothing to restore still opens its default shell, as VS Code
  does. Hiding the Panel instead (`terminal.integrated.hideOnStartup`) is not
  part of #415.
- The shell's *current* directory is not tracked. A shell started in the
  Project folder qualifies by its start directory alone. Since it has received
  no input, it cannot have changed directory.
- A program that changes directory or runs without interactive input (a pwsh
  profile script, a tmux-created pane with a command) is not detected. The
  agent check covers the case that matters, a pane that already runs an agent.

Verified 2026-11-14 on x64 Debug with six `TerminalTool` tests:
`FirstPromptRequiresARunningUntouchedTerminalInTheSameFolder`,
`ProtocolRepliesDoNotCountAsInteractiveInput`,
`ResumeInputRunsInTheUntouchedDefaultShellInsteadOfANewTerminal`,
`ResumeInputOpensANewTerminalWhenNoShellIsAtItsFirstPrompt`,
`FocusReportsTakeTheReportSinkAndQueueBehindBackpressuredInput` and
`AFocusedDefaultShellIsStillAtItsFirstPrompt`.

- The terminal, session-restore and Projects suites pass: 240 tests.
- Fail-before: with the report sink sent as Interactive,
  `AFocusedDefaultShellIsStillAtItsFirstPrompt` fails because a second
  terminal opens.
- Not verified end to end: a real Project restore. It needs a recorded agent
  session and a resumable agent CLI.

## Wheel on a buffer without scrollback (#445 step 1)

`WM_MOUSEWHEEL` routing in `CTerminalWnd` has exactly three branches, in this
order: while a mouse tracking mode is on the wheel is a `SendMouse` report;
otherwise, when the buffer has no scrollback (the alternate screen, or the
main screen whose scrollback limit is 0) the wheel is sent to the application
as cursor keys; otherwise it scrolls the host viewport.

- **One key per message.** Once the accumulated row amount crosses a whole
  row, one `VK_UP` / `VK_DOWN` is emitted - never repeated keys for a
  multi-notch delta (xterm.js `MouseService._handlePassiveWheel`). Direction
  follows the delta sign: positive (wheel up) sends up.
- **Delta to rows.** `ticks = delta / WHEEL_DELTA`, and `linesPerNotch` is
  `SPI_GETWHEELSCROLLLINES`. `pixels = ticks * linesPerNotch * (100/3)`
  (Chromium's kScrollbarPixelsPerLine; 0 lines per notch yields 0).
  `amount = pixels * sensitivity / cssRowHeight`, where
  `cssRowHeight = rowHeightPx * 96 / paneDpi` (`rowHeightPx` is the physical
  cell height) and `sensitivity` is `scrollSensitivity` (1), or
  `fastScrollSensitivity * scrollSensitivity` (5) while Alt or Ctrl is held.
  `|pixels| < 50` scales `amount` by 0.3 (likely-trackpad damping). The signed
  fraction accumulates in `accumulator.partial`; whole rows are taken by
  truncation toward zero.
- **DECCKM applies.** The key goes through
  `SakuraTerminalInputAdapter::EncodeKey`, which wraps the vendored Windows
  Terminal `TerminalInput`, so application cursor mode produces `SS3`
  (`ESC O A`/`B`) and normal mode produces `CSI A`/`B`.
- **Shift only zeroes the conversion.** The Shift check lives inside
  `TerminalConsumeWheel` (`input.shift` returns 0), so it applies only on the
  no-scrollback path. A tracking-mode wheel still reaches `SendMouse`, and a
  scrollback wheel still reaches `ScrollLines`, whether or not Shift is held.
- **The row height is a CSS-pixel quantity.** Chromium scales the native
  delta by the device scale factor and `WheelEvent` divides it back by
  `devicePixelRatio` (`blink_event_util.cc` L557-570, `wheel_event.cc`
  `delta_y_ / dpr` @ chromium `f0ea2262`), so the DOM `deltaY` xterm.js sees
  does not shrink with the display scale. `TerminalConsumeWheel` therefore
  divides by `cellHeight * 96 / paneDpi` - never by the physical cell height
  (xterm.js `MouseService.ts` L467-471 @ `da9919caf`). Do not "simplify" this
  back to physical pixels: at 150% a precision touchpad would need 1.5x the
  travel per key.
- **Page mode** (`SPI_GETWHEELSCROLLLINES == WHEEL_PAGESCROLL`) converts
  ticks * sensitivity * viewport rows without accumulating, and any non-zero
  page amount still emits a key with the delta's sign - xterm.js early-returns
  only on exactly zero.
- **The accumulator** (`TerminalWheelAccumulator` in
  `terminal/window/TerminalWheelInput.h`) is pane-owned, like xterm.js's
  `_wheelPartialScroll` per terminal instance. `CTerminalWnd::SetModel` resets
  it: a model rebind must not carry another terminal's remainder.
- **DECSET 1007 is ignored.** `SakuraTerminalInputAdapter::SetMode` has an
  explicit `case 1007: break;`. xterm.js registers no 1007 handler, and the
  vendored `Mode::AlternateScroll` is unreachable because `EncodeMouse` only
  runs while tracking is on, where `HandleMouse` returns a report before
  reaching `ShouldSendAlternateScroll` (vendored `mouseInput.cpp` L383-494).
- **VS Code reference:**
  `src/vs/workbench/contrib/terminal/browser/xterm/xtermTerminal.ts`
  passes `fastScrollSensitivity` and `mouseWheelScrollSensitivity` into the
  xterm.js options (L275-276 and L611-612); their defaults, 5 and 1, are
  declared in
  `src/vs/workbench/contrib/terminal/common/terminalConfiguration.ts`
  L252-261 - both at microsoft/vscode `b0c938524`. xterm.js alternate scroll
  itself lives in `src/browser/services/MouseService.ts` @ `da9919caf`.
- **Out of scope here:** the report-path magnitude (F3 - each sub-notch
  `WM_MOUSEWHEEL` still produces a full wheel report when tracking is on), the
  host-scroll distance (still 3 rows per message, unscaled), and the VS Code
  sensitivity settings: Sakura reads neither
  `terminal.integrated.mouseWheelScrollSensitivity` nor
  `terminal.integrated.fastScrollSensitivity`, so both stay at their
  defaults.

Verified 2026-11-27 on x64 Debug:

- 23 `TerminalWheel*` tests pass; the `*Terminal*` filter passes 630/632 with
  the two pre-existing skips.
- Fail-before: 7 of the first 10 routing tests failed on unchanged code (the
  other 3 are guards). The three tests added in review (192-DPI
  accumulation, model-rebind reset, page-mode sign) failed before their
  fixes. Removing `ScrollLines` fails the host-scroll guard (it expects
  `liveTop - 3` and gets `liveTop`).
- Live, on a throwaway `-PROF=` instance of the first implementation (before
  the review fixes), posting three `WM_MOUSEWHEEL` messages per step: less
  moved from LINE-001..010 to LINE-004..013, vim's cursor moved from `1,1`
  to `4,1` with the view still at `Top`, and the main screen scrolled into
  scrollback and back to the same view.

## Column reflow keeps history and screen apart (#445 step 2)

On a column change `TerminalModel::Resize` now reflows.
`terminal/model/TerminalReflow.{h,cpp}` holds the layout engine; the
model drives it and owns the `wrapped` lifecycle.

Why a separate reflow per buffer: the inbox ConPTY repaints the whole
screen after every resize (`ConPtyTerminalBackend.cpp` creates the PTY
with flag 0, not the bundled conpty.dll). xterm.js reflows ONE buffer
[history + screen] and lets a widen pull history rows back on screen
(`Buffer.ts` `_reflowLargerAdjustViewport`, `ybase--`). Here the repaint
then overwrites those rows, deleting history. Two replays through the
real parser + model verify the split, each counted with a strict marker
counter (each marker intact only when it exists exactly once, every
extra copy counted separately). A synthetic ConPTY repaint of 60 marker
lines over 3 narrow/widen cycles keeps all 60 markers intact with no
damaged, gone, glued, or extra copies. A real inbox-ConPTY capture
(cmd.exe, 60 long echoed lines and a partly typed command, resized
120 -> 40 -> 120 columns, repainting the screen each time) also keeps
all 60 markers intact exactly once; the only unattributed lines are the
two `CDEF...END` marker-tail fragments ConPTY itself re-emitted at the
top of each repaint. The real-capture replay was a one-off check: the
captured bytes contain local paths, so neither they nor the replay test
are in the suite.

Rules:

- **Two independent reflows.** History reflows alone, the screen reflows
  alone; a logical line is a run of rows joined by `wrapped`. History rows
  NEVER move back to the screen, also not on widening - the "growth
  appends blank rows" rule of #374 still holds. If the newest history
  line continues on screen row 0, its last output row stays `wrapped`
  even when shorter than the width. On screen, that one line then stays
  split at the old wrap point after a widen. Seen on a real window:
  after a later narrow had moved its screen part into history, the next
  widen showed it as one line again. After the screen reflow the #374
  height rule applies (drop below the cursor first, then top rows to
  history, blank pad at the bottom). Rows+columns changes take the same
  path; rows-only changes keep #374 behaviour. Cells move with their
  attributes; a width-2 grapheme is never split (a non-fitting wide cell
  starts the next row, the gap stays unwritten, and at 1 column the cell
  terminates as `Print` clamps it). A one-row line that still fits keeps
  cells and attributes exactly; new padding has default attributes. The
  retained suffix is the same as trimming after the full reflow. Enforce
  the limit as history rows are emitted and screen rows spill into history.
  `outputRowCount` and `screenStart` include evicted rows, so `globalShift`
  clips the discarded prefix exactly once when mapping positions.
- **`wrapped` lifecycle.** The autowrap path in `Print` sets it, and a
  reflow sets it on every output row it splits a logical line over
  (leader-side polarity: our `wrapped` on row N is xterm's `isWrapped` on
  row N+1). Explicit LF/VT/FF clears the flag of the row being left
  (`InputHandler.ts` `lineFeed` @ `da9919caf` clears the moved-into row);
  EL 0 at column 0 and EL 2 clear the previous row's flag (EL 1 does
  nothing); ED clears leaders over the erased range including the last
  row, per xterm.js `eraseInDisplay`/`_resetBufferLine`. Fork rule beyond
  xterm.js (R2(d)):
  an operation that changes which row follows row P clears P's flag - IL,
  DL, RI at the region top, CSI T / CSI S / partial-region scrolls, and a
  resize that drops rows. Exempt: the autowrap path and the full-screen
  scroll into history (adjacency does not change).
- **Join rule (R5).** The model owns one rule for rows with
  `wrapped == true`: a wrapped row contributes cells up to its last
  written cell; a written space counts, unwritten/erased cells after it
  do not, a wide cell includes its continuation. Reflow applies it per
  row: every row of a logical line except the last contributes up to its
  written end, while the last contributes up to its content end - except
  that the last history row of a line continuing onto screen row 0 is
  wrapped too, so it contributes up to its written end as well.
  Selection copy, `capture-pane -J`, and link detection share it. Copy
  keeps written spaces at a wrap point now ("hello " + "world" used to
  copy as "helloworld"). Rows with `wrapped == false` behave as before
  in every consumer.
- **Positions follow text (R3).** The cursor, the DECSC saved cursor,
  and the saved main cursor + saved DECSC while the alternate screen is
  shown all map by the cell offset inside their logical line. A column
  inside a row's unwritten tail counts no stream cells: it maps to the
  boundary at the end of that row's stream piece, never into a later
  row's text. A half-open boundary (a selection end may sit at
  column == columns) maps to a boundary after the same cell; a cell
  position past the content keeps its distance past the content on the
  line's last output row, clamped to columns - 1; a position whose row
  moves into history clamps
  as #374 does. The cursor line is reflowed so its text survives
  without relying on ConPTY repainting it - a divergence: VS Code sets
  `reflowCursorLine` only for the bundled conpty.dll
  (`terminalInstance.ts` L925, `windowsUseConptyDll` defaults true @
  `b0c938524`), so upstream on the inbox ConPTY keeps the cursor's row
  out of the reflow.
  An unchanged grid is a no-op, as in xterm.js `CoreBrowserTerminal.resize`
  at `da9919caf`. It must preserve deferred autowrap and scroll margins.
  On an actual resize the cursor still clamps to the last column.
  A printable overwrite or grapheme expansion that covers a wide
  character's lead clears its displaced continuation just beyond the
  write. Leaving that cell marked as a continuation loses a column on
  the next copy or reflow.
- **Alternate screen and limit 0.** The alternate screen is not reflowed
  (the pre-existing truncate/pad + #374 rule, matching `BufferSet.ts`
  L47 creating the alternate buffer as `new Buffer(false, ...)` -
  `Buffer.ts` L315-321 gates the reflow on that constructor flag). While
  it is shown, history and the saved
  main screen still reflow apart. With limit 0 there is no history; the
  screen is still reflowed (xterm.js gates on the buffer flag set at
  construction, not the count - `Buffer.ts` L315-321) and rows that
  leave the top are discarded.
- **Pane (R6).** `TerminalScrollbackChange` is an ordered step list:
  scrollback-count deltas accumulate into counts steps and each column
  reflow pushes a `TerminalReflowLayout` step mapping each retained
  pre-reflow row to its new row + column for a given cell offset.
  `CTerminalWnd` applies every step in order: a counts step moves the
  anchor by its appended rows and shifts the selection by its evicted
  rows; a reflow step renumbers the scrolled top row and the selection
  origin/anchor/active through the layout (the same text stays at the
  top, the same cells stay selected; a fully evicted selection clears),
  keeps a live-bottom pane at offset 0, cancels the link gesture, and
  repaints fully. Each step owns its target width. Its retained range
  starts after any front evictions (including screen rows lost with
  history disabled) and ends before new padding. Selection endpoints
  outside the range clamp to the corresponding edge.
  Height-only shrinks clip to the rows that survived. A screen trim
  can leave history unchanged, so pane consumers apply all steps even
  when `Changed()` reports no scrollback change. Capture ordinals and
  the viewport anchor remain independent of this clipping.
  A buffer switch, reset or alternate-screen resize
  changes `TerminalModel::SelectionGeneration()`. The pane checks that
  generation even when a round trip between publications leaves the
  active buffer and history counts unchanged. The alternate screen's
  reflow map still remaps the saved main viewport offset.
  xterm.js clears selection on buffer activation and row count changes
  (`SelectionService.ts` at `da9919caf`). On the main screen Sakura
  keeps the surviving selection because its history and screen maps
  track those cells, including text in a scrolled viewport (#445).
- **Capture coordinates (R7).** The index no longer derives history
  ordinals from who consumed `TerminalScrollbackChange`. The model owns
  monotonic `HistoryAppendedTotal()` / `HistoryEvictedTotal()`;
  retained scrollback row i is ordinal `HistoryEvictedTotal() + i + 1`.
  A column reflow retires every old ordinal (evicted becomes the old
  appended total, appended becomes evicted + retained rows), so both
  counters stay monotonic across renumbering.
  `TerminalInstance::Resize` leaves the resize's change for the pane and
  the drain, and queues a slim `TerminalPendingResizeRecord` (revision,
  the two history totals, the layout generation) for the next
  `DrainOutput`, so the index records rows pushed into history even
  though `CTerminalTool`/`TerminalTabManager` consume the change too.
  The pending list is bounded at 8; past the cap the oldest record is
  dropped and the oldest retained record marks `droppedPriorRecords`,
  which the index answers with a resync.
  `LayoutGeneration()` bumps on a column reflow - the one change that
  renumbers retained rows - and `RecordCaptureChange` answers it with a
  `TerminalCaptureIndex::ResetScreen` screen-epoch restart, so every
  cursor from an older layout is rejected with resync, including a
  capture made between the resize and the next drain. Rows-only shrinks,
  limit changes and ED 3 keep the same ordinal space (appends get fresh
  ordinals, evictions advance the base), which is also why
  `TerminalTabManager::SetScrollbackLimit` consuming the change no longer
  desynchronizes the index.

Not covered: double-click word selection still does not cross wrapped
rows, and VS Code's runtime behaviour under a real resize was not
observed (all upstream claims are from source reads).

Verified 2026-11-28 on x64 Debug:

- The change adds 59 tests across `TerminalReflow` (43),
  `TerminalReflowCapture` (3), `TerminalReflowPane` (8) and
  `TerminalTool` (5). The full `*Terminal*:Tmux*:*Capture*` filter
  passes 729/731; the only skips are two pre-existing unrelated ones.
- Mutation proofs: reflowing history and the screen as one buffer makes
  the strict replay counter report damage (intact=0, damaged=12,
  gone=48, extra=12); making the pane's reflow anchor read the new row
  count moves the scrolled top row (temporary mutation, restored); and
  targeted mutations showed three otherwise-weak checks are real
  behavioural probes (capture join written-end, pane selection remap,
  reflow dropping a history row).
- The reflow is linear in retained cells with no resize coalescing.
  Measured one `Resize` with 100000 history rows: 120 -> 80 columns took
  10098 ms on x64 Debug and 2123 ms on x64 Release; 80 -> 120 took
  8535 ms Debug / 2105 ms Release.
- Live, on a throwaway `-PROF=` instance (posted window messages,
  `PrintWindow` captures): narrowing the pane to 111 columns and widening
  it past its start width lost and duplicated nothing in 20 numbered
  150-column lines (the boundary line stayed split, as above); the
  scrolled top row stayed on the same line across a narrow and a widen;
  in 10 alternating resizes while scrolled, every difference between a
  screen capture and `PrintWindow` matched the noise floor (a 4-px strip
  at the left edge); and less, vim and main-screen wheel scrolling still
  worked.
