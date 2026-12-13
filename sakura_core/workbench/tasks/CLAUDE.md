# Phase 6 Tasks Guidance

## Configuration Ownership

`CTaskConfigurationCatalog` is a pure semantic catalog over one resolved
workspace-artifact Tasks document. It owns no file reads, workspace selection,
terminal, process, problem matcher, or native panel.

- Preserve source URI, generation, and revision from the accepted artifact.
  Reject stale generations/revisions without replacing the last-good catalog.
- Validate and copy a complete bounded catalog before commit. Duplicate labels,
  invalid entries, and oversized input leave the previous catalog intact.
- Shell and Process tasks may be marked runnable only when their unsupported
  capability flags are empty. Custom execution, dependencies, and background
  tracking remain explicit unsupported capabilities until their owners exist.
  Problem matchers are supported only for the exact `$msCompile`, `$gcc`, and
  `$tsc` built-ins that `BuiltinProblemMatchers::Resolve` recognizes; any other
  matcher name or an inline matcher object stays a typed unsupported flag, so
  the task remains non-runnable rather than silently dropping the matcher.
- Multi-root resolution is folder-scoped. Do not silently select the first
  folder or put every folder into one global catalog.
- Keep the accepted artifact's `folderUri` alongside the source URI. Preserve
  templates in the catalog. Apply each task's `windows.command`, `windows.args`
  and `windows.options` overrides before execution. Arguments replace the
  entire base array and environment entries merge by name.
- Build and Test select runnable tasks in the requested group, collapsing
  repeated workspace-file fallbacks by source URI. Only a single explicit
  default bypasses the picker. The accept handler must check the source,
  generation, revision, group selection and label again before launch.
  Cancellation starts nothing. See `FolderTaskCatalogRegistry.*`.

## Execution Boundary

Task execution composes a selected immutable definition with a terminal-session
factory. It must use explicit run IDs, bounded concurrency, replay/deduplication,
and one terminal result for spawn failure, exit, cancellation, forced close,
host loss, and shutdown. Shell policy belongs behind an injectable boundary;
never create a command line by concatenating untrusted arguments.

`TaskExecutionService` resolves `${workspaceFolder}` once, before reserving a
run, in process commands, argument tokens, `options.cwd` and `options.env`
values. An omitted directory uses the owning folder and a relative directory
is resolved against that same folder. Workspace-file tasks have no implicit
folder identity. Explicit folder references with no such identity, unhandled
variables and oversized expansions return `UnsupportedTask` without starting
a session. The operation's replay identity includes folder and environment.
Pass environment overrides to the child only, including shell launches.

PowerShell receives a folder-based executable command such as
`${workspaceFolder}\\build.ps1` as a quoted path after its call operator.
General script interpolation is unsupported because a filesystem path can
contain shell syntax. Use separate argument tokens for folder references in
script invocations. The real ConPTY regression uses a runtime default outside
the workspace and checks the child process's directory, argv and environment.

`ITaskExecutionSession` deliberately splits nonblocking, idempotent
`BeginClose` from `WaitForClose(absoluteDeadline)`. Every wait result, including
timeout, promises that the host and workers are quiescent. Close fanout must use
one shared absolute deadline, fence in-flight startup, and never turn a callback
into an accidental terminal state. A callback-originated service Stop returns
`Deferred`; the safe outer Start/Cancel/Close/completion boundary owns final
Stop publication. External and repeated Stop callers observe the same terminal
result.

Hiding or destroying a panel does not cancel a task. Problem matcher output must
enter `MarkerService` through its own generation/revision adapter, and task
output must enter the terminal or `OutputService` owner rather than a view-local
buffer.

## Problem Matcher Translation

`ProblemMatcherEngine` (`ProblemMatcherEngine.h/.cpp`) is the pure VS Code
`problemMatcher`-shaped translator from captured task output lines to
`workbench::problems::ReplaceMarkersRequest` values. It is a stateless
function-only class, not a service: it owns no file reads, process, HWND,
timer, or thread, and every unsupported matcher shape (an unresolvable
`$name`, `fileLocation: autoDetect`/`search`, an out-of-range capture group, a
non-numeric line/column, an unrecognized severity spelling, malformed UTF-8
output) is a typed terminal `EProblemMatchStatus` rather than a guessed
default or a silently dropped line.

- `BuiltinProblemMatchers::Resolve` covers `$msCompile`, `$gcc`, and `$tsc` by
  exact `$name`. There is no fuzzy or partial-name resolution.
- Multi-pattern (VS Code "multiline") matchers are a small state machine over
  the pattern chain: a completed non-`loop` chain resets to pattern 0; a
  `loop` last pattern keeps its accumulated fields (notably `file`) and keeps
  matching itself, so repeated detail lines under one unchanged header each
  produce a marker; a line that breaks the chain before its last pattern
  resets state and retries that same line against pattern 0 rather than
  silently discarding it.
  `Relative` resolution requires a caller-supplied workspace-root URI and does
  no filesystem access; `Absolute` requires the captured text to already be a
  well-formed absolute Windows/UNC path. Both go through
  `platform::uri::Uri::FromWindowsPath`, never a manual string-to-URI shortcut.
