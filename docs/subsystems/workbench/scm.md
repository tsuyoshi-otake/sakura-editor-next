# Source Control

[SCM ownership and rules](../../../sakura_core/workbench/scm/CLAUDE.md)

## Find the Relevant SCM Contract

| Change | Model or boundary | Focused suites |
| --- | --- | --- |
| Discovery, welcome, init and clone | `GitCommandRunner`, `GitInitCloneCommands` | `GitCommandRunner`, `GitInitCloneCommands`, `GitInitCloneCommandRegistry` |
| Groups, status and history | `GitScmPublisher`, `SourceControlService`, `GitHistoryModel` | `GitScmModel`, `GitScmPublisher`, `GitHistoryModel` |
| Menus and layout | `GitScmMenus`, `CScmWorkbenchTool` | `GitScmMenus`, `GitSourceControlView`, `ScmViewStackLayout` |
| Branch, commit and sync | Corresponding `Git*Commands.h` | `GitBranchCommands`, `GitCommitCommands`, `GitSyncCommands`, `GitAutoStashIntegration` |
| Resource operations | `GitDiffModel`, `GitLineStaging` | `GitStageCommands`, `ApiCommandArguments`, `GitDiffModel`, `GitLineStaging` |

## Divergences

- The native stack exposes only Changes as a selectable View. Registering
  Repositories and Graph independently requires hidden-by-default and
  history-provider conditions. Size and collapse reset with the window.
  Keep the repository and branch visible even with one provider so users
  can identify the commit target. Preserve narrow-row actions in overflow.
- Both status items share `status.scm` because customization uses one stable
  visibility ID. Show the first provider's commands only. Read-only remote
  checks run at invocation, so the periodic tooltip may still offer a push.
  The separate GitHub visibility entry recognizes github.com `origin` only.
  A failed probe yields Unknown. Run only a signature-verified `gh.exe`.
- Graph refresh reads at most 50 commits. It lacks incremental loading,
  a commit-detail input and a ref filter. Pull and Push target HEAD. Refresh
  updates the whole repository. Only copy actions target the selected commit.
  Copy the full message (`%B`). Branch actions against HEAD would affect the
  wrong ref. Use the default lane colors with at least 3:1 contrast because
  the palette lacks `scmGraph.foreground1` through `foreground5`.
- Local Git commands requiring a repository use `gitOpenRepositoryCount`.
  The native context lacks `git.enabled`, `git.missing` and an operation queue.
  Bounded synchronous calls can block the UI. Status messages and task dialogs
  supply feedback where the host lacks a notification producer. Omit choices
  that require writing settings or mementos the command cannot persist.

### Welcome, init and clone

`git.init` and `git.clone` require `workbenchReady`. Preserve the arguments
from `SetWelcomeWorkspaceState` even when two buttons have the same label.

| Workspace without a provider | Welcome actions in order |
| --- | --- |
| Empty | `vscode.openFolder`, `git.cloneRecursive` |
| Folder | `git.init` with `[true]` to skip the picker |
| Workspace with folders | `git.init` with a picker |
| Workspace without folders | `workbench.action.addRootFolder` |

Only a proven `GitUnavailable` replaces these with an installation guide.
Without a folder, probe on opening or explicit refresh. A pending probe or
launch failure cannot establish absence. The native welcome uses a localized
Details button because it cannot execute inline Markdown or reload the window.

Clone uses a URL input and folder browser. Refuse non-empty targets because
there is no safe overwrite flow. Init reports `OfferToOpen` to its caller.
The home-directory prompt checks a string prefix, which can include sibling
paths. Never use it as a containment or authorization check.

### Resource identity and menus

- Group order is merge, index, workingTree, untracked. Only workingTree stays
  visible when empty with the default policy. Provider counts include both
  rows of mixed edits. Decorations count files and select one status per URI.
- Select the target before showing a menu. Copy its operand or commit ID
  before `TrackPopupMenu` can pump a refresh. An unowned resource, unknown
  group or missing operand gets no Git menu. Group commands derive their
  own operands. The native list supports one selection.
- A merge conflict opens the working file. There is no three-way editor.
  Staging returns `UnsupportedMergeConflict`. A command callback reports
  registry recognition, so a handled failure must never trigger a fallback.
- Use stable ref identities through checkout filtering. For a remote head,
  look up the matching upstream in `refs/heads` and switch to its local branch
  or create a tracking branch. A direct checkout would detach HEAD. Failed
  listing closes the flow. Empty branch input cancels it.

### Paint Stability Invariants

Test a failed command that changes the diagnostic height without a later
worker refresh. Verify the EDIT actually hides on collapse and retains its
draft on reopen. Compare the visible sidebar with its redraw before forcing
an extra invalidation. Direct toggles repaint siblings synchronously, while
host layout defers repaint until the Side Bar title is ready. Keep native
scroll state even with overlay scrollbars.

## Running git

Opening a repository cannot rely on Workspace Trust here. Passive status,
history and origin probes disable repository-configured fsmonitor commands.
Explicit user operations retain normal Git configuration. Exclude empty
and relative PATH entries and inherit only standard stream handles. Start
the process inside its kill-on-close job. Write stdin concurrently with
output draining so large commit messages cannot deadlock. Preserve timeout,
cancellation, output limit and launch failure separately from a Git exit.

