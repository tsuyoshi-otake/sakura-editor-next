# Tasks

- `CFolderTaskCatalogRegistry` resolves folder overrides and workspace fallbacks per
  canonical folder. Preserve source URI, folder, generation and revision. Reject
  invalid, stale or oversized catalogs atomically. Never assume the first folder.
- Apply platform overrides before launch. Only a single explicit runnable default
  skips the group picker. Revalidate the selected artifact, group and label on
  accept. Cancellation or unsupported capabilities must launch nothing.
- [Execution](../../../docs/subsystems/workbench/tasks.md#execution-boundary)
  belongs to `TaskExecutionService`. Resolve `${workspaceFolder}` once before
  reservation. Quote argument tokens individually, scope environment changes
  to the child and include folder and environment in replay identity. Operation
  IDs use only `[A-Za-z0-9._:-]`. Bound concurrency and deduplicate starts.
- Give each run one terminal instance and one final outcome after process and
  reader quiescence. Closing a live tab cancels the run. Hiding the panel does
  not. Fan out `BeginClose` before waiting against one absolute deadline. The
  outer operation finalizes callback-deferred Stop before runtime shutdown.
- [Problem matchers](../../../docs/subsystems/workbench/tasks.md#problem-matcher-translation)
  accept only exact `$msCompile`, `$gcc` and `$tsc` task references. Attach
  `TaskProblemCollector` before reading, reserve the owner generation at start
  and replace markers after drain, clearing missing resources. Report failures
  to Tasks without changing exit status. Local process bytes stay in Terminal.
- [Linux tasks](../../../docs/subsystems/workbench/tasks.md#linux-tasks-in-a-connected-folder-318-f10)
  require explicit invocation and consent. Recheck binding, epoch, definition,
  revision and file version after confirmation. Confine cwd to the remote root.
  Linux also logs stripped PTY output. Invalid UTF-8 or over 4 MiB of raw input
  must preserve prior markers.

Exercise replay, cancellation, late attachment and real ConPTY exit codes in
`TaskExecutionService` and `TaskTerminalSessionFactoryTest`. Use `RemoteTaskLiveTest`
for both transports and `TerminalToolTest.cpp` for Problems activation.
