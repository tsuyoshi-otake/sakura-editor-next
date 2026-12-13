# Native Markdown Preview Guidance

This directory owns Sakura Editor NEXT's lightweight native Markdown preview.
The production implementation is `CMarkdownPreviewWnd` plus the pure
`MarkdownParser` model. It must not depend on an embedded browser, a script
runtime, a remote renderer, or downloaded-at-runtime rendering assets. Remote bytes have two explicit sources. Workspace paths use the active
Linux session, and external images must pass the bounded Strict HTTPS policy.

Follow [`PARITY.md`](PARITY.md). Visual resemblance alone is not acceptance:
commands, lock identity, refresh behavior, source mapping, and security outcomes
must remain explicit and testable.

## Source identity and native assets (#318 F12)

`CEditWnd` owns the active input and revision. Keep the exact Linux URI when
locking, navigating or reopening a preview, even when the same native document
is reused. A locked preview may retain its frame but cannot navigate or scroll
an unrelated input. Current-group replacement hides the source minimap. The
Sakura sibling pane still has a source view. Publish the retained child payload
after the child's own GDI flush because an asynchronous layout may finish after
the last parent paint. A successful submit only admits the frame. A busy swap
chain can still skip presentation. After a layout commit, check once after
100 ms for `Backpressured` on the same visible surface, lifetime, device and
layout. A single invalidation can recover the final frame. Ordinary paints
cannot schedule another check. Verify with
`MarkdownPreviewSurfaceAdapter.ChildPaintPublishesNewDocumentWithoutAnotherParentLayout`.

`ParseOptions::remoteDocumentPath` is a decoded workspace-relative POSIX name.
Resolve a leading slash from the workspace root, normalize dot segments and
decode URI escapes exactly once. No drive paths, other authorities, root
escapes or filesystem fallback. `RemoteMarkdownImages` owns the per-render
bridge. Only the UI polls `RemoteFiles`. One waiting image at a time, 8 MiB
per resource, with content version and session checks. Retire on replacement
or disconnect. Link activation is limited to allowed workspace targets from
the current input. External image requests from remote documents additionally
require a qualified DNS name with an alphabetic suffix. Literal IPs, localhost
names and redirects are rejected. This is a name check, not DNS address
pinning. Windows cannot assume a loopback service belongs to a Linux workspace.

## Mathematical notation (#465)

`MarkdownParser` recognizes inline dollar spans, display dollar blocks and
math fences. `MarkdownMath` constructs glyph and line positions for a bounded
subset. Measure ink around a common baseline, not the full line height of a
math font. The native renderer cannot host KaTeX scripts. Reject unsupported
commands and show source for malformed, oversized or too-wide expressions.
Limit each expression to 1,024 UTF-16 units, 256 atoms and depth 12, with a
65,536-unit layout budget. Selection retains the expression text. No TeX
process, path lookup, macro expansion or web request is part of formula layout.
See [TeX](../tex/CLAUDE.md) for explicitly building a saved document.

## Native rendering and security

- `MarkdownParser` stays independent from HWND, HDC, DPI, theme, and command
  state. `CMarkdownPreviewWnd` owns native measurement, painting, scrolling,
  focus, hit testing, and accessibility-facing labels.
- Raw HTML is never executed. The supported harmless subset is projected into
  the existing native Markdown model: block wrappers (`p`, `div`, `section`,
  `article`, `header`, `footer`, `main`, `nav`, `aside`, `figure`, `details`,
  `summary`), headings, lists, definition lists (`dl`, `dt`, `dd`), block
  quotes, `br`, `hr`, `pre`/`code`, links,
  local/Strict-HTTPS/blocked images, GFM-style tables (`caption`, `thead`, `tbody`, `tfoot`,
  `tr`, `th`, `td`), and inline semantics (`strong`/`b`, `em`/`i`,
  `del`/`s`/`strike`, `kbd`/`samp`/`var`). Text-only wrappers such as `span`,
  `mark`, `u`, `ins`, `small`, `sub`, and `sup` are safe and visible but do not
  claim browser CSS semantics. Script/style bodies, event attributes, unsafe
  URI schemes, form controls, and unsupported active content are discarded or
  represented as blocked.
