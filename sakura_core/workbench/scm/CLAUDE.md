# Source Control

Start with the [contract and test map](../../../docs/subsystems/workbench/scm.md#find-the-relevant-scm-contract)
for the affected command, provider or View. Keep its [VS Code divergences](../../../docs/subsystems/workbench/scm.md#divergences)
explicit.

## Provider and native Views

- `GitScmModel` parses. `GitScmPublisher` publishes `vscode.git` / `git` and
  all four groups in one revision. Render only published `ScmProviderState`
  from `SourceControlService`. Without a runtime, use the same `BuildGitPublication`.
- Skip unchanged publications. Failed status retains the last snapshot and
  records a diagnostic. Only success can establish a clean or absent repository.
  Retract on confirmed absence and before probing a different workspace root.
- Match operands by resource URI **and group**. Mixed edits occupy two rows,
  conflicts only Merge Changes. Decorations are keyed by URI. For [diffs](../../../docs/subsystems/workbench/scm.md#opening-a-change),
  compare a working edit against the index when that file also has staged edits.
- `CScmWorkbenchTool` projects Repositories, Changes and Graph in one
  `workbench.view.scm` container. With no provider use the four workspace
  states of `BuildGitScmWelcomeModel` and merge the single Changes header.
- Preserve [paint stability](../../../docs/subsystems/workbench/scm.md#paint-stability-invariants).
  Skip idle list resets, invalidate only affected hover rows and use
  `RelayoutStack` for sibling repaints. Collapse hides the EDIT and button
  while retaining the draft. Commit host layout with the Side Bar title.

## Local Git

- Route SCM invocations through [RunGitLogged](../../../docs/subsystems/workbench/scm.md#git-output-channel).
  Logging is best effort and excludes stdout. [RunGit](../../../docs/subsystems/workbench/scm.md#running-git)
  owns absolute executable resolution, `-C`, disabled prompts, bounded process
  cleanup and typed outcomes. Status and history require `PassiveRepositoryRead`
  with fsmonitor disabled. Reject attempts to override that policy.
- Keep `Git*Commands` independent of HWND. Preserve [commit prompt order](../../../docs/subsystems/workbench/scm.md#commit-commands-and-the-input-box),
  send messages on stdin and clear the draft only on success. [Line staging](../../../docs/subsystems/workbench/scm.md#staging-selected-lines)
  builds the whole index entry, preserving filters and mode.
- [Sync](../../../docs/subsystems/workbench/scm.md#remote-commands) uses fresh remotes
  and integrates before pushing. After auto-stash, block push on conflicts
  or an unreadable index even if Git returned zero.

## Explicit Linux Git authorization (#318 F06, #464)

- [Remote binding](../../../docs/subsystems/workbench/scm.md#linux-remote-source-control-318-g2)
  excludes Windows Git even offline. Fence stale callbacks, reset drafts and
  consent on reconnect, and detach before destroying the borrowed service.
- Keep passive reads isolated. [Native Git](../../../docs/subsystems/workbench/scm.md#explicit-linux-git-authorization-318-f06-464)
  requires a verified snapshot and explicit connection consent. Revalidate
  identity after prompts, confirm repository operations and gate working-file
  writes. Match exact Linux paths and groups. A commit uses staged changes only.
- Refresh affected state even after failed pulls. An uncertain mutation blocks
  further actions until inspection and manual refresh. Never replay it.

## Verification

Use the [focused suites](../../../docs/subsystems/workbench/scm.md#verification) for each
changed command and its registry or context keys. Check actual diff endpoints,
failure retention and native layout. For Linux include `RemoteScmTest` and
`RemoteGitTest`, plus `RemoteGitLiveTest` for transport behavior.
