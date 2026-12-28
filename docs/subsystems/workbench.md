# Workbench integration notes

[Workbench rules](../../sakura_core/workbench/CLAUDE.md) · [Editor and working copies](workbench/editor.md)

## Profiles and settings

`WorkbenchBootstrapContext` checks both profiles against the same authority ID
and generation. The Default profile still uses the legacy Control root to keep
existing settings reachable. Named and transient profiles use opaque IDs.
`workbench.layout` is profile-shared Machine state. A PID cannot serve as a
durable window identity. Capture the storage revision before window destruction
and save before the Control adapter stops.

`IWorkbenchRuntime::WriteSetting` serializes versioned writes with advisory
watch reloads. Keep the folder watch alive when `.vscode` disappears so a
rescan can restore the member watch. Scope task and launch sources per folder.

## Command surfaces

| Command | Native behavior |
| --- | --- |
| `vscode.open`, `vscode.diff` | URI strings cross the wire. For conflicts, omitted `override` and explicit `false` differ. Linux Git checks each endpoint's authority, path and workspace. |
| Explorer file operations | New File and New Folder use the context menu. Rename, Trash and Delete add keys. Copy Path, Copy Relative Path and Reveal also have palette entries. |
| `workbench.action.terminal.join`, `.unsplit` | Palette only in the registry. The terminal owns its tab menu. Without a notification service, Join returns warnings as `NotApplicable` detail. |
| `workbench.action.toggleMaximizedPanel` | Reveal a hidden Panel before maximizing. No default chord. Moving the Panel would require checking alignment. |
| `ChannelShown` | Show Output without toggling an already visible Panel off. |

## Activity Bar and scrolling

Compact top and bottom bars belong to the individual Side Bars. Accounts and
Manage move to the custom title bar. Reserve a full `additionalComposites.action`
slot on overflow. Keep the selected container visible when two slots fit. Use
displayed indices for painting, keyboard and accessibility, but count all pinned
visible containers for drag gaps, including those in the menu.

`CInputBoxGeometry` centers single-line edits using the selected font.
`COverlayScrollbar` reads the model owned by its consumer. A TreeView supplies
scroll metadata without walking rows during paint. A LISTBOX uses
`ListBoxOverlayScrolling` with whole rows and explicit wheel forwarding because
hiding the bar drops wheel messages. Markdown supplies pixel bounds. Editor
scrollbar HWNDs stay hidden as models, with overlays covering the full gutter.
The shared control lacks VS Code's fade and middle-button autoscroll (#311).

## View presentation

`ViewPaneChrome` shares the 22 DIP header with SCM. Lazily created action slots
may have null HWNDs. Owner-drawn buttons fill the item, so handle
`WM_ERASEBKGND` to prevent a flash of the default brush. At header destruction,
invalidate the provider, reject further `WM_GETOBJECT` and call
`UiaReturnRawElementProvider(hwnd, 0, 0, nullptr)` to clear Windows' event map.

Projecting Outline through `SetOutlineExpanded` reserves repaint for the frame.
A header gesture through `RequestOutlineExpanded` owns the redraw itself.
Paint uncovered page areas on both `WM_PAINT` and `WM_PRINTCLIENT`. Exercise
Explorer → Search → Explorer in Light, then resize. The retained tree can lose
its theme even when the palette is unchanged.

## SENP owner projection

Declarations outlive runtime replacements. `CSenpOwnerPublicationHub` preflights
catalog and page revisions before allocation-free swaps. The runtime binding
commit changes authority only. Pump replaces native children and starts visible
requests. Fence the predecessor by runtime identity even when IDs and generations
match. A title action follows the current binding and cannot activate a stopped
runtime. Inline item actions belong to each new Tree provider.

Derived tools can change operation ID. Route results by preserved owner and
request generations using the original admitted context. The native target
owns cancellation and broker cleanup. Defer reentrant close until drain returns.
A failed join requires the window to retain the composition for explicit close.
Exclude every claimant of a duplicate package ID. Structural conflict retains
an enabled prior registration only in the same workspace and account scope.

