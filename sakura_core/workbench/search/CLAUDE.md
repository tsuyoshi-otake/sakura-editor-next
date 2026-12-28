# Search

- `WorkspaceSearchEngine` owns local search and replacement. `SearchModel.h`
  holds results. `CViewContainerPages` owns one `CSearchWorkbenchTool` for
  `workbench.view.search` in the Primary Side Bar by default.
- Invalidate all work on root or query changes, including empty input, before
  cancellation or debounce. Accept results and edits only for the current
  root, query and generation. Keep worker regex errors off the UI thread.
- Preserve full source offsets independently of [bounded previews](../../../docs/subsystems/workbench/search.md#request-identity-and-bounded-previews-290).
  Convert one-based UTF-16 positions to zero-based for `OpenDocumentAtMarkerPosition`.
  Local activation lands the caret at the start. Local disk replacement
  preserves encoding and BOM. See [limitations](../../../docs/subsystems/workbench/search.md#divergences).
- [Remote search](../../../docs/subsystems/workbench/search.md#remote-search-318-g2)
  binds URI, version and connection epoch. Disconnection stays remote until
  `ClearRemoteRoot`. Reject late callbacks and never route remote hits locally.

## Version-pinned remote replace (#318 F05, #464)

- Pin exact matches in order, including collapsed rows and excluding dismissals.
  File replacement requires every original hit. Block file and global edits
  on truncated results. Reject open documents before writing. Confirm the plan
  and revalidate the view, connection, generation, snapshots and edit options.
- [RemoteReplace](../../../docs/subsystems/workbench/search.md#version-pinned-remote-replace-318-f05-464)
  saves one file at a time. Preserve BOM and byte order. Await any commit reply
  before stopping. Report partial and unknown outcomes, never replay a save.
  Only complete validated receipts trigger refresh. Invalidated rows do not
  establish zero matches.

Exercise `SearchRequestSafetyTest`, `RemoteReplaceTest` and `RemoteEditLiveTest`.
For painting, check a populated list after sash movement. Keep `WM_PRINTCLIENT`
diagnostic only and validate the [current-render canary](../../../docs/subsystems/workbench/search.md#current-client-rendering-290).