- Recorded divergence: VS Code extends a bare `endColumn` to the end of the
  matched source line by consulting the live document. This adapter has no
  document access, so a pattern that supplies `column` but not `endColumn`
  produces a minimal one-character range (`endColumn = column + 1`) instead.
- This class only translates already-captured text into requests it hands
  back to the caller; it does not call `MarkerService` itself and does not
  read `TaskConfigurationCatalog::problemMatchers` names. Resolving a task's
  configured `problemMatchers` string(s) into a `ProblemMatcherDefinition`
  and feeding live task output through this engine into the runtime-owned
  `MarkerService` is the composition adapter's job — that adapter now exists
  as `TaskProblemCollector` below.

## Tasks → Problems Producer (`TaskProblemCollector.h/.cpp`, #380)

`TaskExecutionService` accepts an optional `TaskRunObserverFactory`. For every
accepted run it asks the factory for an `ITaskRunObserver` and delivers that
run's output bytes plus its exactly-once terminal state. Both terminal session
factories forward the raw stream. The runtime adapter installs the observer
before the first read, independent of the panel's drain and frame timing.
Completion follows reader quiescence, including the last observer callback.

`MakeTaskRunObserverFactory(markers, output, book)` is the production
composition: it declines tasks without a `BuiltinProblemMatchers`-resolvable
`$name`, reports an unresolvable matcher name to the Tasks Output channel, and
otherwise returns an observer that buffers bounded output (4 MiB cap), splits
it into LF-separated UTF-8 lines at the run's terminal transition, invokes
`ProblemMatcherEngine`, and applies each `ReplaceMarkersRequest` through
`MarkerService::Replace` under the matcher owner and the run's generation.

- `CTaskMarkerGenerationBook` mints each run's marker-owner generation at
  observer creation, keyed by a stable owner ID derived from the task source
  URI and label. A delayed terminal callback from an older run therefore can
  never mint a generation newer than an in-flight run's, and
  `MarkerService::Replace`'s own generation fencing rejects any stale write
  that still slips through.
- The book also keeps the last-delivered resource set per owner. On a
  terminal transition the collector computes `changeOne`-equivalent
  replacements for newly reported resources and `remove`-equivalent empty
  replacements for resources the new run no longer reports, matching upstream
  `problemCollectors.ts` semantics: a rerun with zero matches clears the
  prior run's markers rather than leaving them stranded.
- A task with no matchers gets no observer and costs nothing. Matcher-engine
  typed failures (`InvalidUtf8Line`, capacity, and friends) and
  `MarkerService` failures are appended to the `tasks` Output channel as
  diagnostics; they never change the run's terminal result.
- `EnsureTasksOutputChannel`/`AppendTasksOutputLine` own the core `tasks`
  channel (`ownerId: core.tasks`, generation 1, `Output` kind, label
  `Tasks`). The channel is created idempotently and carries task-system
  messages only — configuration errors, unknown matcher names, collector
  failures, and command diagnostics. Task process output never enters this
  channel; it stays in the terminal instance.
- Workspace-root resolution derives the folder URI from a `/.vscode/tasks.json`
  source URI. Workspace-file tasks without a folder root get the typed
  `MissingWorkspaceRoot` failure for `Relative` matchers, matching upstream's
  treatment of an unresolvable `${workspaceFolder}`.

## Verified Checkpoint

`CFolderTaskCatalogRegistry` owns one explicit slot per canonical workspace
folder. It copies all selected Tasks artifacts and service generation/state
through one atomic batch read, applies folder override or workspace fallback per
folder, treats folder reorder as an identity no-op, and never invents a default
or chooses the first folder. A typed catalog rejection retains that slot's
last-good value and remains catalog-local; JSON/schema diagnostics stay with the
artifact source rather than racing global runtime readiness.

`CWorkbenchRuntime` owns the registry and `TaskExecutionService`, exposes them
only while Ready, reconciles known-empty/add/remove/reorder topology, disconnects
artifact notifications before shutdown, and will not publish `Stopped` until
Task Stop has completed. A Task listener that reentrantly requests runtime Stop
observes `Busy`; Task's safe outer boundary completes deferred close/join, and
an external Stop owns final runtime publication.

`CTaskTerminalSessionFactory` is compiled into production composition. Process
launch preserves executable/argv/cwd/size, shell launch uses an injected
PowerShell policy that quotes each argument token, and completion is mapped once
from `CTerminalSession` only after the root process, job descendants, backend,
and workers are quiescent. The deterministic real ConPTY smoke verifies a
nonzero root exit code instead of substituting EOF or a fabricated zero.

