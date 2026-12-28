# Integrated Terminal contracts

[Terminal ownership](../../sakura_core/terminal/CLAUDE.md) ·
[Native window](../../sakura_core/terminal/window/CLAUDE.md) ·
[Linux PTYs](remote.md#linux-pty-lifetime)

## Session shutdown and task tabs

`WaitForExit` reports `Exited` only after the root process and Job descendants
exit. Retain the root exit code across pipe EOF. Report timeout and backend
failure separately. `BeginClose` fences a concurrent start. A callback waiting
on its own worker receives `InProgress`. The preallocated retirement slot
keeps the implementation alive through the last join, including when the
lifecycle thread cannot start. A reporting deadline never releases live work.

A task may emit its entire output before `Start` returns. Install its raw
observer before starting the reader so problem matching sees every byte.
The worker drains the model while unbound. Acquiring the UI lease crosses
a mutex barrier. Unbind renderers before handing ownership back. On attach
or a partial drain, reannounce pending output even after completion clears
callbacks. Check early exit, workspace detach and final frame retention
with and without `presentation.close`.

## Harness Bridge and tmux

[TerminalTargetTypes.h](../../sakura_core/terminal/contract/TerminalTargetTypes.h)
owns the strong IDs, target coordinates and pane orientation shared with the
runtime. Keep the tmux parser independent of terminal models and sessions.
The [standalone compile check](editor-review.md#再検証) exercises this boundary.

The [Harness design](../issue277-terminal-harness-detailed-design.md) separates
structured messages and runs from the Sakura tmux command subset. Strip the
capability variables from task environments and prepend the shim directory
only to an interactive child's PATH. Preserve process argv. Only the shell
launch policy serializes shell arguments. Automatic PowerShell discovery
cannot execute a PATH candidate just to find missing version metadata.

- Resolve an implicit target from the authenticated caller's pane. A bare
  `window.pane` belongs to its session. Stable `%N` and `@N` reach other
  sessions. Detached creation (`-d`) preserves selection where one exists.
- Publish `TopologyChanged` outside the lock once the new instance exists.
  Publish again on rollback if the revision advanced. A reader could have
  observed the intermediate snapshot.
- Coalesce panel wakes, reconcile from the current snapshot and remove
  obsolete tabs without closing twice. Follow an attached selection without
  stealing focus from the editor. Closing a tab closes only its pane.
- Check stable IDs across split, move and close using
  `TerminalTool.TmuxPaneIdentitySurvivesUnsplitAndWindowClose`.
  Native pane HWNDs can change on every topology edit.

## Workspace switching and session restore

A workspace switch reattaches live instances by runtime coordinates.
Restoring a saved Project creates fresh shells because Sakura cannot revive
the old processes. Restore groups containing resumable agents, omit failed
leaves and roll back a rejected group including any reused shell. Validate
each tab once, with positive split weights and depth-first leaf order.

For Projects, verify Job membership even after a process notification.
Coalesce hints per tab. Recheck on session or workspace change and explicit
refresh. A title can suggest presence but cannot supply a PID for restore.
Use `TerminalInstanceId` for row identity. Never infer activity from a title.

Reuse at most one running shell for the first resumable leaf. Require a
matching nonempty start directory, no agent and no accepted interactive
input. A focus report or device reply is protocol traffic. Paste, keystrokes
and tmux `send-keys` count even if the screen looks like a fresh prompt.

## Group edits and menus

Apply layout edits on a copy, rebuild once and restore the previous selection
and tree on failure. Suppress parent focus handling during native child
teardown. Closing the active pane selects its successor at the same index
or the last sibling, then the next surviving group if the group is empty.

| Operation | Behavior to preserve |
| --- | --- |
| Unsplit / break | Unsplit appends a group and leaves the source group active. The tmux break action also selects the moved pane. |
| Join / swap | Join uses the first solitary candidate or a new group. Missing candidates yield `NotApplicable` details because there is no notification service. Swap keeps sizes with positions. |
| List drag | Move one leaf within a group, a whole group across groups, or the group to the end over empty space. |
| Pane edge drop | Move the leaf immediately beside the target as indicated by the overlay. Nested splits and a 500 ms pane grab are fork additions. Send a matching release to a mouse-reporting app before grabbing. |

Resolve all displayed labels through `TerminalTabPresentation`. Collapse
conditional separators for empty values. Never derive shell integration
fields from OSC titles. Count groups for `singleGroup`. The compact header
keeps split-pane identity visible under `singleTerminalOrNarrow`. Hidden
actions have no hit rectangle. Dispatch the ID returned by
`TPM_RETURNCMD | TPM_NONOTIFY` because the hosting Panel can own the popup.

## Keyboard and IME

A pane or its child HWND receives direct keybindings before the legacy
accelerators. The tab list has different focus semantics. Test a space,
Ctrl+Shift+V and a Ctrl+K chord. Ctrl+B and Ctrl+J currently reach the shell
without a matching preset. Broader parity requires a skip-shell policy.

`sakura.terminal.shortcutPreset` is a fork feature. Keep descriptor, tool
and fallback defaults at `screen`. Swallow unbound suffixes. Deliver a
doubled prefix through the ordinary encoder. Commit the complete UTF-16
`GCS_RESULTSTR` once, with `WM_IME_CHAR` fallback. On rebind discard partial
surrogates, composition and backpressured bytes from the old session.

## Clipboard, links and mouse

- Host paste normalizes newlines to CR and escapes ESC as U+241B during
  bracketed paste. tmux `PasteText` preserves raw bytes. Image-path paste
  is a fork helper. Retain the newest 32 PNGs.
- OSC 52 reads would expose the clipboard to any printed escape sequence.
  Ignore queries and writes over 1 MiB decoded. Deliver the latest write
  on the UI thread.
- Accept double-click messages as presses. Drag selections include both
  endpoints and whole graphemes. Word selection is already half-open.
  Ctrl+C clears after copying, so a second press reaches the shell.
- Limit link detection to 8192 cells and UTF-16 units per logical line.
  Reject incomplete URLs. Require release over the original target and
  cancel on output, resize, scroll, rebind or focus loss. A consumed press
  still owns its release. See `TerminalLinkTest.cpp`.
- Wheel events go to mouse tracking first. Without scrollback, send one
  cursor key per message crossing the row threshold, respecting application
  cursor mode. Otherwise scroll the host viewport.

## Paint and resize

Use the larger realized regular or bold font height. The native grid has
5 DIP on each side because there is no command decoration gutter. Clamp
pointer coordinates to the grid. Keep the scrollbar at the client edge.
Clip damage and the final blit, leaving the DirectWrite origin stable.

Consume a tab's pending wake before draining, so arriving data can post the
next wake. Avoid a frame timer. A single row can paint without a parent
layout. Check `TerminalSurfaceAdapter.StreamingRowsPublishNativePixelsWithoutAnotherParentLayout`.
Trace counts and hashes cannot establish visible presentation. Opt-in
tracing via `tools/enable-terminal-trace.ps1` excludes bytes, titles,
arguments and working directories. Keep its writer bounded and cancellable.

A newly bound renderer can start with a placeholder 1×1. Replay only a
measured size. On minimize or hidden Panel retain the last grid. A repeated
size preserves deferred autowrap and margins. Real resizes reset scroll
regions on both buffers. Shrink below the cursor first, then move top rows
to history on the main screen or discard them on the alternate screen.
Move saved cursors too. Grow by appending blank rows.

## Scrollback and column reflow

`terminal.integrated.scrollback` defaults to 1000. The fork caps it at
100000 because a full-width row can have a color run per cell. Reductions
evict the oldest rows without restarting the PTY. Read logical cells and
attributes even beyond the stored glyph prefix.

Inbox ConPTY can repaint the whole screen after a resize. Pulling history
onto that screen would lose rows. Reflow history and main screen separately,
including the cursor line and saved main buffer. Keep the alternate screen
on truncate/pad. With zero history the main screen still reflows.

- A leader's `wrapped` flag joins it to the next row. Clear it on broken
  adjacency. Preserve written spaces at wrap points and trim unwritten
  tails consistently in selection, links and `capture-pane -J`.
- Preserve wide continuations, attributes and cursor offsets. Apply
  `TerminalScrollbackChange` steps in order, mapping selection boundaries
  and the scrolled top row through each resize. Clear fully evicted
  selections and keep live-bottom offset zero.
- Exercise `TerminalReflow*` across narrow/widen cycles. Check numbered
  markers exactly once, the scrolled anchor, selection and prompt after
  repaint. Repeat after hiding the Panel and entering the alternate screen.
