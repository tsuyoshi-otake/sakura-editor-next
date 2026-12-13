# Phase 2 Editor and Working Copy Guidance

## Scope and Dependency Direction

This directory owns presentation-neutral editor inputs, shared document and
working-copy state, editor groups, command coordination, and the codecs and
interfaces used for backup/session restore. Dependencies point inward in this
order:

`native/legacy adapters -> operation coordinator -> editor/working-copy models`

The selection pilot is a deliberately narrower leaf. `sakura_editor_selection`
owns the presentation-neutral selection phase, mode, lock, and typed anchor
coordinates (`SelectionSession`, `SelectionPoint`, and `SelectionRange`);
its public contract is under `sakura/editor/SelectionSession.h` and must not
include a document, layout, HWND, or legacy view type. `CViewSelect` remains the
compatibility adapter for native input/drawing and still owns the active and
previous paint ranges and their native geometry. `End()` terminates only the
transient input phase and retains the typed anchor, while `Clear()` is the
explicit terminal for phase, mode, lock, and anchor; preserve that distinction
when translating mouse release versus full selection clear. Do not treat this
pilot as full selection independence or move the remaining active range/geometry
fields without another typed coordinate/lifecycle contract and a standalone
contract runner.

Within that legacy range boundary, `CViewSelect` alone owns the active selection
and previous paint ranges (`m_sSelect` and `m_sSelectOld`); the typed
`SelectionSession` owns the selection anchor. All external code reads through
`GetSelectionRange()` and the anchor adapter snapshot, creates a snapshot before
applying an explicit range operation, and updates through the typed range
mutators; no caller may recover mutable state through
`CViewCommander::GetSelect()` or reach a range field directly. The range and
active geometry remain a native compatibility boundary until another typed
coordinate/lifecycle contract can replace them.

Pure models and codecs must not include or retain HWND, `CEditWnd`, `CEditDoc`,
Win32 dialogs, `EFunctionCode`, IPC clients, profile paths, or direct filesystem
writes. Adapters may translate those facilities into bounded DTOs and typed
terminal outcomes, but may not make the legacy object graph authoritative for
whether an editor input is open or active.

## Identity and Ownership

- An editor input is a view over a working copy. It is not the file, native tab,
  window, or backing `CEditDoc`.
- Working-copy identity is the stable input `typeId` plus a canonical resource
  URI or a bounded opaque Untitled identifier. Display titles and process/window
  IDs are never identities or durable keys.
- The same canonical identity resolves to one shared working copy even when
  multiple inputs reference it. Inputs, resolver references, working-copy
  ownership, and active selection remain independent lifetimes.
- A group always exists and may contain zero inputs. `activeInput == null` is a
  normal ready state, not a startup failure and not an implicit Untitled file.
- Reserve stable group and lifecycle identities now even while the native bridge
  can project only one logical group and one backing legacy document.

## Working Copy State and Operations

- Stored-file state explicitly distinguishes `Saved`, `Dirty`, `PendingSave`,
  `Conflict`, `Orphaned`, and `Error`. Do not collapse external modification,
  deletion, I/O failure, cancellation, and unsupported capability into `dirty`.
- Content version increases monotonically after each committed edit. A save or
  revert captures the identity and version it began against; a late completion
  cannot clean, replace, or dispose newer content.
- Save, Save As, Revert, Close, backup, and restore have bounded operation IDs
  and exactly one terminal outcome. Exact immutable retries replay; reusing an
  ID with different intent is a conflict. Every cancellation/error branch keeps
  explicit finalization ownership.
- Close is a two-stage operation. Its prepare phase may prompt/save but must not
  clear the backing document. Core close commits next; only then may a guaranteed
  finalizer clear legacy content. Cancelled prepare or failed core commit leaves
  both input and backing document present.
