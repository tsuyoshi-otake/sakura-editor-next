# Problems and markers

- Runtime-owned `MarkerService` owns diagnostics, URI identity, deterministic
  snapshots and notifications. `CEditWnd` projects them on the UI thread.
  [Task collectors](../tasks/CLAUDE.md), the status bar and [problems.json](../logs/CLAUDE.md)
  consume or publish through the service. None owns a second marker store.
- Fence each stable owner with a nonzero generation, including after deletion.
  Replace a collection/resource atomically. Empty means delete. Repeated
  absence succeeds. Dispose only the exact generation. Invalid, stale,
  oversized or revision-conflicting changes leave the snapshot intact.
- Keep the result of `Observe` or transfer its registration with `Take`.
  Releasing it detaches future batches and is safe after provider shutdown.
  Already acquired batches finish in registration order.
- Bound retained owners, markers, payloads, subscriptions and queued notifications.
  Commit under lock and deliver after unlocking. Contain listener faults.
  External Stop drains callbacks. The outer delivery boundary finalizes
  callback-deferred Stop. Never destroy the service inside its callback.
  Terminal Stop clears state and rejects further mutations.
- Preserve the URI and full zero-based, half-open UTF-16 range. Activation via
  `OpenDocumentAtMarkerPosition` lands the caret at the range start. Use
  `MarkerPositionAdapter` with real line contents. Clamp drifted positions,
  back up out of surrogate pairs and leave tab expansion to layout.
- `CMarkerNavigationModel` excludes hints, sorts by URI then configured order,
  and resets its index only on content change. `CEditWnd` owns session changes
  between all-files and same-file commands. No inline peek widget is available.

Check stale producer delivery, empty reruns, reentrant Stop, out-of-range and
surrogate positions, wraparound and [status projections](../../../docs/subsystems/workbench/tasks.md#problems-navigation-and-status)
with markers in multiple files.
