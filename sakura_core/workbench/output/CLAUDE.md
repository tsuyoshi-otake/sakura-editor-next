# Output

- `CWorkbenchRuntime` selects one HWND-free `IOutputService` before Ready and
  keeps it alive through Stop. MSVC defaults to Rust, MinGW to C++. Never
  switch providers, dual-write or fall back on failure. Candidates only observe.
  Keep Output independent of UTF-16 and SIMD. See [provider lifecycle and release rules](../../../docs/subsystems/workbench/tasks.md#output-publication).
- Channel mutations fence older generations atomically. Dispose only the exact owner generation.
  Honor revision checks and stable operation IDs. Exact replay returns the
  previous result. Changed input under the same ID conflicts.
- Bound all retained state, payloads and queues. Keep typed Log entries distinct
  from Output text. Truncate at UTF-8 boundaries and saturate drop counters.
  Only Log channels have [session log files](../logs/CLAUDE.md).
- Keep the handle returned by `Observe` for the subscription lifetime. An
  empty handle means rejection. Dropping it disconnects future acquisitions.
  A callback already acquired may finish. Handles can outlive the provider.
- Deliver notifications outside locks and contain listener exceptions. External
  Stop drains callbacks. The outer delivery boundary finalizes reentrant Stop.
  Never destroy the service in a callback. Terminal Stop rejects new work.
- Channel selection and visibility come from snapshots. Each fresh Show reveals
  even an already visible channel and honors `preserveFocus`. Only the user
  command `workbench.action.output.toggleOutput` toggles the view.
- The [Output body](../../../docs/subsystems/workbench/tasks.md#output-view)
  restores the editor font, wrapping, 20 DIP margin, palette and highlights
  after any `WM_SETFONT`. Preserve selection and scroll. When the title runs
  out of room, move the existing filter to the body once per layout batch.

Run `OutputServiceProviderConformance.*` for both toolchains. Exercise
`BottomPanelComposite.Output*` across font, tab, width and DPI changes.
