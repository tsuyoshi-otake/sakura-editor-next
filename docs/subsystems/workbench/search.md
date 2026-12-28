# Workspace search and replacement

[Search rules](../../../sakura_core/workbench/search/CLAUDE.md) · [Linux search protocol](../../../sakura_core/remote/agent/PROTOCOL.md#literal-search-and-whole-word-candidates)

## Request identity and bounded previews (#290)

Input revisions invalidate pending, running and posted results. Replacement
text and Preserve Case can change independently. Check the current input
again when admitting a write. `SearchRequestLifecycle` models these transitions.
Its negative configurations must violate `CurrentResults`. The model cannot
establish worker liveness or cancellation of Windows I/O.

The 250-unit UTF-16 preview follows the match without splitting a valid
surrogate pair. Show the prefix of a longer match. Keep a zero-length anchor
at the correct preview offset for zero-width matches.

## Remote search (#318 G2)

The Linux service returns candidates with exact URIs and versions.
Look up activation by URI after row dismissal. Clear inputs and debounce on
connection changes. Advance the generation before cancelling because callbacks
can complete inline. Hold only weak references to the original projection.

The host uses `CSearchAgent` for word boundaries because editor settings and
character widths affect parsing. A multi-word query matches any parsed term.
[VS Code](https://github.com/microsoft/vscode/blob/main/src/vs/editor/common/model/textModelSearch.ts)
checks boundaries on the expression. The Linux literal and word path accepts
one line of up to 128 UTF-16 units and 256 candidates. Report truncation
even when local filtering removes candidates.

A regex, multiline literal, explicitly selected encoding or remote Grep scope
uses [version-pinned candidates](../../../sakura_core/remote/agent/PROTOCOL.md#version-pinned-candidates-for-windows-search).
`CEditWnd::ShowRemoteGrep` passes the connection epoch and scope to
`CSearchWorkbenchTool::RunRemoteGrep`. Never convert the Linux root to a
Windows path or dispatch a remote request to the local Grep agent.
`RemoteDevelopment::SearchCandidates` validates the manifest before any read.
`RemoteNativeSearch` polls one asynchronous pinned read and one native
calculation at a time. The worker receives bytes, a pattern and cancellation
state. Only the UI-thread owner can request another file or submit a save.
`WorkspaceTextSearch` uses the Windows compiled pattern and `CBregexp`
replacement engine. Zero-width matches advance by a character and multiline
matches retain their full range independently of the first-line preview.
A partial manifest or more than 256 matches blocks every edit.

## Version-pinned remote replace (#318 F05, #464)

Consent covers target, count, edit, encoding, Grep scope, regex, word and Preserve Case options,
and skipped entries. `ApplyPreserveCase` applies the same transformation to
preview and both replacement paths. Windows invariant mapping can differ
from [JavaScript case expansion](https://github.com/microsoft/vscode/blob/main/src/vs/base/common/search.ts#L6-L42).
Recheck preview and word boundaries against pinned bytes. Reject unsupported folds.

Accept strict UTF-8, BOM-marked UTF-16 LE/BE or explicitly selected CP932 up to
2 MiB before and after the edit. Source bytes and output text must round-trip
through the selected codec. Navigation keeps the same decoder. Native search
and replacement accept 128 and 4096 UTF-16 units respectively, including
line breaks. The native worker replays the ordered selection and expands
captures against the full input. Confirmation shows the replacement expression.
Receipts separately count checked hits and changes so an identical capture
expansion never causes an upload.
Empty text deletes the match. The server checks versions optimistically.
A concurrent writer can race the last check. Multi-file edits are not atomic.

Esc can cancel reading or staging. A query edit cannot cancel a submitted save.
`RemoteReplaceResult::Completed()` includes verified no-ops with zero changes.
On failure, conflict or cancellation, stop the remaining files. Preserve the
failed path, completed count and saved files. Reload settings on confirmed
changes even after partial completion. Inspect unknown publications and search
again before deciding on another edit. Test a conflicting second file and
cancellation after the first save by reading back bytes and versions.

## Divergences

- The shared [marker activation path](tasks.md#problems-navigation-and-status)
  accepts one position, so a match opens without range selection.
- The local engine uses a `.skrnew` disk rewrite. Other editor processes see an
  external change. The scan has a reported result limit instead of paging.
- Include/exclude globs require unavailable settings and matcher support.
  Query history lacks a memento key. The separate Search Editor is unsupported.

## Current-client rendering (#290)

Use the measured line height for the EDIT and placeholder. Match native and
painted input roles. Reserve count badge space before clipping filenames.
The composited Search root keeps the list and overlay together during resize.
A screen/PrintWindow comparison missed a deliberate `WM_PRINTCLIENT` color
change. Require that canary to fail against the in-process current render
before accepting a zero difference. Preserve the caller's DC state.
See the [release fixture](../../audit-safety/evidence/release-acceptance/README.md).
