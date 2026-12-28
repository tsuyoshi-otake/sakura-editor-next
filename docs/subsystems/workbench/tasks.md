# Task execution, Problems and Output

[Tasks](../../../sakura_core/workbench/tasks/CLAUDE.md) own the run.
[Problems](../../../sakura_core/workbench/problems/CLAUDE.md) and
[Output](../../../sakura_core/workbench/output/CLAUDE.md) accept independent
publications. An exit code alone cannot prove diagnostic delivery.

## Execution boundary

`CFolderTaskCatalogRegistry` reads artifacts and service state in one batch.
Folder reorder keeps the slot identity. Build and Test collapse repeated
workspace-file fallbacks by source URI. A rejected slot retains its last
accepted catalog. Schema diagnostics stay with the artifact source.

On Windows, `windows.args` replaces the list and `options.env` merges by name.
An omitted or relative working directory uses the owning folder. Workspace-file
tasks have no implicit folder. An unresolved variable, missing requested folder
or oversized expansion returns `UnsupportedTask` before starting a session.
PowerShell executes a folder-based executable via `&` and a quoted path.
A folder name can contain shell syntax, so arbitrary script interpolation is
unsupported. Pass folder references in separate argument tokens.

A replay of Start returns the original task instance. Bind it before revealing
the panel. Completed tabs retain exit status and a rerun gets a new tab.
The default reveal is `always` without focus or automatic close. `never` still
honors explicit focus. `silent` reacts to failed exits only because the
collector exposes no marker severity to presentation (#453).

`WaitForClose` guarantees quiescence even on timeout. Fence startup and
include job descendants, backend, workers and the last observer callback.
A reentrant task Stop returns `Deferred`. The safe outer service boundary
finishes close and join. Runtime Stop from a task listener returns `Busy`
and the external caller owns final runtime publication.

## Linux tasks in a connected folder (#318 F10)

`RemoteTaskWorkspace` scopes catalog, execution and sinks to one connection.
Read only a single-link regular `.vscode/tasks.json` up to 1 MiB. A replacement
connection at the same URI invalidates the picker. Confirmation cannot freeze
scripts or prevent external writes after validation.

Apply Linux overrides and case-sensitive environment keys. Bash treats a
standalone command as trusted source. With arguments, quote each word.
Attach the exact task PTY without opening another shell. Resolve matcher paths
within the selected folder, reject parent traversal and preserve resource case.
The generation book retains sinks through the last delivery without retaining
the window or connection. [Remote development](../remote.md) covers transport limits.

## Problem matcher translation

`ProblemMatcherEngine` maps captured lines to requests without I/O. Unsupported
matcher shapes, invalid captures, malformed UTF-8 and unknown severities return
typed failures. For multiline patterns, retry a mismatching line at pattern zero.
A looping final pattern keeps header fields for repeated detail lines.

Absolute paths must be valid Windows or UNC paths. Relative paths require a
workspace root. Convert via `Uri::FromWindowsPath`. A workspace-file task
without a folder yields `MissingWorkspaceRoot` for relative matchers.
The engine cannot inspect live line lengths, so a column without an end
column spans one character instead of extending to the end of the source line.

`CTaskMarkerGenerationBook` keys owners by source URI and label. Compare
each completed run with the last delivered resource set for that owner.
Send an empty replacement for each resource that disappeared, even on a
successful run with zero matches. Exercise an older run completing last.

## Problems navigation and status

`CMarkerNavigationModel` orders by canonical resource URI, then severity and
start (reversed priority for `position`). At initialization expand empty ranges
by the word under the caret. A document without markers uses its insertion
position. Successive moves wrap. Reuse a filtered session only for the same
canonical URI. Switching from all files creates a new session at the old position.
The native editor lacks the VS Code peek widget and its title menu (#382).

`statusbar.currentProblem` requires `problems.showCurrentInStatus`. Show the
first line of the highest priority message containing the caret in this file.
`status.problems` always counts errors and warnings, adding infos when present.
The visibility action forwards `@id:problems.visibility`, but the native settings
dialog lacks a query field. The [session file](../../../sakura_core/workbench/logs/CLAUDE.md)
is a fork-specific snapshot for CLI consumers.

## Output publication

The `tasks` channel belongs to `core.tasks`, generation 1. It carries task
system diagnostics. The Linux collector also forwards stripped PTY text and
exit information, even without matchers. UI notifications may coalesce or drop.
The observation feed bootstraps cursor and snapshot atomically, publishes only
fresh accepted commits and drains them before stop. A gap or mismatch detaches
the candidate permanently. Listener errors and queue drops have separate counters.

`SAKURA_OUTPUT_BACKEND_RUST` alone selects Rust. The MinGW candidate flag
compiles the adapter while C++ retains authority. Release provenance
requires Rust Output and C++ UTF-16. A rollback requires a new build and an
explicit provenance change (#274). Keep failed benchmark gates visible.

Serialize mutations through final success or retained fault. Copy all ABI data.
Invalidate caches before fallible mutation or Stop. Validate snapshot receipts,
revision and dispatcher drop count under lock. Pin the immutable observation
before copying outside the lock. Successful Stop caches the stopped snapshot
and destroys the Rust token once. A failed destroy retains ownership for a
bounded external retry.

## Output view

Rich Edit resets colors to automatic on every font broadcast (#420).
`OutputTextSubclassProc` reapplies both default and existing text formats.
The selector groups `core.*` separately because channel origin lacks a user
category. Log rows omit timestamps because entries lack that field. Adding it
requires the Rust model, ABI, snapshot codec and C++ provider together (#422).
Test the narrow title with a focused filter. A hide/show pair in a deferred
layout can leave focus in a hidden control even if geometry looks correct (#468).
