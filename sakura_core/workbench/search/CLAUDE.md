# Search View Guidance

## Scope

This directory owns the workspace search/replace authority
(`WorkspaceSearchEngine`), its pure result model (`SearchModel.h`), and the
native Search view (`CSearchWorkbenchTool`). The tracking Issue is #237.

The surface is modelled on `vs/workbench/contrib/search/browser/searchView.ts`
and `searchWidget.ts`, read as source rather than inferred from a screenshot.

## Identifiers and Placement

- The ViewContainer is `workbench.view.search` and the View is `workbench.view.search`
  in upstream's registry; `WorkbenchIds` carries both, `BuiltinPartProjection`
  maps them through `kSideBarLocations`, and `ActivityBarEntryProjection` renders
  the entry. Search therefore lives in the **Primary Side Bar** by default and can
  be moved to the Secondary Side Bar exactly as Explorer and Source Control can.
- `CViewContainerPages` owns the single physical `CSearchWorkbenchTool` HWND for
  the container, the same ownership rule Explorer and SCM follow. The tool owns no
  resource ids: `ApplySearchTexts()` resolves every localized string at the
  composition layer and hands them over as one `SearchViewTexts` value.

## The Widget

`searchWidget.ts`'s controls are reproduced with upstream's own semantics:

- The query box carries the three toggles `Match Case`, `Whole Word`, and
  `Use Regular Expression`, and the replace row is opened by the same chevron
  that upstream puts to the left of the two boxes.
