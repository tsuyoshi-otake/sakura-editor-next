# Files Explorer

`CExplorerTool` owns the native Files View, TreeView, enumeration and overlay
scrollbar. [Commands](../commands/CLAUDE.md) owns IDs, titles, bindings and
payloads. Keep the [menu model](../../../docs/subsystems/workbench/explorer.md#context-menu)
free of HWND. Render local and remote rows in model order, omit unavailable
actions and reject multi-selection. Never rename or delete a workspace root,
including one displayed beneath another root.

## Local files and rows

- [Local operations](../../../docs/subsystems/workbench/explorer.md#file-operations)
  use `CEditWnd` and its `IFileService`. Invalid names commit nothing. Separate
  trash from permanent deletion, always confirm deletion and report failures.
  File-operation Undo is unavailable.
- Follow the [workspace and row contracts](../../../docs/subsystems/workbench/explorer.md#workspace-and-native-rows).
  One folder uses the header even in a saved workspace (#452). Retain multiple
  roots by path in descriptor order. Require an explicit selection there.
  Reject unsupported workspaces intact. Invalidate stale edits, activations
  and enumeration on generation changes. Drain watch completions before release.
- Keep native disclosure and activation hit regions. Paint selection and hover
  across the full row. Align folder rename edits with the painted label.
  Collapse hides tree, scrollbar and welcome content for this session.
  Share `ViewsWelcomeMetrics.h` with SCM.
- Check [Seti attribution](../icons/SETI-ATTRIBUTION.md) before changing rows.
  Use `ResolveSetiFileIcon` and the active theme kind. Folders have no icon.
  Consume [decorations](../../../docs/subsystems/workbench/explorer.md#git-file-decorations-on-a-row-2026-08-20-229)
  through `FileDecorationTable`, with child propagation only for folders.

## Remote Explorer

- `SetRemoteRoot` suspends local watches. Keep disconnect visible until
  `ClearRemoteRoot`. Use exact Linux relative paths and provider callbacks
  exclusively. Detach old targets before cancellation or service destruction.
  Check the request and connection epoch on completion.
- [Reveal](../../../docs/subsystems/workbench/explorer.md#linux-directory-reads)
  selects without opening. Reuse pending pages, stop after eight per
  directory and leave the rest to Load More. Bound watches to 128 directories
  and one pending poll. Preserve previous rows when refresh fails.
- Allow one mutation at a time. Recheck projection, row, parent, path, type
  and opaque version after modal steps. Creation and rename accept one segment
  and never overwrite. Confirm rename and permanent deletion against the URI.
  Without trash or undo, only Shift+Delete or the permanent menu item may
  remove a regular file or empty directory. Plain Delete does nothing.
- Apply only matching acknowledgements. An unknown outcome requires explicit
  refresh. Never retry automatically.

## Verification

Exercise `ExplorerTool.Workspace*`, `ExplorerTool.Remote*` and
`ExplorerToolRemoteMutation.*` as applicable. For row changes include
`ExplorerTool.ResourceRowsPaintFullWidthSelectionAndHover` and
`ExplorerTool.FolderRenameBox*`. Extend model tests for menu changes.