The focused checkpoint covers `TaskConfigurationCatalog`,
`FolderTaskCatalogRegistry`, `TaskExecutionService`, the production adapter,
real ConPTY integration, runtime catalog/lifecycle integration, and Terminal
session lifecycle. Keep its exact current count in the goal-loop journal rather
than copying a stale number here.

Other VS Code variables, dependency/background scheduling, provider/
custom executions, presentation policies, and extension Task RPC remain
incomplete. The Tasks → Problems producer above is composed in production:
`CWorkbenchRuntime` injects the collector factory into `TaskExecutionService`
through a lazy output-provider lookup (the provider is composed after the
service, and no run can start before Ready publication). A running task's
output reaches `MarkerService` through `TaskProblemCollector`, so the Problems
view now has a real producer for `$msCompile`/`$gcc`/`$tsc` matchers.

## Task terminals in the panel (#453)

The process runtime creates one `Task`-origin instance per run.
`CreateRuntimeTaskTerminalSessionFactory` returns its identity through
`TaskExecutionService::Start`, including a replay of the same operation.
`CEditWnd::StartWorkbenchTask` binds that identity to `CTerminalTool` before
revealing the Terminal view, so activation can use the existing task tab.
The manager retains completed tabs with their label and exit status. Closing
a live tab requests cancellation. A subsequent run has a distinct instance.
See `../../terminal/CLAUDE.md` for drain ownership during projection changes.

VS Code's default reveal is `always`, with `focus` and `close` off.
`never` leaves the existing selection and panel alone unless focus was
explicitly requested. `silent` reveals failed exits. The native collector
does not yet expose marker severity to terminal presentation, so an error
marker with exit code zero cannot trigger that reveal. Terminal reuse by
`panel`, grouping and clearing are also deferred. The current runtime binds
one immutable task identity and outcome per instance, so reruns get a fresh
tab. `TaskTerminalSessionFactoryTest.cpp` covers late attachment, rerun,
cancellation, a multi-frame tail and a real folder task through ConPTY.

## Linux tasks in a connected folder (#318 F10)

The four Tasks commands opt into a remote executor in a Linux window.
`remote/tasks/RemoteTaskWorkspace` owns the catalog, execution service and
Problems/Output for one connection. `CEditWnd_Remote.cpp` binds the panel,
selection and consent to that instance. A picker from a replaced binding
cannot launch a task, even at the same URI. Only explicit commands read
the folder's single-link regular `.vscode/tasks.json` (up to 1 MiB).
The selected definition, connection epoch, catalog revision and file version
are rechecked after confirmation. This does not freeze invoked scripts or
prevent external writes after validation.

`ETaskExecutionPlatform::Linux` chooses Linux overrides. The remote runtime
factory validates the folder and epoch, expands `${workspaceFolder}`, and
builds argv or a Bash script. A standalone shell command is trusted source.
With arguments each word is quoted separately. Child overrides are case
sensitive, cwd must be inside the root, and no Windows profile, decorator
or automatic start is used. See [PTY contract](../../remote/terminal/CLAUDE.md).
The panel attaches the exact task instance and never creates a shell to
display its output.

`TaskProblemCollector` drains PTY bytes into the Tasks channel even for
runs without matchers. It strips terminal escapes and reports the exit.
A run snapshot can show exit before markers have been delivered. The shared
generation book keeps the old binding's sinks alive through the final
delivery without keeping a window or connection alive. Malformed UTF-8 or
more than 4 MiB of raw input prevents replacing the previous diagnostics.
`MarkerService::ResourceKey` preserves remote case. Matcher paths resolve
against the selected folder, exclude parent traversal and use UTF-16 columns.
`RemoteTaskLiveTest` covers both transports. The native Problems row
activation test lives in `TerminalToolTest.cpp`.

## Native task operation IDs must pass the service validator (2026-11-07)

Symptom: "Run Task", "Run Build Task" (Terminal menu, Command Palette, and
`F_RUN_BUILD_TASK`) did nothing in a folder with a valid `tasks.json`; the
only trace was `workbench command failed.` in debug output.

Root cause: `CEditWnd::NextTaskExecutionOperationId` minted
`sakura.native-task.v1/<pid>/<hwnd>/<seq>`, but
`TaskExecutionService::IsValidOperationId` accepts only `[A-Za-z0-9._:-]`. The
mint's own validity check therefore always failed and `StartWorkbenchTask`
returned `Failed` before reaching the service. This existed since 413a049af.
The separator is now `:`. Any new minting site must be validated against the
service it feeds, not copied from another service's format (`sakura.native-
output.v1/...` is valid for Output, not for Tasks).

Verified 2026-11-07 on x64 Debug with a throwaway profile and a folder whose
`tasks.json` runs `ping -n 20`: before, no `ping.exe` and three
`workbench command failed.`; after, Run Task, Run Build Task, and
`F_RUN_BUILD_TASK` each started one `ping.exe`. The subsequent presentation
work is covered by #453 above.
