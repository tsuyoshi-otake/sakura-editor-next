# Linux file operations (#318 G1)

`RemoteFiles` owns the lifetime of UI-thread operations for one
`RemoteSession`. The window polls that session and calls `Shutdown` before
destroying callback targets. A supplied callback completes once. Rejection
can be inline with id zero. No operation retries automatically.

- Paths are decoded, case-sensitive Linux names relative to the selected
  directory. The empty string is the root for stat and list. Never feed
  these paths to Windows file APIs or use a URI as authority. Browsing
  permits listing only. Opening a folder invalidates picker cursors and
  versions even when the transport epoch stays the same.
- The continuation of a directory page can be consumed once. Publish the
  skipped-name count. Treat symlinks as metadata and never activate a
  hard-linked or special file. A read returns bytes only after every
  offset, size, base64 payload, pinned version and final EOF has matched.
  Aggregate buffered transfers are limited to 256 MiB.
- Writes stage at most four uploads. A missing version explicitly means
  create-only. Cancellation before commit waits for abort once the handle
  is available. Commit, rename, mkdir and permanent nonrecursive deletion
  cannot be recalled after submission. On shutdown, staging cleanup can be
  unconfirmed, including a writeBegin racing shutdown.
- Linux rename can atomically publish the staged bytes, but the preceding
  version check cannot exclude another writer between check and rename.
  This is **not** the local filesystem's `ConditionalAtomicReplace`.
  Do not register this service as a provider of that capability. Never
  downgrade a caller requiring that guarantee. Existing remote files need
  explicit handling of optimistic-write semantics by their owner.
- A missing commit response or malformed publication acknowledgement
  produces `outcome_unknown`. The service fences affected paths across
  reconnects during its lifetime. A later stat or read, including a
  confirmed missing file, permits a new decision. Keep editor changes
  until reconciled with the observed content. No replay is scheduled.
  An explicit Explorer refresh calls InspectUnconfirmed to stat the
  current workspace's uncertain endpoints one at a time. Another refresh
  cannot start a second pass concurrently. A failed stat preserves its
  fence and stops that pass. No mutation is submitted by this path.
  Versions, cursors and staging handles are ephemeral and never persisted.

The fixture in `src/test/cpp/tests1/remote/RemoteFilesTest.cpp` drives
the real session worker over a scripted transport. Linux filesystem,
permissions and race behavior belong to the agent tests and live checks.