- Strict remote images match VS Code's default preview security level: only an
  absolute `https:` image URL is admitted. `http:`, protocol-relative URLs,
  URL user-info, HTTPS-to-HTTP redirects, non-image response types, and TLS
  validation opt-out fail closed. Requests are anonymous, bounded by timeout,
  redirects, encoded bytes, decoded pixels, image count, and cache bytes, and
  are cancelled when their document generation becomes stale.
- Remote SVG is parsed and rasterized in-process by the static LunaSVG library.
  Script, DTD/entity expansion, `foreignObject`, nested images/data payloads,
  and external `href`/CSS URL resources are rejected before parsing; input
  bytes, element count, dimensions, and decoded pixels are bounded. The SVG
  path never creates a browser or a nested request. Text overlays clear and
  inspect only the clipped glyph rectangle, charge both mask clearing and
  compositing against a 16,777,216-pixel aggregate budget, and check worker
  cancellation during extraction and scanning. More than 256 text runs, a
  run over 4,096 UTF-8 input bytes, or more than 4,096 decoded UTF-16 code
  units in total also reject the image instead of drawing a prefix.
  The overlay is staged as one transaction;
  cancellation, budget exhaustion, or failure rejects the whole raster rather
  than caching partially overlaid pixels.
- Local resources must remain inside explicitly approved roots after final-path/
  reparse validation before they can be opened.
- Keep work bounded for large documents. Live updates coalesce to the newest
  revision, and every refresh branch has a terminal rendered, deferred, rejected,
  or failed state.

## Live resize and scrolling ownership (2026-08-22, #241)

- This is a native User32/GDI surface, not a WebView. The preview HWND has no
  `WS_VSCROLL`; `m_scrollY`, content height, and viewport height form its single
  pixel-based model. `COverlayScrollbar` presents that model through
  `ExplicitModel` and uses the preview only for geometry, focus, visibility, and
  wheel routing.
- Divider drag is a transaction. Mouse move updates only transient editor-group,
  minimap, preview, overlay, and divider geometry. It must not run full Markdown
  reflow or full workbench `OnSize2` for each sample. Mouse-up performs one
  committed reflow; Escape, `WM_CANCELMODE`, capture loss, layout-state change,
  and destruction explicitly commit, roll back, or abort.
- A parse completion, document swap, font/DPI change, or image-cache invalidation
  arriving during a transient drag is deferred as one generation. Do not publish
  a new document while old render lines point at deleted image handles.
- Wrapping is width-dependent. A height-only resize updates the viewport and
  explicit scrollbar model without rebuilding render lines. Hiding a preview
  must not lay the document out at zero width, and reopening an unchanged hidden
  preview reuses its committed document generation instead of parsing it again.
- Width commit is one `O(N)` document reflow, but it is no longer one UI
  handler. Keep the published render/image/diagram vectors as last-known-good,
  advance a staging generation through message slices of at most two completed
  blocks and at most 32 wrapped rows / 2 ms within a block. Preserve the
  within-block cursor between slices; do not restart a giant paragraph. Stable
  document text is viewed in place instead of copied, and inline-span
  normalization is prepared by the worker before the UI continuation consumes it,
  and swap generations only after staging is complete. A newer width/document
  request cancels staging and the already-posted wake services only the latest
  generation. Keep each wrapped-text scan linear: never pass the entire
  remaining paragraph to GDI once per output row. Bound the measurement probe
  and advance forced-break searches monotonically.
- Capture a logical source-line/ordinal/intra-line anchor before committed reflow
  and restore it afterward. User scrolling clears an earlier reveal request so a
  later width change cannot snap back to the editor caret.
- Verify the real painted frames with `tools/measure-markdown-preview-resize.ps1`.
  It compares `CopyFromScreen` and `PrintWindow`, checks the native style and
  sibling overlay count, measures every drag message, drives `WM_CANCELMODE`, and
  proves run-owned process/profile cleanup.

## VS Code command model

Use the exact upstream command IDs and keep their effects distinct:

- `markdown.showPreview`
- `markdown.showPreviewToSide`
- `markdown.showLockedPreviewToSide`
- `markdown.showSource`
- `markdown.showPreviewSecuritySelector`
- `markdown.preview.refresh`
- `markdown.preview.toggleLock`
- `markdown.reopenAsPreview`
- `markdown.reopenAsSource`
- `markdown.togglePreview`

`Ctrl+K V` invokes `markdown.showPreviewToSide`; `Shift+Ctrl+V` invokes
`markdown.togglePreview`.

This repository currently has one real EditorGroup. Therefore the exact
`showPreviewToSide` commands terminate as typed unsupported outcomes; they must
not silently alias to the existing Sakura-specific sibling pane. The legacy
function-code preview may still use that physical sibling, under its distinct
`NativeSiblingPane` placement. Current-group show/toggle/reopen uses replacement
layout and hides the source editor while the preview owns the group.

Dynamic preview follows the active Markdown editor. Locked preview retains the
source URI it was created for. Every document switch, close, refresh, lock, and
reopen branch must state who owns final visibility and which source identity is
observable.

## Asynchronous update ownership

- The UI thread captures only a bounded immutable source/options/revision/
  generation snapshot. One persistent worker owns parsing, code highlighting,
  admitted local-image WIC decode, and sequential Strict-HTTPS image fetch/decode.
  Worker-prepared HBITMAP resources use
  shared ownership across staging and last-good layout generations; a missing
  worker-prepared image never falls back to synchronous UI-thread decode.
- Scheduling is bounded to one in-flight request plus one latest pending request.
  A newer generation makes older completion stale; only a custom HWND message may
  commit the latest result to `Document`, HWND, and GDI state on the UI thread.
- Closing or native destruction transitions the scheduler to `Closed`, detaches
  the HWND completion sink, requests stop, and clears owned pending/completed
  values. A pre-admitted bounded retirement service owns the eventual join;
  the UI thread never waits for parser/highlighter/image work. Posting failure
  releases the completed value and records `Failed`.

The trusted host may queue an I/O-free immutable `Document` producer through
`QueuePreparedDocument` for structured SENP content. It uses the same worker,
highlight/image preparation, latest-only mailbox and retirement reservation as
ordinary Markdown source. The producer must be bounded, capture values/shared
immutable payloads only, and never retain a window or view owner. The optional
preparation callback runs on the UI thread, must not throw, and must be detached
before its observer is destroyed. Prepared means the model was committed; the
separate viewport snapshot reports asynchronous native reflow.

A new source or prepared-document admission discards an older drag-deferred
completion immediately. Otherwise committing that drag could expose an already
superseded document while the newer worker request is running. Deferred frame
rejection is terminal and notifies preparation failure. The native SENP tests
verify normal/deferred/failure/stale delivery and drain the retirement owner.


## Declared boundaries must be per concept, not per feeling (2026-08-20, #228)

Two declarations had drifted from the code, and the fix in each case was to make
the declaration state the real concept, not to flip a value until it matched:

- `PreviewCapabilities::editorPreviewScrollSync` was one flag for two independent
  directions, and it read `Unsupported` while both directions were wired. It is
  now `scrollPreviewWithEditor` and `scrollEditorWithPreview`, named after the
  upstream settings that gate them. Do not merge them back: a single flag cannot
  express one working direction and one broken one, which is the state this
  subsystem will be in the moment either wiring regresses.
- `tabbar::kMarkdownPreviewCommandId` declared `markdown.showPreviewToSide` while
  the button dispatched `F_TOGGLE_MARKDOWN_PREVIEW` into `ToggleNativeSibling`.
  Making the button execute the VS Code command would have aliased the sibling
  pane to a second EditorGroup this shell does not have, so the id became
  `sakura.toggleMarkdownSiblingPreview` instead. Rename it back only together
  with a real second EditorGroup.

A capability may only be declared `Supported` after the wiring is measured on the
running editor, not after reading the code that appears to connect it. The
scroll-sync directions were measured on 2026-08-20 by driving `F_GOFILETOP` /
`F_GOFILEEND` and `WM_VSCROLL` under a throwaway profile. That historical run
read both `SCROLLINFO` positions; after #241, preview `SCROLLINFO` is intentionally
absent and the explicit overlay model/painted thumb is the observable preview
state. The historical numbers and current verification method are in `PARITY.md`.

