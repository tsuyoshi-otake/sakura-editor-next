# Files Explorer

[Explorer ownership and rules](../../../sakura_core/workbench/explorer/CLAUDE.md)

## Context Menu

`BuildExplorerContextMenuRows` and `BuildRemoteExplorerContextMenuRows` emit
command IDs only. Sort `navigation` first, then other groups lexically with
one separator between non-empty groups. Use the [command registry](../../../sakura_core/workbench/commands/CLAUDE.md)
for titles and key hints. Add actions to the model only with a real executor.
A second selection argument cannot be handled by the single-select TreeView.

## File operations

The native label edit lacks inline validation, so invalid input ends the edit
unchanged. Failures use a modal dialog until the notification service can
carry them. There is no writer for `explorer.confirmDelete`. Ask every time,
and describe permanent removal as irreversible.

For Linux, callbacks supply supported actions. The server checks permissions.
An edit records its exact target before opening the provisional row. Delay
directory replies until the row is removed. Cancellation sends no request.
After a modal step, reconcile pending pages before validating the target.
Reject busy or open resources. A version check cannot exclude an external
race, so rename requires confirmation too. Only regular single-link files
and empty directories are eligible for removal.

## Workspace and native rows

- VS Code displays explicit roots for saved workspaces. For compatibility
  with #452 a saved single-folder workspace keeps the same header as an
  ordinary folder. Multiple roots expand the first five and newly added
  folders. Relative labels use the longest matching root and its display
  name. Match retained nodes by path across reorder and clear selection
  when its root disappears.
- The Files pane lacks a workspace collapse memento. Suppress the tree,
  overlay and welcome content together while collapsed. A missing remote
  repository provider cannot be replaced with a local clone action.
- A masked image list needs a monochrome all-ones mask for the transparent
  spacer. Zero alpha alone paints black squares. Folder labels reclaim the
  slot. Shift the label edit from the native origin on each move so text
  growth cannot compound the offset. A mid-edit DPI change still uses the
  original offset until editing ends. Test typing and scrolling separately.
- Use the bundled Seti table in whole-name, longest suffix, default order.
  Only Light uses its light set. Both contrast themes use base colors.
  Only a failed font load permits the Codicon fallback. No second theme
  exists for a `workbench.iconTheme` selector.

## Linux directory reads

Use one-use cursors and keep loading, empty, denied and unavailable distinct.
The Load More row carries no resource ID. A reveal follows exact-case
ancestors and stops on navigation, failure or a new projection. There is
no `explorer.autoReveal` override. Verify a pending page is reused and the
selected file opens only once.

Poll bounded inotify hints once per second for expanded directories. Check
actual expansion after `TVM_EXPAND` because `TVIS_EXPANDEDONCE` can suppress
notifications. Oversized listings and repeated overflow need manual refresh.
Use case-distinct names and late callbacks in `ExplorerTool.RemoteReveal*`.
For writes, simulate lost acknowledgements and confirm no mutation repeats.

## Git file decorations on a row (2026-08-20, #229)

[SCM](scm.md#git-file-decorations) supplies roles, tooltips and propagation.
A folder shows a bubble for emphasized children. Its own color wins,
otherwise the first propagating path in sorted order determines the color.
That choice can differ from VS Code's provider traversal. Focused selection
overrides both badge and label ink. Blend opacity against the actual row
fill. The native label cannot reserve badge width, so long labels can overlap.
Test color and badge settings independently, including clearing the table
when `git.decorations.enabled` is disabled.
