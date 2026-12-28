# Native Markdown preview

- Keep `MarkdownParser` independent of UI state. `CMarkdownPreviewWnd` owns
  measurement, painting, scrolling and interaction. Follow [PARITY.md](PARITY.md)
  and diff [the pinned manifest](upstream-parity-manifest.json) for upstream
  changes. Declare support only after measuring the running editor.
- Preserve [command identities](PARITY.md#command-behavior).
  Current-group replacement hides the source and minimap. With only one real
  EditorGroup, return typed unsupported for side-group commands. The Sakura
  sibling pane has its own command, `sakura.toggleMarkdownSiblingPreview`.
  Test each direction of scroll sync independently.
- `CEditWnd` owns [source identity](../../docs/subsystems/markdown.md#linux-input-and-external-assets)
  and revision. Dynamic preview follows the active input. A lock retains the
  exact URI and must never scroll or navigate a different input.
- Enforce [native rendering limits](../../docs/subsystems/markdown.md#svg-and-expression-limits).
  Never execute HTML, scripts or TeX. Use no browser or remote renderer.
  Show literal source for unsupported or oversized math and Mermaid diagrams.
  Validate final local paths and reparse points against approved roots.
- Resolve Linux paths once within the active workspace, without a local
  fallback. Fence reads by session and version, one image at a time, 8 MiB
  each. External images require anonymous, bounded Strict HTTPS. For remote
  documents also require qualified DNS names and reject redirects. Reject
  active SVG content, nested loads and incomplete rasters.
- Keep [one worker](../../docs/subsystems/markdown.md#publication-and-retirement)
  with one active and one latest pending request. Only the UI thread commits
  current generations. Discard stale drag completions on admission. Detach
  callbacks and the HWND sink before retirement. Never decode or join on the UI.
- During [resize](../../docs/subsystems/markdown.md#reflow-and-selection),
  drag changes geometry only. Reflow on width commit in bounded slices,
  finishing exhausted paragraphs before yielding. Publish lines, assets and
  selection index together, retaining the scroll anchor. Use one explicit
  overlay scroll model. Publish after child GDI flush and allow one fenced
  backpressure check per layout, never a paint-driven retry loop.
- Run the Markdown and SENP readonly selection/find suites. Exercise replacement,
  cancellation and stale results. Use `tools/measure-markdown-preview-resize.ps1`
  for visible frames, drag cancellation, scrollbar and cleanup checks.
