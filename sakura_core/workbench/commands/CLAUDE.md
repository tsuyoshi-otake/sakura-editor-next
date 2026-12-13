# Phase 5 Command and Context Guidance

## Stable Authority

- `WorkbenchCommandRegistry` is the window-local authority for stable command
  descriptors, surface bindings, enablement, and executor selection. Menus,
  keybindings, Activity Bar items, the Command Palette, watermark actions, and
  extension requests must resolve to the same command ID before execution.
- `WorkbenchContextKeyService` owns the merged context snapshot. Core
  `workbench.*` keys are projected only from authoritative Workbench state;
  extension overlays are owner/generation scoped and cannot overwrite the core
  namespace.
- Keep this directory independent of `HWND`, `CEditWnd`, generated legacy
  function enums, and extension transports. The native composition root may
  bind executors and integer compatibility aliases, but the pure registry does
  not dispatch legacy commands itself.

## Remote window authority (#318)

`WorkbenchContextKeyService` reserves VS Code's `remoteName` key. A local
projection supplies the upstream default empty string. A WSL or SSH window
supplies `wsl` or `ssh-remote` throughout its connection lifecycle. Losing
connectivity cannot authorize local operations.

- The live `SearchRegisteredCommandPalette` receives a context snapshot and
  evaluates the same `whenClause` used at dispatch. A context-free call lists
  the full registered inventory. Executing a selection always evaluates a
  current snapshot again, including after the user switched connections.
- Local workspace descriptors, recent files, local creation and debug
  adapters require `!remoteName`. Direct stable IDs and native aliases use
  the same checks. Remote tasks and SCM have their own connection gates.
