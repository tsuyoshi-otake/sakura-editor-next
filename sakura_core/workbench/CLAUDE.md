# Workbench

Keep models independent of HWNDs, legacy editor objects and extension transport.
Use the owning subdirectory's guide for each feature.

- Validate the [Control authority and selected profile](../../docs/subsystems/workbench.md#profiles-and-settings) together. Use the former for
  IPC and storage, the latter for Settings. Never infer workspace roots from a
  document, terminal or first folder.
- `CEditApp` starts `CWorkbenchRuntime` before creating the window and destroys the
  window before stopping it. The runtime owns Settings writes and watches. Gate
  writes, stop writeback, join watchers and drain callbacks before reporting `Stopped`.
- The [editor group](editor/CLAUDE.md) can be empty. Resolve every surface through
  the same [command IDs and context](commands/CLAUDE.md). Keep unsupported actions typed.
- [Layout](layout/CLAUDE.md) owns visibility, activation, focus, order, extent and placement.
  Commit against the expected revision first. Project a validated snapshot on the
  UI thread, focus after layout and restore prior state on rejection. Restore before
  window creation. Save changed state once on orderly shutdown through Control.
- Use `WorkbenchIds`. Each [ViewContainer](viewcontainer/CLAUDE.md) has one location.
  Outline belongs to Explorer. `MoveContainer` moves all page windows together.
  The Secondary Side Bar starts empty. Hiding a page preserves its services.
- [Activity Bar](../../docs/subsystems/workbench.md#activity-bar-and-scrolling) overflow preserves pinned order. Reject unsupported `hidden`.
  Share `CInputBoxGeometry` and `COverlayScrollbar` across views.
- [SENP](../../docs/subsystems/workbench.md#senp-owner-projection) polls before Pump. Never activate during paint. Fence requests and
  cleanup by exact owner and generation. Stop runtimes before removing declarations.
- [Projects](../../docs/subsystems/workbench.md#sakura-projects-contribution) provides profile navigation. `WorkspaceContext` and SCM retain
  workspace and repository authority. Load before writing. Never escalate a
  failed Recycle Bin operation to permanent deletion.
- [Account discovery](../../docs/subsystems/workbench.md#account-discovery) requires publisher verification before bounded `gh` execution.
  An unknown account generation cannot establish sign-out.

Exercise the affected model and native projection together. Include stale revisions,
owner replacement, failed commits and shutdown. Capture visible layout transitions.