### Git Output Channel

Mirror effective arguments including `-C` in the provider's Git Log channel.
Find an existing channel by owner, kind and ID in the output snapshot before
creating one. Operation IDs expire from the replay cache. Snapshot the sink
with each worker request and detach it on close. A logging failure must
leave the command result intact.

## Commit Commands and the Input Box

- Resolve `--absolute-git-dir` for linked worktrees and submodules. Reject
  rebase in progress before prompting because this route cannot continue it.
- Prompt for unsaved documents, smart commit, empty commit, bypassing hooks
  and message, in that order. Only this process's document can be offered
  for saving. Re-add a saved document only if it was staged. Stage-all covers
  the current worktree, including files added since the last refresh.
- Keep input in SCM because the host cannot service `core.editor`. Success
  clears to empty without loading a template. Clamp maximum lines to at least
  the effective minimum. The commit button requires changes. For Commit & Push
  or Commit & Sync, run the second command only after a successful commit.
- Undo reads the message first and keeps changes staged with a soft reset.
  An initial commit has no parent and needs the separate first-commit path.

## Opening a Change

Parse [API arguments](../../../sakura_core/workbench/commands/ApiCommandArguments.h)
and resolve the ordered endpoints. Two real sides use `vscode.diff`. A single
openable endpoint uses `vscode.open`. Reject foreign or unreadable endpoints.
An empty ref denotes the index. An absent ref denotes the working file.

### Diff divergences

Local range staging owns one transient `CDiffSurface` and needs an empty
group. Remote comparisons use independent read-only tabs. Opening a `git:`
URI alone reads a fresh bounded snapshot. Never substitute working bytes.
The local model aligns whole changed regions and pads the shorter side at
the end. Its edit-distance limit sets `hitTimeout` and marks the view
truncated. Both sides share UTF-8 decoding with a bytewise Latin-1 fallback.
GDI uses precomposited washes and a hatch for absent lines. Selection wins
over those fills, and High Contrast suppresses the washes.

### Staging Selected Lines

Re-read both sides and reject a stale or truncated comparison. Staging needs
a working-file right side. Unstaging requires HEAD against index. Union
overlapping selections to avoid dropping selected lines. Convert half-open
diff ranges through `ToGitLineChanges` to preserve insertion/deletion sentinels.
A final-line deletion also removes the preceding terminator. Reject encoding
loss. Pass `--path` to `hash-object` for clean filters and preserve the mode
from HEAD or index. Refresh both endpoints and clear selection after success.
Retract a comparison that no longer resolves.

## Remote Commands

Local pull and sync resolve `git.autoStash` per folder. Git 2.27 and later
own the temporary stash through [the native option](https://github.com/microsoft/vscode/blob/b0c938524/extensions/git/src/git.ts#L2612-L2619).
For older or unidentified versions with auto-stash enabled and tracked edits,
stop and require a manual stash or a Git upgrade.
Popping the top stash can consume another writer's entry. Check restoration
diagnostics and the index before pushing. A missing remote or detached HEAD
ends the operation without publishing. There is no remote publisher registry.

## Linux remote Source Control (#318 G2)

A non-null `SetRemoteSource` binding at epoch zero means offline. Only a null
binding returns to local mode. Gate even repository-independent commands like
init and clone. Coalesce status reads and reject invalid `vscode-remote` URIs.
The isolated status and patch projection omits hooks and repository config,
so results can differ from a native Git invocation.

### Explicit Linux Git authorization (#318 F06, #464)

- On WSL and SSH, name the workspace and disclose that native Git can execute
  configuration, hooks and credential helpers. Recheck session, account,
  machine and root. Bind pull and sync confirmation to the branch, upstream
  and auto-stash setting. Allow fast-forward only unless rebase was explicit.
- Stage or unstage one exact resource or a complete numbered hunk. Check the
  hunk bytes against the current patch. History, submodules and worktrees have
  bounded reports. They supply no Graph or submodule/worktree management.
- `git.openHEADFile` resolves the selected group's left side, which can be
  the index. [gitCompare](../../../sakura_core/remote/agent/PROTOCOL.md#explicit-native-git-authorization-318-f06-464)
  reads both endpoints unless an open working document supplies its unsaved
  bytes. Discard replies after a change of input, edit or connection. Reopening
  refreshes that ordered pair. No automatic refresh or range staging applies.

## Git file decorations

For each URI the last group wins in index, untracked, workingTree, merge
order. Skip non-file URIs. Deleted statuses never propagate to ancestors.
No ignore query or submodule provider exists for badges. Republish the full
table on setting changes without invoking Git. See [Explorer rendering](explorer.md#git-file-decorations-on-a-row-2026-08-20-229).

## Verification

Use the suites in the map with the [test execution rules](../../../src/test/CLAUDE.md).
Include `WorkbenchCommandRegistry`, `WorkbenchContextKeyService` and
`WorkbenchWhenClauseEvaluator` for command changes. Check both decoded texts
for mixed edits. In a disposable sync fixture assert exact stash IDs, working
bytes and an unchanged remote ref after restore conflicts. For Linux, repeat
with case-distinct paths, unsaved local text and a reconnect during a prompt.