## Account discovery

Resolve `gh.exe` and require `VerifyGitHubCliTrust` before launch. Run the fixed
`gh auth status --json hosts` through `RunBoundedProcess` with empty stdin,
noninteractive settings, no `GH_DEBUG` and a 64 KiB stderr limit. GitHub Views
consume the Control account diagnostic without launching a second probe.

## Sakura Projects contribution

`sakura.view.projects` groups Catalog (`sakura.projects`) and Sessions
(`sakura.agentSessions`) on one page. Switching from Projects keeps it visible
because the switch happens in place (#405). Other folder-open routes reveal
Explorer. Move projects by identity with all children. Opening a project never
reorders it. Discover worktrees read-only, one Git process at a time, giving
each Project a slot before considering extra roots.

For a saved WSL or SSH folder, **Open in New Window** keeps the original
document and its edits in place. The parent starts a suspended editor with
`-PROJECTWINDOW` and registers the active profile ID and saved project
identity with Control before resuming it. The command line carries neither
the Linux path nor credentials. `CControlProjectLaunchBroker` binds that
one-use selection to the observed parent and child processes for 15 seconds.
The child must select that profile and find one exact match in a freshly
loaded catalog. `ReceiveRemoteProjectWindow` reuses the normal connection
checks before updating Recent. Missing, expired or ambiguous selections
fail the launch. Cover the handoff with `ControlProjectLaunchBrokerTest.cpp`,
`ControlProjectLaunchRpcTest.cpp` and the catalog cases in `ProjectsTest.cpp`.

`AgentSessionDiscovery` reads only. Reject relative home overrides, reparse
points, sub-agent rollouts and IDs outside `[A-Za-z0-9][A-Za-z0-9_-]{0,127}`.
Resolve Devin through PATH only. One worker catches up with late session files
at 5 s intervals doubling to 60 s, at most 12 attempts while active. Cancel and
clear on folder change. Join on close.

`AgentSessionStoreOperations` owns rename and delete. Refuse both for running
Claude Code sessions. Confirm permanent CLI deletion for Codex and Devin.
Claude Code and Pi use the Recycle Bin. Reject shell metacharacters in npm shim
paths. Pin/archive state stays in Sakura's profile, outside agent storage.

### Agent session restore (#406 Phase 2, fork extension)

`sakura.projects.restoreAgentSessions` defaults on. Disabling it in application
or profile settings stops recording and automatic restore. A workspace cannot
override this choice. `AgentSessionRestoreService` stores `workbench.projects` /
`agentSessionRestore` separately from the catalog.

- Record before detaching the outgoing terminal projection. Claim each session
  once, preferring a verified live record, then a resumed ID, then an unclaimed
  same-provider session active since process start. If a complete listing lacks
  the live ID, leave it unresolved. Codex and Pi lack verified live records.
- Verify Claude's PID and process creation time. Devin's child holds the lock,
  which can survive exit. Ignore locks written before process creation. Run
  discovery concurrently within one 1500 ms deadline. Keep completed answers,
  infer nothing from a timed-out provider and recheck at restore.
- Restore once per workspace identity with one semantic root. Discard stale
  results after a switch. Skip reattached agents. Consume a dispatched record
  to prevent double resume, accepting loss if the editor crashes before close.
- Schema 2 adds split layout. Schema 1 or missing layout means one group per
  session. Reject malformed trees and preserve undecodable records. Bound a
  record to 64 KiB and 64 folders, each with up to eight sessions and eight
  shells. Drop missing leaves and shell-only groups. Preserve surviving weights.
- Install groups together. Only the first session can reuse an untouched shell
  at its first prompt. Other shell leaves start fresh without replaying input.
  Count failed leaves and retain the rest. Cover these cases in
  `AgentSessionRestoreTest.cpp` and `AgentSessionHistoryTest.cpp`.