- The painted 26-DIP Monaco input box and its native single-line `EDIT` child
  are separate rectangles, and centring the *child* is not enough. USER32
  top-anchors a single-line EDIT's text inside a client taller than one line, so
  a 20px EDIT holding a 13px line puts 3px above the caret and 10px below it
  (#263). The child is therefore sized to the measured
  `TEXTMETRICW::tmHeight` and centred through the shared
  `workbench/controls/CInputBoxGeometry` helper, the same one Quick Input uses;
  the CSS vertical padding survives only as the fallback for a font that has not
  been measured yet. Geometry tests must assert the child's height equals the
  measured line height at every supported DPI -- an equal top/bottom inset alone
  passes while the caret is visibly high. `PaintBox` draws the placeholder in
  that same editor rectangle, or the text jumps on the first keystroke.
- Both boxes are painted from `input.background` and `input.border`, which is
  what `InputBox`'s `defaultInputBoxStyles` resolve to upstream; the focused
  frame is `focusBorder`, which `accent` resolves from (#262). `raised`
  (`list.hoverBackground`) and `border` (`sideBar.border`) belong to the result
  rows and the Part separators, not to a text field. `PaintBox` and
  `WM_CTLCOLOREDIT` must name the same role, or the native EDIT -- inset one
  pixel inside the painted box -- shows as a different colour within it.
- Results are grouped by file, one header row per file with its match rows below,
  and a row is activated by a single click.
- File result text is clipped before the count badge (#470). The filename uses
  the available text area first and the folder path takes the remainder. The
  badge reserves 10 DIP from the text and uses the 12-DIP trailing inset from
  [Search's upstream CSS](https://github.com/microsoft/vscode/blob/main/src/vs/workbench/contrib/search/browser/media/searchview.css).
  Hover actions keep their existing slots, and match runs keep their original
  positions and highlight widths within the available area.
- `Replace All`, per-file replace, and single-match replace are the three replace
  operations, matching upstream's row-level, file-level, and global actions.
- Regular expressions run through `CBregexp` (bregonig). `InitRegexp` is called
  with `bShowMessage = false` because the engine runs on the worker thread and a
  message box off the UI thread would be a second, unowned window.

## Activation Goes Through the Marker Path

Activating a local result calls `CEditWnd::OpenDocumentAtMarkerPosition`, which is the
same function the Problems panel activates a marker with. Search records 1-based
UTF-16 line/column and `OpenSearchMatch` converts to the zero-based form that
path takes. There is deliberately only one activation path: a marker and a search
match must never land differently.

## Remote search (#318 G2)

`CSearchWorkbenchTool::SetRemoteRoot` binds one connection epoch to
`remote::RemoteDevelopment::Search`. The same query widget, 300 ms debounce
and grouped result list serve that connection. The transport completes on the
owning UI thread. Every query change advances the generation before cancelling
the previous operation, including cancellation that completes inline. Late
callbacks hold a weak reference to the original connection projection.

- The Linux service supplies the exact URI, workspace-relative path, version
  and one-based UTF-16 match coordinates. `ActivateRow` looks up the target by
  URI, so dismissing a file cannot associate another row with its version.
  The composition root opens the matching version through the remote service.
- Switching connection clears the input fields and debounce. A disconnected
  projection stays remote and reports unavailability. Only an explicit
  `ClearRemoteRoot` restores the local engine. The local replace admission and
  activation callbacks cannot consume remote matches.
- **Divergence.** Match Case and Match Whole Word apply to a single line
  (128 UTF-16 units, 256 candidates). VS Code [checks word boundaries on
  the search expression](https://github.com/microsoft/vscode/blob/main/src/vs/editor/common/model/textModelSearch.ts).
  To keep results and edits consistent with this editor's existing local
  search, `RemoteSearchWords` uses `CSearchAgent::CreateWordList` and
  `SearchStringWord`. A multi-word query matches any of the parsed terms.
  The Linux agent can only propose candidates because the native parser
  depends on editor settings and character widths. Truncation remains
  visible even if the host rejects candidates. Regex and legacy Grep are
  outside this path.
- `SearchRequestSafetyTest.Remote*` exercises dismissal, activation,
  replacement isolation, disconnection and results from prior generations.

### Version-pinned remote replace (#318 F05, #464)

`SearchRemoteOperations::replace` enables single-hit, per-file and cross-file
replacement. `ReplaceRemote` maps each surviving URI and exact match to its
pinned snapshot. A file gesture requires its entire original hit list.
Replace All captures the remaining matches in order, including collapsed
rows and excluding dismissed hits and files. A truncated search blocks both
operations. A fresh confirmation covers the count, target, literal edit,
word and Preserve Case options and skipped entries. The modal return must still match the
original view, generation, connection, snapshot and edit.

`ApplyPreserveCase` is the shared transformation used by preview, local
replacement and remote replacement. It uses Windows invariant case mapping.
The [VS Code case rules](https://github.com/microsoft/vscode/blob/main/src/vs/base/common/search.ts#L6-L42)
pair equal numbers of hyphens or underscores when just one separator qualifies.
Other mixed-case matches affect the initial letter. The mapping can differ
from JavaScript Unicode expansions. The service still verifies the original
preview and word boundaries against the pinned bytes. Unsupported folds fail closed.

The Linux agent has no atomic multi-file transaction. `remote::RemoteReplace`
owns one immutable plan and one file transfer at a time. The host rejects a
batch containing an open document before the first write. Each file must be
strict UTF-8 or BOM-marked UTF-16 LE/BE within 2 MiB before and after the
edit. `PinnedText` preserves the BOM and byte order. The literal replacement
is limited to one line and 4096 UTF-16 units. Empty text deletes a match.
The server checks each version during an optimistic save. Concurrent writers
can race the last version check.

`RemoteReplaceResult::Completed()` lists confirmed files in order, including
verified no-ops with zero changes. A conflict, failure or cancellation stops
the remaining files. Esc or the stop button cancels a read or staging. Once
commit starts, its reply determines the outcome before the batch can stop.
Query edits never cancel a submitted save. Only a validated full set of
receipts refreshes automatically. A partial status lists the failed path,
completed count and saved files. Do not report zero matches while the old
rows are invalidated. The window text preserves the full status. Inspect
unknown publications and search explicitly before another user decision.
Switching authorities discards the old terms and status. The host owns late
outcomes and reloads settings on confirmed changes even after a partial run.

`RemoteReplaceTest` covers ordering, cancellation during commit, lost
acknowledgements and no-op files. `SearchRequestSafetyTest.RemoteReplaceAll*`
exercises consent and display. `RemoteEditLiveTest` performs byte readback
and forces a concurrent edit on the second of three Linux files. A separate
trial cancels after the first confirmed save and checks both remaining pins.

## Divergences

Each entry states the constraint and the chosen behavior.

- **Activation places the caret; it does not select the match.** Upstream reveals
  the match and selects its range. The shared activation path takes a single
  position, and widening it to a range is the same UTF-16-range adapter the
  Problems panel is still waiting for (see [`../problems/CLAUDE.md`](../problems/CLAUDE.md)).
  Selecting an approximated range would be worse than placing the caret exactly.
- **`files to include` / `files to exclude` are absent.** Upstream's two glob
  inputs need a glob matcher and the `search.exclude` / `files.exclude` settings,
  none of which is readable here. The inputs are omitted rather than rendered
  inert.
- **Search history is not persisted.** Upstream stores the query, replace text,
  and toggle state in its view-state memento. There is no memento key for this
  view yet, so all of it resets with the window — the same gap the SCM view's pane
  sizes have.
- **There is no Search Editor** (`search.action.openNewEditor`) and no
  `Open in editor` link. That is a separate editor input, not a variant of this
  view.
- **`workbench.view.search` and `workbench.action.replaceInFiles` are not
  registered in `WorkbenchCommandRegistry`**, so there is no Command Palette entry
  and no `Ctrl+Shift+F` / `Ctrl+Shift+H` keybinding. The Activity Bar entry reveals
  the container through `ActivateSidebarPage`, which is the same route Source
  Control already takes. Registering them additionally needs a new legacy function
  code in `Funccode_x.hsrc`; do that as one change with SCM rather than giving
  Search a private route.
- **Replace rewrites the file on disk through the `.skrnew` temp-file pattern**,
  re-encoding with the file's detected `CCodeBase` and preserving its BOM. Upstream
  edits through its text-model layer, so a file already open in another editor
  process is not updated in place here; it is rewritten and the other window sees
  it as an external change.
- **The result set is bounded** and the view says so through
  `STR_WORKBENCH_SEARCH_LIMIT_HIT`. Upstream pages; a bounded scan keeps the worker
  cost fixed and the bound is reported rather than hidden.

## Request identity and bounded previews (#290)

Input changes invalidate pending, running and posted results before debounce.
Empty input also advances the generation. A worker result retains its immutable
root/query/generation identity; the UI adopts it only when that identity is
current. Replace admission repeats this check after reading the current input.
Replacement text and Preserve Case may change independently of search identity.
This does not migrate Replace off the UI thread or fix its legacy persistence
transaction; those remain unresolved parts of #290.

The 250-code-unit preview window follows the match and avoids splitting valid
UTF-16 surrogate pairs. A match longer than the window displays its prefix;
source column and full length remain unchanged. A zero-width match retains a
zero-length anchor at the corresponding preview offset. Replacement never
reconstructs source offsets from the preview.

`SearchRequestLifecycle` models debounce, pending/running work, posted completion,
input/root revision changes, empty input, close and destructive admission. It is
a bounded safety model, not a proof of Windows I/O cancellation or worker
liveness. Its two negative configurations must violate `CurrentResults`; tool
errors or an unrelated invariant violation do not count as expected failures.

## Native result-list presentation (#311)

The Search root uses `WS_EX_COMPOSITED` so its owner-drawn result list and
overlay are presented together after a Side Bar sash commit. Without child
composition, a populated list could be blank in the immediate screen capture
and recover after its queued row paints, with unchanged window geometry.
Verify this with a populated Search fixture using
`tools/rendering/measure-frame-coherence.ps1`: an empty result list cannot
exercise the race. Check the presented Side Bar crop and scrollbar gestures
independently; whole-frame changes outside the Side Bar are separate evidence.

## Current-client rendering (#290)

`WM_PRINTCLIENT` paints the current widget into its borrowed DC and restores DC
state. It must not submit that diagnostic rendering to the native surface or
mutate the presented buffer. The normal `WM_PAINT` path remains the owner of
frame presentation. The replay fixture contains a direct current-client regression for palette
colors and preservation of the caller's DC state. It is a diagnostic test,
not a test executed by the regular CI suite.

On the 2026-09-06 machine, external PrintWindow captures did not detect a
WM_PRINTCLIENT-only color canary. A zero difference from that external path is
therefore insufficient as an independent freshness reference. The release
acceptance fixture owns a current-render DIB in-process, while a separate
process captures the screen and PrintWindow. Its canary must fail before normal
zero-difference captures are accepted; see
[`release-acceptance`](../../../docs/audit-safety/evidence/release-acceptance/README.md).