## Upstream drift is detected mechanically

`upstream-parity-manifest.json` pins the VS Code commit, the 13 preview settings
with their exact defaults and enums, the 10 preview commands, and the 2 default
keybindings. Regenerate it from the pinned path and diff, rather than extending a
hand-written list from memory: the hand-written list in #228 had invented
`markdown.preview.scrollBeyondLastLine`, which upstream does not define, and had
omitted `typographer`, `markEditorSelection`, `openMarkdownLinks`, and
`frontMatter`. The manifest records what upstream declares; it is not a claim
that Sakura honors those settings, and today it does not.

## Wrapped row completion (#465)

When the row consumes the end of a paragraph, finish that paragraph before
testing the remaining line or time budget. Resuming the wrapping loop at the
end produces an extra empty row. It is visible as font-dependent gaps after
headings and shifts link hit targets. The native test
`MarkdownPreviewSurfaceAdapter.SliceBoundaryDoesNotInsertAnEmptyRowBeforeALink`
checks the following paragraph at 96 DPI. A one-row slice reproduces the
deadline case deterministically. A genuinely empty source row still gets
one line box.

## Preview typography comes from markdown.css, not from the editor's font (2026-08-20)

The preview's text must read as VS Code's preview, so every typographic constant
in `CMarkdownPreviewWnd.cpp` is copied from
`extensions/markdown-language-features/media/markdown.css` at the commit pinned
in `upstream-parity-manifest.json`, plus the defaults of
`markdown.preview.fontSize` (14) and `markdown.preview.lineHeight` (1.6). Do not
re-derive them from the editor's document font or from GDI text metrics; both
had produced visible divergences:

- The prose face is `Segoe UI`, the Windows end of upstream's stack
  (`-apple-system, BlinkMacSystemFont, "Segoe WPC", "Segoe UI", system-ui, ...`).
  It was `Segoe UI Variable`, which is a different, Windows 11-only face that
  upstream never selects.
- Headings are sized in `em` per-mille — 2000/1500/1250/1000/875/850 — because
  per-cent rounds 0.875em to 88%. The ladder was 170/150/135/120/110/100, which
  matched no upstream level.
- Heading weight is `FW_SEMIBOLD`, matching CSS `font-weight: 600`. It was
  `FW_BOLD` (700).
- Line boxes follow the CSS line-height (22px prose, 1.357em code, 1.25em
  headings) with the measured text height only as a floor, rather than
  `tmHeight + 3`.
- Body padding is `0 26px` with a `1em` top pad, not 14px/12px.
- `lfQuality = CLEARTYPE_QUALITY` on **every** face the preview creates. VS Code
  renders through DirectWrite with subpixel antialiasing; a face left at
  `DEFAULT_QUALITY` falls back to greyscale and reads as a different weight
  beside the editor.
- The editor's font family is applied to code spans only, matching upstream's
  `code { font-family: var(--vscode-editor-font-family) }`. It falls back to
  Consolas when the editor font is unavailable.

Known remaining differences, deliberately not yet implemented: paragraph, list,
blockquote, and table blocks all use one uniform block gap (the browser default
`p { margin-bottom: 1em }`) instead of upstream's per-element margins, and the
h1/h2 bottom border with `padding-bottom: 0.3em` and `th/td { padding: 5px 10px }`
are not drawn. Headings do honor `margin-top: 24px` / `margin-bottom: 16px` with
h1 at `margin-top: 0`, with CSS margin collapsing applied against the preceding
block's gap.

## Mermaid is drawn natively, for the flowchart subset only (2026-08-20, #228)

`MermaidDiagram.{h,cpp}` owns the whole path from Mermaid source to placed
geometry. It is Win32-free - text measurement arrives as a `std::function`
callback and the result is plain integer coordinates - so the layout is unit
tested without a device context. `CMarkdownPreviewWnd` owns only the strokes.