- For `workbench.action.files.revert` (#451), the native host has one writable
  document and no multi-selection of Open Editors. Like the VS Code active-editor
  fallback, the palette can force a reread even for a clean file. Untitled,
  readonly SENP, empty and diff surfaces are ineligible. Do not infer the
  decoder from a pending save setting. Only explicit reopen supplies a decoder.
- `CEditDocWorkingCopyBackend` holds the stable read lease, detached logical
  lines, layout, history and file metadata until the coordinator's decision.
  Reject a changed identity, content/layout revision, pending edit or resource
  before swapping. Apply and rollback exchange ownership without callbacks.
  Only after Core accepts a new clean revision may the window reset selections,
  clamp carets, repaint and retire the previous backup generation. See
  `CEditDocWorkingCopyBackendTest` for actual native rollback on Core conflict.
- Commands use the stable IDs in `EditorCommandIds.h`. Native menus/keys,
  watermark actions, and command palette converge on the same coordinator.
- The empty-editor watermark mirrors VS Code's `.editor-group-watermark` minus
  its `.letterpress` half: one vertically centered column holding the shortcut
  list alone. `EmptyEditorSurfaceModel` owns that geometry; `CEmptyEditorSurface`
  only paints it.
- **Recorded divergence (2026-08-20): the product letterpress is never drawn.**
  Upstream's `.watermark-container` always contains a `.letterpress` element, and
  `workbench.tips.enabled` clears only `.shortcuts` in `EditorGroupWatermark.render`,
  so VS Code offers no setting that hides it. Upstream's asset is nevertheless a
  monochrome line-art glyph at `opacity: 0.3` (`letterpress-dark.svg` is
  `<svg width="260" height="260" opacity="0.3">`), whereas this fork drew the
  full-colour application icon at full opacity — a saturated 256 DIP logo that
  upstream never shows. Rather than ship a second, differently-wrong letterpress,
  the element is omitted entirely (omit, don't fake). Restoring it means producing
  a theme-aware monochrome glyph at upstream's opacity, not re-adding an `HICON`
  draw of `ICON_DEFAULT_APP`.
- VS Code paints no text wordmark there, so the product name lives in the
  accessible name instead of the canvas. Both the label and its keybinding use
  the `descriptionText` token; do not reintroduce `secondaryText` or the removed
  `editorWatermark.foreground` token, which no longer exists upstream.
- The entire empty editor group is a double-click target. Match
  `EditorGroupView.registerContainerListeners`: a double-click anywhere on the
  empty surface creates the pinned Untitled input, while the group continues to
  show no document tab before that explicit transition.
- `CDiffSurface` is the same kind of native projection for a side-by-side
  comparison: not an `EditorInput`, no document model, shown only while the
  native editor has no active document, and hidden before a document is
  projected. It renders content handed to it and never reads files or runs git.
  It keeps its own presentation-neutral row type, `SDiffSurfaceRow`, so this
  subtree never names an SCM type; the composition root translates
  `workbench::scm::GitDiffViewRow` into it. Its `truncated` flag carries the
  diff model's bound to the user, so a bounded alignment is never rendered as a
  complete one. The comparison's own divergences from VS Code's diff editor are
  recorded in [`../scm/CLAUDE.md`](../scm/CLAUDE.md); do not restate them here.

## Backup and Session Persistence

- Dirty/Untitled content belongs to versioned Working Copy Backup. The session
  manifest stores safe untyped input descriptors, group placement, active input,
  and backup-generation references. Layout mementos are a third independent
  record. Never duplicate document text into layout or session records.
- Backup identity includes logical Profile/Workspace scope and working-copy
  identity, never PID/HWND. Records carry schema, content version, generation,
  encoding/EOL metadata, and an integrity checksum.
- Durable adapters are composed outside this directory and use control-owned
  storage. Writes are atomic/CAS-based; ambiguous transport loss permits at most
  one identical replay. Removing generation N must never remove N+1.
- Corrupt, unsupported, or partially invalid durable data is diagnosed and
  preserved. Startup must not overwrite it with an empty/default record.
- Restore waits for workbench/group readiness and registered input handlers.
  Lifecycle recovery adopts the singleton dirty input inactive and commits the
  staged native content. The composition layer then validates and activates the
  exact persisted/effective ID and projects it; it never infers selection from
  `CEditDoc`. Recovery never silently reports the source file as saved.
- A singleton session persists `activeInputId = snapshot.inputId`. A null active
  ID is accepted only as explicit migration of a legacy singleton record;
  inconsistent IDs fail before native prepare. `restoredInputId` and
  `effectiveActiveInputId` are exposed only after native commit succeeds.

## Phase 2 Capability Gate

The current native architecture owns one `CEditDoc` per editor process. Phase 2
may expose a single logical group and zero/one projected legacy input while the
pure contracts already support shared working-copy identity. Do not claim native
multi-input, split-group, multi-window session parity, or
remote-resource support until their adapters and tests exist.

Update this checkpoint only after the focused Phase 2 rubric passes. Aspirational
contracts above are requirements, not evidence of completion.

## Lifecycle Integration Boundary

The `persistence/` subtree owns the lifecycle coordinator and its pure DTOs.
`EditorWorkingCopyLifecycleBridge` is the only UI-facing bridge: it converts a
stable post-commit core snapshot into debounce/flush notifications and exposes
completion tokens for save and close. Callers capture a token before a native
operation, then notify the bridge only after that operation has committed; a
cancel, error, stale result, or unsupported operation must not delete a backup.
The token carries identity, content version, and an opaque persistence fence.
Exact retry is an idempotent success, while a stale fence conflicts. Save As can
replace identity only through the explicit identity-replacement completion mode
for the same accepted content version.

The bridge reads immutable core snapshots through
`EditorCoreWorkingCopyCaptureContextSource`; it must never scrape window text or
infer identity from a caption. Recovery is compensating: native staging commits
only after inactive core adoption, and a rejected native commit rolls back that
exact inactive core input. The one-document native projection remains a
capability limit, not permission to weaken the core identity/version checks.
After that commit, the composition owner alone performs exact active placement;
the persistence subtree does not select UI focus.

## SENP readonly input and retained surface boundary (U03, #296)

`SenpReadonlyWorkbench` owns up to 16 readonly registrations inside the existing
`EditorCoreService` group. It is not another active-input model. The authorized
composition owner supplies the extension ID and exact owner/workspace/account
generations. A `senp:` URI includes that scope and an injective encoding of the
bounded resource ID; titles are presentation only. The same scoped resource
reuses its input. Operation IDs also carry a process-lifetime monotonic controller
instance, so a replacement controller cannot replay an old operation.

Open is inactive: create and bind the native content surface before selecting
its input. The supported opens are pinned (`preview: false`), following the
[VS Code virtual-document example](https://code.visualstudio.com/api/extension-guides/virtual-documents).
Automatic preview-tab replacement is not a capability of this native boundary.
The core remains the authority for order, active selection and close-neighbor
selection. Revoke closes only the exact cohort; Shutdown rejects new work and
retains a failed close for an explicit retry. The composition owner must observe
Shutdown before destroying the core, content providers and native surfaces.

`SenpEditorSurfaceSwitcher` binds retained, sibling HWNDs to those real core
inputs, including the existing legacy input. Bind/Show rejects an absent or
foreign surface before changing selection. Apply hides all projections if the
active input has no valid binding; it never substitutes the legacy editor.
The surface property enforces one owner and prevents a recycled HWND from being
mistaken for its former binding. The caller owns each HWND and must successfully
Unbind before destroying it. Unbind returns false during synchronous native
projection callbacks; keep ownership and retry on the next UI message. Close
requested from a callback finishes after that projection unwinds.

Switching only hides, places and focuses existing windows. It never changes the
legacy text, dirty flag, undo buffer, selection, scroll or working-copy lifetime.
Keep content and selection/scroll state inside each retained surface. Hiding the
complete Editor Part retains the core active input. A changed projection redraws
the parent, including vacated bounds; an unchanged snapshot does not move or
repaint it. Apply core notifications through a coalesced UI message, not reentrant
observer projection. No idle timer or polling belongs to this adapter.

Readonly input commands use `Route`: Copy/Select All/Find go to that surface;
Close goes to the readonly registration; Save/Save As/Revert/Undo/edit are typed
NotApplicable. For SENP, Save All and global open/window commands go to the Workbench,
which must enumerate retained working copies instead of treating the selected
readonly input as CEditDoc. The native frame must also capture the retained legacy
input for backup and save/close prompts while a readonly input is selected.

### Git revision and comparison tabs (#455, #464)

`SenpReadonlyWorkbench` also owns explicitly tagged Git registrations. They
share the existing Core group, tab cap and switcher, with their canonical
`git:` URI as the document identity and no extension grant or revocation
cohort. The SCM provider validates the path and version and reads the bounded
blob before `SenpReadonlyEditorController::OpenGit` is called. An unavailable
version never redirects to the working file or the diff surface.

The native host prepares a standalone plain-text snapshot in the same Rich
Edit view used by the text resource renderer. A snapshot rejects SENP chunks.
The controller owns its lifetime, including unbinding before destruction.
Reopening HEAD or the index can change the bytes. Build the replacement first
and swap it into the existing input only after successful loading. A hidden
tab retains its own selection, search and scroll position. Git views are
snapshots at open time and do not watch repository changes automatically.

The frame prepares a `CDiffSurface` in `Host::EditorTab` mode and transfers
it through `OpenGitDiff`. The same registration and replacement contract
applies to an ordered pair of resolved Linux URIs. The tab supplies the
title and close command. Present both painted columns together through
`CGdiBackBuffer` and release the bitmap on hide. Forward focused selection
keys after workbench binding resolution and before legacy accelerators.
Escape clears the selected rows, following VS Code's
[selection command](https://github.com/microsoft/vscode/blob/main/src/vs/editor/browser/coreCommands.ts#L1645-L1665).
Keep truncated-alignment warnings above the two column captions. The tab
has no Rich Edit search, editable modified model or range-staging commands.
The frame-local staging projection keeps its own controls and endpoints.
`IsGitDiff` supplies the `isInDiffEditor` context from the active input ID.

The legacy HWND still owns a distinct, possibly dirty working copy while a
Git tab is active. Per #455, Save All is unavailable from that tab to prevent
writing the hidden document. This is a deliberate exception to ordinary
workbench-wide Save All behavior. Closing the Git tab restores the Core
neighbor. Linux Git uses this same host after its session-bound
`RemoteDevelopment::GitRevision` succeeds. For these native Rich Edit tabs,
the hidden document's caret, insert mode and minimap do not describe the
active text. `ApplyEditorCoreSnapshot` changes the assigned editor rectangle
and clears the legacy fields on entry, then republishes the document caret
on return. The Rich Edit host exposes search and copy but does not publish
its own caret status. For a remote file, the window caption follows the
active input and preserves the provider label. The unsaved marker belongs
to the retained document tab. `CTabWnd` keys that marker by input ID and
switches it to the close action on hover. Exercise
`EditWndTest.LogicalEditorTabsSelectAndCloseOpaqueCoreInputs` and
`SenpReadonlyEditorControllerTest.Git*` with no inherited
Git directory or index overrides for the temporary repository case.

U03 verifies this seam with real native controls and a real CEditDoc/undo buffer.
U04/U05 own content rendering and chunked text; U06 owns the CEditWnd/tab/command/
backup composition and sample-extension publication. Until U06, no schema-2
detail capability is published by the application. Do not infer product menu or
full CEditView parity from the seam fixtures.

Verify `SenpReadonlyWorkbench.*` and existing editor/working-copy suites. The
disabled probe uses `tools/verify-senp-view-rendering.ps1 -ProbeSet ReadonlyEditors`
for repeated input/resize/visibility/movement dual captures in dark, light and
system-palette High Contrast at 96/144/192 DPI. Theme setup is outside gesture
capture; unchanged theme/DPI resize trials must not force a fixture redraw that
could conceal a missing production invalidation.

## SENP structured readonly documents (U04, #296)

`SenpReadonlyDocument` retains one authorized input's immutable published value.
Composition calls Begin only after runtime admission, and owns its deadline.
Every supersession, publication, failure, expiry and close returns the retired
request context for subscriber cancellation; the broker still owns physical
cleanup. Derived tool events may change operation ID but must retain all four
scope/request generations. Expired and Closed never admit new requests.
Refresh may repeat the exact same revision and payload; a conflicting same
revision or a decreasing revision is rejected. Titles do not change identity.
The last accepted value can remain cached during loading/failure, but the view
projects the explicit state instead of presenting old content as a new result.
Expiry and Close release that cache. Composition must finalize an admitted
request with Fail/Expire/Close if an allocation exception prevents publication.

`PrepareSenpReadonlyDocument` validates with the existing bounded protocol writer
without copying the effect graph. There are at most 32 sections, 64 metadata
fields, 16 table columns, 256 rows per table, 4,096 render blocks and a 1 MiB
serialized document budget; the title additionally follows the readonly input's
256 UTF-16-unit limit. Metadata and table cells become literal native table
cells, never interpolated Markdown. NUL/control units become visible replacement
characters. Only Markdown sections enter the existing pure parser.

SENP supplies no filesystem roots and grants no image or link activation. Every
resource reference, including nested inline/table/image references, is marked
blocked and loses resolved paths/roots before reaching the native renderer.
HTML uses the renderer's existing inert subset; script/style execution and
command links remain unsupported. This is a deliberately narrower asset policy
than the ordinary Markdown preview's Strict HTTPS images: the schema-2 document
contract contains no asset grant. Do not change the ordinary preview defaults.
VS Code likewise separates trusted command links and relative-resource bases in
[`MarkdownString`](https://code.visualstudio.com/api/references/vscode-api#MarkdownString).
The native preview's remaining rendering differences stay in
[`../../markdown/PARITY.md`](../../markdown/PARITY.md).

`SenpReadonlyDocumentView` owns a root containing the existing Markdown preview
and its sibling overlay. Bind that root to `SenpEditorSurfaceSwitcher`; binding
the preview alone strands the overlay when an input is hidden. Composition
supplies a distinct logical frame surface ID, calls Sync after model transitions,
and unbinds before closing the native view. The model/core outlive the view.
Queueing reuses the preview's one-running/one-latest-pending worker with immutable
captures and its existing bounded retirement owner. No Wasm/tool wait or parse
runs in paint. Preparation failure displays an explicit error and requires an
explicit newer request to retry. Prepared means the worker result was committed;
`ViewportSnapshot` separately reports ongoing native reflow and actual scroll.

`RefreshStrings` reprojects host-authored notices and controls without reopening
the SENP input or reading its provider. Ready content is prepared again only
when its displayed section range includes metadata, because those generated
Field/Value headings are localized; the preview's existing document replacement
clears text selection in that case. Ready bodies with no metadata remain intact,
preserving their selection. A new locale preparation key supersedes any older
queued notice or render for the same model generation.

The structured surface supports rendered-text mouse selection, Shift-click,
Ctrl+A and exact-selection Copy. Its retained reading-order index preserves hard
breaks and table cell separators across width reflow; a new model admission
immediately makes old text unavailable to selection, copy and find. Native
Ctrl+F opens the shared-style find input; Enter/F3 and Shift search forward/back
with wrap, and Escape restores body focus. Search is bounded to 1,024 UTF-16
units and rejects malformed surrogate sequences. Copy failure is observable in
the status; exceptions close the uncertain native projection. Find, copy and
preparation callbacks are detached before native destruction.

The find input uses CInputBoxGeometry and a parent-painted Workbench frame,
matching Search's ownership of its native EDIT. Do not use WS_EX_CLIENTEDGE:
the native focus frame changed during PrintWindow and produced a real one-pixel
screen difference. Layout commits the query/status and preview redraw together.
Verify the full parent transaction again when binding it into application layout.

`SenpReadonlyDocumentHost` groups adjacent structured sections and routes each
text-resource section to a retained `SenpTextResourceView`. Multiple pages use
an ordered native section selector; a one-page document has no extra chrome.
The selector is document-internal navigation, not an Editor tab or ViewContainer.
Switching pages preserves each native selection, search and scroll state.

The host accepts only broker-projected `TextResourceScope` values matching all
document owner dimensions. Labels and document revisions never reconstruct that
authority. Resolve the complete bounded cohort before exposing a body, recheck
every resource on Sync and command/read entry, and erase all pages if any grant
is missing or revoked. Read only the visible Loading page, one 64 KiB request at
a time; an empty nonterminal response waits for an explicit producer notification.
Composition owns I/O, deadlines and finalization of every taken request even if
the host is replaced or closed. Duplicate scope/handle pages share one retained
native body and one read stream.

The structured renderer alone still rejects text-resource ranges. The generic
document model retains validated opaque references so the host can partition
them without fake child documents. `SenpReadonlyEditorController` binds these
retained roots into `CEditWnd`. When any readonly input exists, `CTabWnd`
projects the ordered Editor Core group by opaque input ID and routes selection
and close back to the controller. It must not reinterpret those IDs as process
HWNDs or allow the legacy cross-process drag/reorder path. Clear the projection
before destroying the controller so no callback outlives its owner. The retained
legacy input remains selectable and is the sole working-copy fallback for backup
while a readonly input is active; multiple persistence candidates remain an
explicit conflict. Full cross-page text accessibility remains pending. The
rendered selection does not claim a UI Automation TextPattern.

Verify `SenpReadonlyDocument.*`, the existing Markdown suites and the
`ReadonlyDocuments` probe in `tools/verify-senp-view-rendering.ps1`. Its readiness
check waits for both preparation and native reflow; its fingerprint reads the
real scroll position, published generation, rendered line count and visibility.
Test setup must expect an empty group before selecting the inactive input.


## Native readonly text resources (U05, #296)

`SenpTextResourceView` binds one broker-authorized scope, handle and revision.
It owns a plain-text, readonly Windows Rich Edit control loaded only from the
system directory, plus a native find field and explicit status. No RTF, URL,
OLE-content, terminal action, filesystem path or network callback enters the
surface. The status/root/query are siblings under one owned root; bind that root
to `SenpEditorSurfaceSwitcher` and unbind before closing it.

Composition reads at most one bounded chunk outside paint and calls Apply on the
UI thread. It owns admission, deadlines, scheduling and cancellation; there is
no polling here. Offset, length and terminal-source fences prevent contradictory
or late chunks while an accepted terminal prefix drains. The decoder processes
only new bytes and the native control appends only new text. Selection and
scroll remain stable, including under a hidden retained parent. Do not replace
the entire document on each chunk. Native allocation failure closes an uncertain
projection; destruction during an insertion must return Closed without reviving
Loading. Terminal source failure retains an explicitly marked partial prefix;
expiry erases text and search immediately. Every returned failure/Closed still
requires composition to stop the corresponding broker subscription.

Ctrl+F opens native find, Enter/F3 and Shift+Enter/Shift+F3 search next/previous
with wrap, and Escape restores text focus. Ctrl+C/Copy uses the exact character
selection, or the current line including LF when empty. Clipboard failures are
reported without retry. Search/copy feedback must preserve the source-state
prefix, including Loading and Partial warnings. Ctrl+A selects all. Paste, cut, edit, undo and redo are
unavailable. UI Automation exposes the native text and readonly selection.
The text, find, status and shared COverlayScrollbar use the Workbench palette
and DPI. Hide both native Rich Edit bars with EM_SHOWSCROLLBAR. Hidden native
SCROLLINFO stops tracking subsequent scrolls, so use the existing ExplicitModel:
EN_REQUESTRESIZE supplies content extent, the text client supplies viewport size,
and EM_GETSCROLLPOS supplies the actual pixel offset. EM_SETSCROLLPOS preserves
positions beyond the 16-bit thumb-message limit. No text scan or reparse derives
the scroll model; content notifications, layout, find and scroll update it.
Do not recursively project while appending or updating the two shared bars.
Rich Edit must have WS_CLIPSIBLINGS because the shared bars overlap its client;
without it, a later text paint erases the sibling thumbs. Destroy both bars before
the root, or detach them when native parent destruction already owns cleanup.

Verify `SenpTextResourceViewTest.*` plus the `TextResources` dual-capture probe.
The maximum-payload case appends 32 MiB in 64 KiB chunks, compares all text,
checks native length and rejects full-document replacements. The fixture also
injects native allocation failure and destruction during an append. The probe
performs visibility, resize, scroll, find and append at three themes and DPIs.
Appending deliberately reveals the tail; repeated scroll trials first restore
their opposite baseline before checking that the measured gesture changed it.
Root paint owns the background instead of drawing the STATIC window caption.
After WM_SETREDRAW and child layout changes, invalidate RDW_FRAME as well as
the client area: native scrollbar paint can otherwise remain stale across show.
See the [Windows redraw contract](https://learn.microsoft.com/en-us/windows/win32/gdi/wm-setredraw).
The runner makes only its own temporary probe topmost; any remaining occlusion
fails with the covering HWND/PID/title, and bounded cleanup destroys the probe.

Full Page Heap is per executable name and invalidates timing comparisons with
an uninstrumented product. See the test guidance for exact-image measurement;
do not silently remove a user's diagnostic settings or raise the test deadline.
U06 owns sample owner/page publication and end-to-end application
verification. Schema 2 is admitted as a package; end-to-end verification
against real GitHub data is the remaining gate, and no screenshot substitutes
for it.

## SENP Owner Documents

`CSenpReadonlyOwnerTarget` joins an admitted owner document request to a real
`SenpReadonlyWorkbench` input, `SenpReadonlyDocument` model, and
`SenpReadonlyDocumentHost` HWND. It registers the Core input inactive first,
uses that authoritative input ID in the model, prepares and binds the host, and
only then activates it. A registration guard closes the Core input and surface
when any intermediate step fails. A same-resource, same-title refresh retains
the input and native host.

Controller finalizers retain document ownership without a raw callback to the
target. External Core close and failed removal therefore cannot leave a borrowed
HWND dangling after owner teardown. The target reports which validation, model,
host, registration, or presentation boundary failed. The controller's F3 route
remains a typed unsupported boundary until the selected document page exposes
its retained find query. Owner publication, the shared Tree ViewContainer
transaction, and text-resource I/O remain composition work.
