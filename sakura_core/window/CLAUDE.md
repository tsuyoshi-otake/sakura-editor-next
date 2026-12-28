# Native window adapters

- `CEditWnd` and child HWNDs project workbench state and forward gestures. Commit
  the model first. Apply [one validated snapshot](../../docs/subsystems/window.md#projection-and-lifetime)
  across both side bars and the Panel. On failure keep the last good projection.
  Never infer layout from peers in `OnSize2` or restore it from `CShareData`.
  Transfer focus explicitly after bounds exist. Hiding a host preserves services.
- Subscribe before first layout. Post through HWND-only gates and re-read state
  on the UI thread. Close gates, revoke SENP authority
  and release command callbacks before their targets. Never rediscover packages
  or refresh accounts on each timer tick. Failed cleanup needs an explicit owner.
- Keep one host per page. A Part toggle never moves a ViewContainer. Vertical
  active-icon clicks may hide the Side Bar, horizontal clicks focus it.
  `workbench.view.*` only reveals. Accounts and Manage are global actions.
  Use `BuildWorkbenchConfigurationTarget` for settings, including single folders.
- Route [stable commands](../../docs/subsystems/window.md#activation-and-command-routing)
  before the empty-editor gate. Disabled, unsupported, failed and context errors
  are terminal. Do not restore retired Workspace Trust surfaces or load gates.
- For recovery and load,
  validate the exact Core input ID. Complete persistence only after activation
  and projection both succeed. Distinguish failures and retain the backup.
  Close a retained last tab in place through the working-copy coordinator.
  Preserve close vetoes and separate exit and workspace-replacement paths.
- Set the tab position before [measuring breadcrumbs](../../docs/subsystems/window.md#frame-and-panel-geometry). Maximizing the Panel hides
  every editor surface together. Restore on actual input or document change.
  Persist the model's clamped sash extent. Use `SWP_NOCOPYBITS` for Panel moves.
  [Redraw once synchronously](../../docs/subsystems/window.md#repaint-diagnostics)
  on geometry commit via `RedrawWorkbenchFrameForCommittedLayout`. Startup owns
  its own single frame. Paint the entire custom title in one blit.
- Preserve the system frame on three edges and reapply the theme border at
  show and theme changes. Keep [visible menu geometry](../../docs/subsystems/window.md#menus-and-accessibility), hit tests, keyboard and
  UI Automation in sync. Localize names in all three resources.
- Never set `WS_EX_COMPOSITED`
  or `SBARS_SIZEGRIP` on the status bar. The former starves sibling paints.
  Save and restore the DC around owner drawing. Preserve [Sakura-only IDs](../../docs/subsystems/window.md#status-entries) for
  character codes, recording and repository visibility. Never guess visibility.
- Exercise `src/test/integration/panel-editor-order.ps1`, the affected native
  suites and the root dual-capture protocol. Check immediate and settled frames,
  idle update regions, DPI changes and Light theme status text.
