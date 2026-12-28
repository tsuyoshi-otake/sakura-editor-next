# Markdown preview implementation notes

[Renderer rules](../../sakura_core/markdown/CLAUDE.md) · [Compatibility and tests](../../sakura_core/markdown/PARITY.md)

## Linux input and external assets

`ParseOptions::remoteDocumentPath` is a decoded, workspace-relative POSIX name.
Interpret a leading slash from the workspace root and normalize dot segments.
Reject drive paths, foreign authorities and root escapes. Never decode twice.
Only the UI polls `RemoteFiles`. Retire the per-render `RemoteMarkdownImages`
bridge on replacement or disconnect. A reused native document can represent
a different Linux URI. Recheck the source binding before activating a link.

Strict HTTPS rejects user-info, insecure redirects, invalid TLS and non-images.
Cap time, redirects, encoded bytes, pixels, count and cache bytes. Linux input
adds a host check with an alphabetic DNS suffix. Reject IP literals, localhost
names and all redirects. This name check does not pin resolved addresses.

### SVG and expression limits

- Before LunaSVG, reject scripts, DTDs, entities, `foreignObject`, nested images,
  data payloads and external href or CSS references. Bound input, elements,
  dimensions and decoded pixels.
- Stage the complete SVG text overlay. Charge mask clearing and compositing
  against a shared 16,777,216-pixel budget using clipped glyph rectangles.
  Limit overlays to 256 runs, 4,096 UTF-8 bytes per run and 4,096 UTF-16 units
  total. Reject the whole raster on cancellation, overrun or failure.
- [Math](../tex.md) places ink relative to a common baseline. Cap one expression
  at 1,024 UTF-16 units, 256 atoms and depth 12, and layout at 65,536 units.
  Keep expression text selectable. Reject macro expansion and file lookup.
- `MermaidDiagram` accepts graph/flowchart with TD/TB, BT, LR or RL directions.
  Keep measurement injected. Break back edges, rank by longest path and insert
  virtual waypoints before barycentre ordering. Map axes last. Refuse oversized
  diagrams and semantic directives such as `subgraph`, `click` and `style`
  instead of silently dropping content.

## Publication and retirement

- `QueuePreparedDocument` admits an I/O-free immutable SENP producer. Capture
  values or shared immutable payloads only. The optional UI callback cannot
  throw or outlive its observer. Preparation signals model commit. Viewport
  snapshots report the separately scheduled reflow.
- Keep worker-prepared bitmaps alive across staging and visible generations.
  Failed posting releases the completion and records `Failed`. A rejected
  deferred frame must notify preparation failure. On close, clear pending
  values and let the pre-admitted retirement service join the worker.
- After layout, a submitted frame can still miss presentation. Check once at
  100 ms for `Backpressured` on the same visible surface, lifetime, device
  and layout. A single invalidation can recover it. Exercise
  `MarkdownPreviewSurfaceAdapter.ChildPaintPublishesNewDocumentWithoutAnotherParentLayout`.

## Reflow and selection

- A height change updates the viewport only. Never reflow hidden content at
  zero width. Defer swaps, font/DPI and image changes during a drag. Resolve
  capture loss, Escape, `WM_CANCELMODE` and destruction explicitly.
- Stage at most two blocks per slice and 32 rows or 2 ms inside a block.
  Retain the cursor, bound GDI probes and scan forward only. A new request
  cancels staging and reuses the posted wake. A one-row budget reproduces
  `MarkdownPreviewSurfaceAdapter.SliceBoundaryDoesNotInsertAnEmptyRowBeforeALink`.
- Restore the source-line, ordinal and intra-line anchor. User scroll cancels
  a pending reveal. Reflow preserves selection, new input clears it on admission.
- Build one reading-order text index during layout. Preserve hard breaks and
  table tabs across geometry sorting. Soft wraps add no newline. Hit testing
  must respect UTF-16 pairs. Use system selection colors and `CF_UNICODETEXT`.
- The host owns find controls. Route Ctrl+F/F3 only with a host callback.
  `FindText` accepts at most 1,024 valid UTF-16 units without NUL. Check
  ordinal matching, wrap, reveal, cancellation and failing copy callbacks
  with the SENP readonly document tests.