- `workbench.action.files.openFile` (Ctrl+O) and the Open File alias
  require `remoteOpenFile` on WSL and SSH, including in an empty editor.
  Reject path operands. The [Linux Open File picker](../../remote/editor/CLAUDE.md#open-file-within-the-connected-workspace)
  owns selection. Never fall through to the Windows executor on cancellation,
  denial or disconnect. See `WorkbenchCommandRegistry.LinuxOpenFile*`.
- `workbench.action.files.saveAs` and its alias are available on a remote
  connection only with the explicit `remoteSaveAs` executor. It uses the
  [Linux picker and save contract](../../remote/editor/CLAUDE.md#save-as-within-the-connected-workspace).
  Cancellation or failure cannot invoke the Windows executor. Cover both
  executor configurations with `WorkbenchCommandRegistry.LinuxSaveAs*`.
- Opening a folder, saving and reverting, refreshing and collapsing Explorer,
  and rearranging existing terminals remain host-routed. `git.refresh` can
  request the first remote SCM snapshot before the provider has published
  any repository. Terminal profile creation is outside this registry.
- `WorkbenchCommandRegistry.RemoteNameScopesLocalExecutorsAndTheLivePaletteTogether`
  exercises both remote names and switching back to a local context.

## API Commands and Their Argument Lists

VS Code's *API commands* (`workbench/api/common/apiCommands.ts`) are a distinct
kind of command and must be registered as one.

- Upstream registers `vscode.diff` and `vscode.open` in `CommandsRegistry` only:
  no `MenuRegistry` contribution, no category, and no keybinding. They therefore
  carry **no surface bindings** here — no Command Palette slot, no menu, no
  Activity Bar entry. Windows handlers for `vscode.open`, `vscode.diff`
  and `vscode.openFolder` require `workbenchReady && !remoteName`.
  `remoteVscodeOpen` and `remoteVscodeDiff` are independent opt-in handlers
  for `vscode.open` and `vscode.diff`. WSL and SSH route those arguments
  exclusively to the active Linux Git provider, which checks the path,
  authority and workspace boundary for every endpoint. `git.openChange`
  takes the selected resource from the current authorized SCM publication.
  A synchronous success acknowledges submission. The remote session delivers
  the terminal read result on the UI thread, as it does for a patch. A command an
  extension calls is not a command a user finds, and giving one a palette slot
  upstream does not have would invent a surface.
- They belong to the workbench, not to a feature, so they are registered in
  `RegisterBuiltinCommands` rather than in a feature batch such as
  `RegisterGitCommands`. A Git command that *calls* an API command
  (`git.openChange`) stays in the feature batch with the feature's own `when`
  clause.
- `ApiCommandArguments.h/.cpp` owns the argument lists. Upstream passes real
  `URI` objects because its caller and its handler share a process; here the
  argument list is a wire payload, so the string form is what crosses. That is
  the same string an extension would pass, which is the point of registering the
  API command at all.
- The builders and parsers are symmetric and the parsers fail closed on anything
  malformed, over-long, or carrying a member the command does not define. An
  absent trailing argument (`title`, `label`, `options`) is not malformed —
  upstream declares those optional. A bound on string length exists so a hostile
  payload cannot make a decoder allocate without limit; it is not a statement
  about how long a real path may be.
- An optional argument's *absence* is preserved rather than flattened to a
  default. `TextDocumentShowOptions.override` is `std::optional<bool>` because
  the built-in Git provider passes `false` for a both-modified conflict and
  leaves it undefined otherwise, and those are different requests even where
  this product currently routes both the same way.

## Explorer Resource Commands

`RegisterExplorerCommands` registers upstream's eight resource-scoped Explorer
file-operation commands (`explorer.newFile`, `explorer.newFolder`,
`renameFile`, `moveFileToTrash`, `deleteFile`, `copyFilePath`,
`copyRelativeFilePath`, `revealFileInOS`) as one atomic feature batch.

- **Surface shapes come from upstream, not from symmetry.** Upstream gives
  these commands three distinct shapes: `explorer.newFile`/`explorer.newFolder`
  are context-menu-only (no default keybinding, no Command Palette entry);
  `renameFile`/`moveFileToTrash`/`deleteFile` add a keybinding (F2, Delete,
  Shift+Delete) but still no palette entry; `copyFilePath`/
  `copyRelativeFilePath`/`revealFileInOS` have menu, keybinding, and palette.
  `EExplorerCommandSurfaces` encodes exactly those three shapes so a new
  command must pick one deliberately.
- **Recorded simplification — palette retitle.** The registry carries one
  title per command, so the palette slot reuses the context-menu title.
  Upstream retitles two of them in the Command Palette: `copyFilePath` appears
  there as "Copy Path of Active File" and `copyRelativeFilePath` as
  "Copy Relative Path of Active File" (category File), while their menu
  titles stay "Copy Path" / "Copy Relative Path". Until the descriptor model
  supports per-surface titles, the menu title is the one registered here. This
  is a known divergence, not an accident; remove it by adding per-surface
  titles, not by renaming the menu entries.
- **Resource scope.** Upstream gates these commands on Explorer focus and
  visibility keys such as `filesExplorerFocus`, which the native provider
  does not publish yet. The eight Windows resource handlers use
  `workbenchReady && !remoteName`. The four Files title actions resolve
  their targets in the active Explorer projection. Its New File and New
  Folder actions create exclusively through the connected provider (#462).
- **`moveFileToTrash` and `deleteFile` are two commands.** Upstream registers
  trash deletion and permanent deletion as separate command IDs, so this
  registry does too — never one executor reading a "permanent" flag.
- `ExplorerCommandIds.h` carries the eight IDs as shared `constexpr` constants
  for surfaces that name these commands (the Explorer context-menu model is the
  first). `RegisterExplorerCommands` still registers its own literals; the
  menu-model test resolves every emitted ID against the registered batch, which
  is the drift guard until the registration site adopts the constants.
- `ExplorerCommandArguments.h/.cpp` owns the wire payload: a one-element JSON
  array carrying the resource URI. Upstream's multi-select second argument is
  deliberately not part of the contract, and the parser rejects it rather than
  accepting-and-ignoring; the Explorer surface divergence record lives with
  the Explorer UI's own guidance.

## Terminal Commands

`RegisterTerminalCommands` atomically registers `workbench.action.terminal.unsplit`
("Terminal: Unsplit Terminal") and `workbench.action.terminal.join`
("Terminal: Join Terminals...") with Command Palette surfaces only. Upstream's
`registerTerminalAction` defaults to `f1 = true` and the Terminal category;
Join has no menu entry, while Unsplit's tab-menu entry is the terminal tool's
native menu. The two Join warnings surface as the command's `NotApplicable`
detail because this fork has no notification service. `joinActiveTab` remains
absent until the terminal list supports multi-selection.

## Stateful Operations

`workbench.action.toggleMaximizedPanel` follows VS Code's
`browser/parts/panel/panelActions.ts`: palette and Panel-title action, no default
shortcut, and reveal-then-maximize when the Panel is hidden. The currently
supported Panel is bottom/center aligned, so upstream's alignment precondition
is always satisfied; introducing Panel movement must project that precondition.
The Keybinding surface carries only a native function-code alias for the
existing user-assigned shortcut editor, not a default chord. The host executor
owns layout and returns a typed failure if the reveal cannot commit.

- Registration is atomic, revisioned, bounded, and conflict checked across
  command IDs and surface slots. Owner disposal removes exactly one matching
  generation.
- Evaluate `when` and enablement clauses against one immutable context snapshot.
  Malformed or unsupported expressions fail closed.
- Every execution terminates as `Succeeded`, `NotApplicable`, `Disabled`,
  `UnknownCommand`, `Unsupported`, or `Failed`. Once a stable command is found,
  its terminal failure must not fall through to a different legacy action.
- Native executor callbacks mutate the Workbench model first, project a
  validated current snapshot, and refresh the core context projection. Never
  pre-commit a second visibility, active-view, focus, or layout truth in an
  HWND-owning control.

## Verified Checkpoint (2026-07-31)

`workbench.action.toggleSidebarVisibility`, `workbench.view.explorer`,
`workbench.actions.view.problems`, and
`workbench.action.output.toggleOutput` are registered with real native
executors. Explorer Command Palette and Activity Bar reveal routes converge on
`workbench.view.explorer`. The title-bar control, View menu, and `Ctrl+B`
keybinding converge on `workbench.action.toggleSidebarVisibility`; Menu and
Keybinding retain `F_TOGGLE_LEFT_EXPLORER` only as the integer compatibility
alias after the source/high bits have been preserved by the native dispatcher.
Problems and Output are Command Palette/Menu/Keybinding commands, not Activity
Bar commands.

Output also has a distinct native show-only route
(`ExecuteShowOutputCommand`, reached through a `ChannelShown` service
notification); it must not toggle an already visible panel off.

The focused command/context/catalog cohort passes 19/19 and the integrated
profile/runtime/command cohort passes 79/79. The Command Palette UI and
extension-host command contribution bridge are not yet complete consumers of
this registry, so this checkpoint is a verified spine rather than complete
command compatibility.

## Default keybindings follow VS Code (owner decision, 2026-10-24, #379)

Where a VS Code default chord collides with a legacy Sakura assignment, the
VS Code chord wins — the same precedent that bound `Ctrl+B` to
`workbench.action.toggleSidebarVisibility` above. Each key lands with the
phase that implements its command, and the displaced function keeps its
command but loses the default chord in `func/CKeyBind.cpp`:

| Chord | VS Code command | Displaced legacy default (`func/CKeyBind.cpp`) | Phase |
| --- | --- | --- | --- |
| `Ctrl+Shift+B` | `workbench.action.tasks.build` | — (unbound) | #380 |
| `Ctrl+Shift+M` | `workbench.actions.view.problems` | `F_RECKEYMACRO` ('M' row) | #381 |
| `F8` | `editor.action.marker.nextInFiles` | `F_COPY` | #382 |
| `Shift+F8` | `editor.action.marker.prevInFiles` | `F_COPY_CRLF` | #382 |
| `Alt+F8` | `editor.action.marker.next` | `F_CODECNV_UTF82SJIS` | #382 |
| `Shift+Alt+F8` | `editor.action.marker.prev` | `F_CODECNV_SJIS2UTF8` | #382 |
| `Ctrl+Shift+U` | `workbench.action.output.toggleOutput` | `F_LineDeleteToStart` ('U' row) | #383 |

As of #383 every row above is landed: the table describes the current
`func/CKeyBind.cpp` assignments, and each displaced legacy function keeps its
command but no longer owns the default chord. A future phase that cannot take
its chord records the reason here instead of silently keeping the legacy
default.
