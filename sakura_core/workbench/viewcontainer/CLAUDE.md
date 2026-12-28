# Native ViewContainers and Views

- `ViewContainerPagePool` mounts one page per container. The Part hosts it.
  Group Views only with a product-owned `factoryForContainer`. Reject missing or
  mixed providers and unsupported transfers across owner cohorts.
- Stage real hidden bodies, allocations and revision checks in `PrepareBatch`.
  Commit catalog and page candidates through non-throwing swaps. Reject stale,
  foreign or reused batches. Never expose HWNDs or callbacks to packages.
- Validate all Views before applying committed layout. Retain each body, size
  and collapse state across moves and hiding. Undo failed reparenting. Close
  the generation if rollback fails. A fatal body error calls `projectionFailed`
  without destroying the caller inside its callback.
- On removal, check the exact owner, block reentry, invalidate pending additions
  and revoke factories before native cleanup. Detach callbacks before destroying
  bodies. Revoke header UI Automation providers at `WM_DESTROY`.
- Use shared `ViewPaneChrome` and `ViewPaneLayout`. Preserve minimum heights,
  scroll overflow and bound the stack to 64 panes. Restore sizes from snapshots.
  Keep durable writes, polling and host I/O outside this layer.
- Lay out hidden pages before showing. Use `SWP_NOCOPYBITS` and reserve repaint
  during workbench projection. Each Side Bar buffers title and body together.
  Internal gestures publish one synchronous frame after layout, including
  `RequestOutlineExpanded`. Recheck retained Outline colors after theme resets.

See [repaint and accessibility details](../../../docs/subsystems/workbench.md#view-presentation).
After the solution build, run `SenpViewContainer`, `ViewPaneStackLayout`,
page/layout, SCM and `CustomUiAutomationProvider` suites. Use
`tools/verify-senp-view-rendering.ps1` with a same-geometry redraw noise floor.
Capture both themes throughout switches, checking title and body independently.
For Outline use `tools/rendering/measure-frame-coherence.ps1 -Gesture OutlineToggle -ActivityBarPage Explorer -PresentedScreenOnly`.
