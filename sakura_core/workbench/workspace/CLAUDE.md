# Workspace artifacts

- `CWorkspaceArtifactDocumentService` retains complete JSONC for Tasks and Launch.
  These snapshots never enter effective Settings. Preserve unrelated members.
  Only a matching canonical folder overrides the workspace-file member.
- Apply immutable reads by generation and per-source revision. Reject stale,
  oversized or invalid sources, including duplicate keys, without losing good
  content. Start a new generation on topology changes. Stop clears listeners
  and documents and rejects new work.
- `CWorkspaceArtifactDocumentSourceController` alone uses `IFileService`. Read
  the optional `.code-workspace` and up to 64 folders' `.vscode/tasks.json`
  and `launch.json`. Only `NotFound` removes a source and restores fallback.
  Keep read failures distinct.
- Watch each folder and its `.vscode` directory. Deduplicate changes with a
  bounded debounce. On overflow or disposal replace handles without growing the
  worker pool. Deliver diagnostic callbacks only after updating the service.
- `CWorkbenchRuntime` reconciles topology after Settings changes. Deduplicate
  unchanged roots. `TasksForFolders` selects all slots in request order under
  one lock. Never publish an empty topology after rejection.
- On shutdown close listener admission, exclude concurrent Start, cancel watches
  and transfer workers to `WorkerRetirementService` before stopping shared services.
  Expose pending and final retirement. Never join on the UI thread or stop the
  controller from its own reload callback.
- Test fallback, invalid reload, empty workspaces, folder reorder, watch
  replacement, atomic task selection and terminal Stop.