The layout is the layered (Sugiyama) pipeline that dagre, and therefore Mermaid
itself, uses, in the three phases those implementations name: rank by longest
path from the sources after breaking back edges with a depth-first sweep, order
within each rank by iterative barycentre sweeps, then assign coordinates.
Multi-rank edges are broken by virtual waypoints before ordering, which is what
keeps a long edge from being drawn straight through an unrelated box. The
reference implementations consulted were the Rust crates `mermaid-text` (whose
ascii-dag backend documents exactly this ranking-plus-barycentre sequence),
`rusty-mermaid-svg` (a dagre port with explicit rank/order/position phases),
`mermaid-rs-renderer`, and `merman` (a JS-runtime-free typed semantic model plus
SVG renderer).

Layout is computed on abstract breadth/depth axes and mapped onto x/y only at
the end, so `TD`/`TB`, `BT`, `LR`, and `RL` share one implementation rather than
four transposed copies.

The supported subset is: the `graph` / `flowchart` header with those four
directions; node references `id`, `id[..]`, `id(..)`, `id([..])`, `id((..))`,
`id{..}`, `id{{..}}`; the link operators `-->`, `---`, `-.->`, `-.-`, `==>`,
`===`; both edge-label forms (`-->|text|` and `-- text -->`); node chaining in
one statement; `;` statement separators; and `%%` comments.

Everything else fails closed and returns `UnsupportedSyntax` or `LimitExceeded`,
and the caller keeps the pre-existing notice-plus-literal-source path. That
includes every non-flowchart family, and specifically `subgraph`/`end`,
`click`, `style`, `classDef`, `class`, `linkStyle`, and `direction`. Those are
refused rather than ignored because each of them changes what the diagram means:
drawing the graph with the keyword silently dropped would show a picture the
author did not write, which is the failure mode this repository's highest-
priority rule forbids. A diagram wider than the pane is also refused, because
this preview has no horizontal scrolling and would otherwise cut it off silently.

The capability was split into `mermaidFlowchartRendering` (`Supported`) and
`mermaidNonFlowchartRendering` (`Unsupported`) for the reason recorded in the
section above: one flag cannot express one family drawn and the rest literal.


## Rendered text selection and host find (U06 checkpoint, #296)

`CMarkdownPreviewWndSelection.cpp` owns the native rendered-text interaction.
RenderLine offsets point into one reading-order text index assembled by the
existing bounded layout continuation. Soft wrapping adds no artificial newline;
hard breaks, literal block boundaries and table tabs remain in the index.
Geometry-sorted table paint rows keep their original reading-order offsets.
Reflow retains the selection range; new document admission invalidates it before
worker completion can expose the new generation. Commit publishes lines and
their index together. Index construction is one O(N) pass within the existing
32-row/2-ms slices, with no new worker, timer or paint-time parse.

Mouse drag and Shift-click use measured glyph positions; selection endpoints do
not split a UTF-16 surrogate pair. Ctrl+A selects the rendered text and Ctrl+C /
WM_COPY copy the selected range as CF_UNICODETEXT. A host copy-command callback
owns visible feedback, while a copy sink permits deterministic tests. Cancel,
capture loss, hiding, focus loss and closing end capture explicitly. Closing and
native destruction detach all interaction callbacks and discard the index.

The host owns find chrome and calls FindText; the preview owns case-sensitive or
ordinal-insensitive matching, wrap, selection and reveal. Queries are limited to
1,024 well-formed UTF-16 units with no NUL. Ctrl+F/F3 are routed only when a host
find callback exists. No ordinary Markdown application find integration or full
UI Automation TextPattern is declared by this checkpoint.

Use the platform selection colors: upstream webview pre/index.html and the
Markdown media/markdown.css do not override text selection colors. This is
distinct from the source editor's selection decoration tokens. Existing image,
diagram and rendering limitations remain documented in PARITY.md.

Verify the native SenpReadonlyDocument selection/reflow, mouse cancellation,
find/focus and throwing-copy lifecycle cases plus the Markdown regression
suites. The ReadonlyDocuments dual-capture probe observes real selection and
find-control visibility along with scroll, refresh, size and root visibility.
Keep its unoccluded-screen, gesture-change, noise-floor and cleanup gates intact.
