# Editor and working copy integration

[Editor rules](../../../sakura_core/workbench/editor/CLAUDE.md) · [Workbench](../workbench.md)

## Scope and dependency direction

`sakura_editor_selection` exposes `SelectionSession`, `SelectionPoint` and
`SelectionRange` through `sakura/editor/SelectionSession.h`. Its standalone
contract excludes document, layout and view types. A mouse release ends input
without losing the anchor. Snapshot `GetSelectionRange()` before applying an
explicit range change. Geometry and previous paint ranges remain native.

## Identity and ownership

A resolved document can outlive its last visible input while a resolver holds
it. Release each reference independently. A native backing document can also
exist before the first input opens. Never infer editor identity from a tab title,
PID, HWND or `CEditDoc`.

`EmptyEditorSurfaceModel` centers the shortcut column. The entire empty group
accepts double-click to create a pinned Untitled input. The accessible name
carries the product name. Omit VS Code's letterpress until a theme-aware
monochrome glyph at 0.3 opacity is available. A full-color icon or a wordmark
changes the design. Use `descriptionText` for both label and keybinding.

## Working copy state and operations

`EditorWorkingCopyCoordinator` reserves an operation ID before checking the
requested revision, looking up an input or skipping a clean save. During a
callback, reusing that ID returns `OperationInProgress`. Only the original
request publishes a result for replay. A different ID can still record a new
edit while the backend is saving. On completion, compare the document version
again before marking it clean. An omitted revision differs from every explicit
revision, including the largest representable value.

`workbench.action.files.revert` can force a reread of a clean active file.
Untitled, readonly, empty and diff surfaces are ineligible. A pending save
encoding cannot select a decoder. Only explicit reopen supplies one.

`CEditDocWorkingCopyBackend` stages logical lines, layout, history and metadata.
A pending edit or changed layout revision can invalidate a read even before the
content version changes. Swap ownership without callbacks so Core rejection can
roll back. Reset selections, clamp carets, repaint and retire the old backup only
after acceptance. `CEditDocWorkingCopyBackendTest` exercises this conflict.

[CDocFileOperation](../../../sakura_core/doc/CDocFileOperation.cpp) owns the
save settings, listener sequence and final result. Inject `IDocSaveInteraction`
for a save target, feedback and plugin events. The
[native adapter](../../../sakura_core/window/NativeDocumentSave.cpp) owns
the dialog, overwrite confirmation and sound policy. Keep the mute scope
balanced on every exit. A cancelled picker precedes all write callbacks.
A preflight veto finalizes as `SAVED_INTERRUPT`. Only a successful Save As
publishes the new file identity.

## Backup and session persistence

| Record | Contents |
| --- | --- |
| Working Copy Backup | Profile/workspace and working-copy identity, versioned dirty or Untitled text, generation, encoding, EOL and checksum |
| Session manifest | Input descriptors, groups, selected input and backup references |
| Layout memento | Committed placement and visibility with stable IDs |

Control-owned storage adapters use atomic compare-and-swap. An ambiguous
transport failure permits at most one identical replay. Removing generation N
must preserve N+1. A corrupt or unsupported record stays available for recovery.

Backup and session generations are independent. Their storage revision is shared.
[ControlPlatformWorkingCopyPersistenceStore](../../../sakura_core/_main/ControlPlatformWorkingCopyPersistenceStore.cpp)
advances paired reads only for its own acknowledged single revision step from
identical authority, profile and revision coordinates. Operation IDs persist in
Control's replay history, so each lifecycle uses its own prefix before allocating
serial numbers.

## Lifecycle integration boundary

`EditorWorkingCopyLifecycleBridge` reads committed Core snapshots through
`EditorCoreWorkingCopyCaptureContextSource`. A completion token includes the
identity, version and persistence fence. An exact retry succeeds idempotently.
A stale fence conflicts. Save As requires explicit identity replacement at the
same accepted version. Cancelled or rejected actions leave the backup intact.

The native frame compares the local text revision and dirty flag on idle ticks
and before document operations. A stable change updates the native input in
Core, even behind a readonly tab. Only a due or forced flush captures text.
After a failed flush, idle ticks return the recorded outcome without copying
the same text again. A newer edit or an explicit force can try again.

Use `PrepareForClose` for both close and replacement by a newly loaded file.
Publishing a pending backup advances the fence even when the text version
stays the same. Force the flush first, then capture its fence. A failed or
deferred flush supplies no cleanup token. Pass the token to `CompletePreClose`
only after the original input has been successfully removed or replaced.
Ordinary saves and reverts use the metadata-only `CaptureCurrentCompletionToken`.

The frame reports cleanup separately after a successful document operation.
For a store failure on a known published backup, the lifecycle may ask once
whether to retry cleanup. It holds the operation across the decision but
releases its mutex. The same clean event and fence apply on retry. Check
pending edits and both durable generations again. If the first attempt
unpublished the session, retry only the remaining deletion. A conflict,
decline or second failure ends the attempt without another document write.
A queued successor can retire its own published predecessor only after both
durable records match the older publication. Consume only the committed pending
version. A failed cleanup reported during save suppresses another close attempt
for the same identity, version and fence. A newer edit remains eligible.

A singleton session stores its own input ID as active. Only legacy migration can
supply a null active ID. Reject mismatches before staging. On native commit
failure undo the exact inactive adoption. Publish restored and effective IDs
only on success. Composition selects the effective input. Recovered text remains
unsaved.

## Readonly tabs

`SenpReadonlyWorkbench` supports up to 16 registrations in the existing Core
group. Pinned SENP inputs reuse a scoped `senp:` URI, with owner, workspace,
account and resource identity. Include the controller instance in operation IDs
to prevent replay across replacements. A missing binding hides all projections.
A recycled HWND cannot inherit an old binding. Retry a callback-time unbind
on the next UI message.

Copy, Select All and Find use the active surface. Editing, Save, Save As, Revert
and Undo return `NotApplicable`. For SENP, Save All enumerates working copies.
Tab order, selection and close use opaque input IDs, disabling legacy HWND drag.
Exercise switching over a dirty document with the minimap enabled. Check the
editor rectangle, status fields, undo, selection and scroll on return.

### Git revision and comparison tabs (#455, #464)

A canonical `git:` revision or ordered pair of Linux URIs identifies a snapshot.
Prepare replacement content before swapping a reopened HEAD or index tab.
An unavailable version cannot fall back to the working file. Git tabs disable
Save All because the retained writable document is hidden.

`CDiffSurface` consumes `SDiffSurfaceRow` from composition and performs no Git
or file I/O. Keep truncation visible. A comparison tab has no staging actions.
Route selection keys after workbench bindings and before legacy accelerators.
Exercise the native message path in `EditWndTest.LogicalEditorTabsSelectAndCloseOpaqueCoreInputs`.

## Structured documents and text resources

`SenpReadonlyDocument` accepts identical revision replays. Reject changed payloads
at the same revision. Return retired contexts for cancellation on every terminal
path. Refresh and failure have explicit states even when cached data survives.
Metadata and tables stay literal. Strip resolved paths from all Markdown
references, including nested ones. This policy leaves ordinary preview unchanged.

`SenpReadonlyDocumentHost` binds the root including its overlay. Resolve the
entire grant set before showing a page. On revocation erase every page.
Only a visible loading page requests data. An empty nonterminal result waits
for notification. Duplicate scope/handle references share a stream and body.

`SenpTextResourceView` appends decoded 64 KiB chunks to system Rich Edit as
plain text. Preserve selection and scroll. Label a partial prefix on failure
and cancel the subscription on close. For hidden native bars use
`EN_REQUESTRESIZE`, client size and `EM_GETSCROLLPOS` for the overlay. Keep
`WS_CLIPSIBLINGS` and invalidate `RDW_FRAME` after layout. Probes must await
native reflow as well as preparation without forcing a compensating redraw.
