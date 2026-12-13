/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "sakura_rc.h"
#include "workbench/commands/WorkbenchContextKeyService.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workbench::commands {

inline constexpr std::size_t kMaxWorkbenchCommandIdLength = 160;
inline constexpr std::size_t kMaxWorkbenchCommandExpressionLength = 1'024;

//! Built-in presentation metadata refers to the shared resource identifiers
//! declared in `sakura_rc.h`; the registry never loads language resources.
[[nodiscard]] std::uint32_t ResolveBuiltinWorkbenchCommandTitleResourceId(std::string_view commandId) noexcept;

enum class EWorkbenchCommandSurface : std::uint8_t {
	CommandPalette,
	Menu,
	ActivityBar,
	Keybinding,
	//! Actions contributed to a View's title toolbar (VS Code's MenuId.ViewTitle).
	ViewTitle,
};

//! `legacyFunctionCode` is an integer compatibility alias, never an EFunctionCode dependency.
struct WorkbenchCommandSurfaceBinding {
	EWorkbenchCommandSurface surface = EWorkbenchCommandSurface::CommandPalette;
	std::string slotId;
	std::optional<std::int32_t> legacyFunctionCode;
	[[nodiscard]] bool operator==(const WorkbenchCommandSurfaceBinding&) const noexcept = default;
};

enum class EWorkbenchCommandExecutorTarget : std::uint8_t {
	None,
	Layout,
	Editor,
	Terminal,
	Debug,
	LegacyNative,
};

struct WorkbenchCommandDescriptor {
	std::string id;
	std::string title;
	WorkbenchCommandOwner owner;
	std::string whenClause;
	std::string enablementClause;
	EWorkbenchCommandExecutorTarget executorTarget = EWorkbenchCommandExecutorTarget::None;
	std::vector<WorkbenchCommandSurfaceBinding> surfaceBindings;
	//! Resource identifier owned by the presentation layer; zero means no built-in resource.
	//! The registry never loads this resource, which keeps it independent of UI language state.
	std::uint32_t titleResourceId = 0;
};

enum class EWorkbenchCommandExecutionStatus : std::uint8_t {
	Succeeded,
	NotApplicable,
	Disabled,
	UnknownCommand,
	Unsupported,
	Failed,
};

struct WorkbenchCommandExecutionResult {
	EWorkbenchCommandExecutionStatus status = EWorkbenchCommandExecutionStatus::Failed;
	std::string detail;

	[[nodiscard]] bool Succeeded() const noexcept { return status == EWorkbenchCommandExecutionStatus::Succeeded; }
};

using WorkbenchCommandExecutor = std::function<WorkbenchCommandExecutionResult()>;

/*!
	@brief An executor that receives the invocation's arguments payload.

	VS Code commands take arguments (`Command.arguments`), and a resource-scoped
	one is meaningless without them: `git.stage` must know *which* rows of *which*
	group it was asked to stage. An argument-less executor cannot express that, so
	this is an additive second executor shape rather than a change to the one
	above - the existing argument-less commands neither need nor gain a payload.

	The payload is opaque to the registry. Its shape is a contract between the
	surface that publishes the command's arguments and the executor the
	composition root binds, exactly as in VS Code.
*/
using WorkbenchCommandArgumentExecutor =
	std::function<WorkbenchCommandExecutionResult(std::string_view argumentsJson)>;

//! Optional bindings supplied by the native composition root. Empty executors remain explicitly Unsupported.
struct WorkbenchBuiltinCommandExecutors {
	WorkbenchCommandExecutor showCommands;
	WorkbenchCommandExecutor openSettings;
	WorkbenchCommandExecutor openFolder;
	WorkbenchCommandExecutor newUntitledFile;
	WorkbenchCommandExecutor newWindow;
	WorkbenchCommandExecutor openFile;
	//! Present the connected provider's picker, with no caller-supplied path.
	WorkbenchCommandExecutor remoteOpenFile;
	WorkbenchCommandExecutor openWorkspace;
	WorkbenchCommandExecutor openRecent;
	WorkbenchCommandExecutor clearRecentFiles;
	WorkbenchCommandExecutor addRootFolder;
	WorkbenchCommandExecutor saveWorkspaceAs;
	WorkbenchCommandExecutor duplicateWorkspaceInNewWindow;
	WorkbenchCommandExecutor save;
	WorkbenchCommandExecutor saveAs;
	//! Explicit Linux workspace picker for the active editor. No URI or path
	//! arguments. Absence keeps Save As local-only on every command surface.
	WorkbenchCommandExecutor remoteSaveAs;
	WorkbenchCommandExecutor saveAll;
	WorkbenchCommandExecutor revert;
	WorkbenchCommandExecutor closeActiveEditor;
	WorkbenchCommandExecutor closeFolder;
	WorkbenchCommandExecutor closeWindow;
	WorkbenchCommandExecutor quit;
	WorkbenchCommandExecutor openGlobalKeybindings;
	WorkbenchCommandExecutor toggleSidebarVisibility;
	WorkbenchCommandExecutor toggleMaximizedPanel;
	WorkbenchCommandExecutor activityBarLocationDefault;
	WorkbenchCommandExecutor activityBarLocationTop;
	WorkbenchCommandExecutor activityBarLocationBottom;
	WorkbenchCommandExecutor showExplorer;
	WorkbenchCommandExecutor showExtensions;
	WorkbenchCommandExecutor showProblems;
	WorkbenchCommandExecutor toggleOutput;
	WorkbenchCommandExecutor remoteMenu;
	//! One native session owner dispatches the exact registered debug command ID.
	std::function<WorkbenchCommandExecutionResult(std::string_view commandId)> debugCommand;
	WorkbenchCommandExecutor selectTheme;
	WorkbenchCommandExecutor showNotifications;
	WorkbenchCommandExecutor hideNotifications;
	WorkbenchCommandExecutor toggleStatusbarVisibility;
	WorkbenchCommandExecutor texBuild;
	WorkbenchCommandExecutor texView;
	WorkbenchCommandExecutor markdownShowPreview;
	WorkbenchCommandExecutor markdownShowPreviewToSide;
	WorkbenchCommandExecutor markdownShowLockedPreviewToSide;
	WorkbenchCommandExecutor markdownShowSource;
	WorkbenchCommandExecutor markdownShowPreviewSecuritySelector;
	WorkbenchCommandExecutor markdownPreviewRefresh;
	WorkbenchCommandExecutor markdownPreviewToggleLock;
	WorkbenchCommandExecutor markdownReopenAsPreview;
	WorkbenchCommandExecutor markdownReopenAsSource;
	WorkbenchCommandExecutor markdownTogglePreview;
	//! VS Code's own **API commands** (`workbench/api/common/apiCommands.ts`).
	//! They exist so that any contributor - the built-in Git provider included -
	//! can open a comparison, a resource, or the native folder picker without
	//! knowing which workbench service will serve it. Upstream registers them through `CommandsRegistry` with no
	//! `MenuRegistry` contribution, so they carry no surface binding here either:
	//! they are callable, never listed. The comparison and resource commands take
	//! arguments. `vscode.openFolder` accepts the empty invocation contributed by
	//! the SCM ViewWelcome and lets the native handler reject unsupported URI
	//! payloads explicitly.
	WorkbenchCommandArgumentExecutor vscodeDiff;
	WorkbenchCommandArgumentExecutor vscodeOpen;
	WorkbenchCommandArgumentExecutor vscodeOpenFolder;
	//! Optional authority-specific handler. Local open remains disabled remotely.
	WorkbenchCommandArgumentExecutor remoteVscodeOpen;
	WorkbenchCommandArgumentExecutor remoteVscodeDiff;
};

/*!
	@brief Executors for the built-in Git provider's branch commands.

	Kept separate from `WorkbenchBuiltinCommandExecutors` because they belong to
	one provider rather than to the workbench shell, and because upstream ships
	them from the `vscode.git` extension rather than from the workbench itself.
	A command left empty here still registers and still resolves, but executes as
	`Unsupported` - the sanctioned typed boundary.
*/
struct WorkbenchGitCommandExecutors {
	WorkbenchCommandExecutor checkout;
	WorkbenchCommandExecutor checkoutDetached;
	WorkbenchCommandExecutor branch;
	WorkbenchCommandExecutor branchFrom;
	//! Repository-creation-scoped: unlike every other member of this struct,
	//! `git.init`, `git.clone`, and `git.cloneRecursive` are the commands upstream still offers
	//! when **no** repository is open at all - their entire purpose is to
	//! create the state every other Git command requires. `git.init` carries
	//! the `skipFolderPrompt` boolean the built-in provider's `viewsWelcome`
	//! button passes (`git.init true`) as its argument payload; both clone
	//! commands take no argument, exactly like their upstream zero-parameter handlers.
	WorkbenchCommandArgumentExecutor init;
	WorkbenchCommandExecutor clone;
	WorkbenchCommandExecutor cloneRecursive;
	//! Resource-scoped: upstream declares these on `scm/resourceState/context`
	//! and passes the selected `SourceControlResourceState` values as arguments.
	//! Which rows, and which group each row came from, is the whole operand.
	WorkbenchCommandArgumentExecutor stage;
	WorkbenchCommandArgumentExecutor unstage;
	WorkbenchCommandArgumentExecutor clean;
	//! `git.openChange`. Resource-scoped like the three above, and for the same
	//! reason: the operand is one row, and which group that row came from decides
	//! whether the comparison is HEAD-against-index or index-against-working-tree.
	WorkbenchCommandArgumentExecutor openChange;
	//! Group-scoped: upstream declares these on `scm/resourceGroup/context`, and
	//! their handlers take only the repository. The group is implied by the
	//! command, so they need no payload.
	WorkbenchCommandExecutor stageAll;
	WorkbenchCommandExecutor unstageAll;
	WorkbenchCommandExecutor cleanAll;
	//! Repository-scoped: upstream's `commitWithAnyInput` reads the message off
	//! its own SCM input box, while the action button optionally carries one
	//! post-commit command (`["git.push"]` or `["git.sync"]`).
	WorkbenchCommandArgumentExecutor commit;
	WorkbenchCommandExecutor commitAmend;
	WorkbenchCommandExecutor undoCommit;
	//! Diff-editor-scoped: upstream's handlers take no operand at all. They read
	//! the active diff editor and its current selections, so the operand is the
	//! editor state at the moment of invocation rather than anything a caller
	//! could pass.
	WorkbenchCommandExecutor stageSelectedRanges;
	WorkbenchCommandExecutor unstageSelectedRanges;
	//! Remote-scoped: upstream's `fetch`, `pull`, `push`, `sync`, and `publish`
	//! handlers take only the repository. Which remote, which branch, and whether
	//! to rebase come from the repository's own HEAD/upstream state or from a
	//! Quick Pick, never from a caller's payload. The rebase and prune variants
	//! are separate commands upstream, so they are separate executors here rather
	//! than one executor reading a flag a caller invented.
	WorkbenchCommandExecutor fetch;
	WorkbenchCommandExecutor fetchPrune;
	WorkbenchCommandExecutor fetchAll;
	WorkbenchCommandExecutor pull;
	WorkbenchCommandExecutor pullRebase;
	WorkbenchCommandExecutor push;
	WorkbenchCommandExecutor sync;
	WorkbenchCommandExecutor syncRebase;
	WorkbenchCommandExecutor publish;
	//! Repository-scoped, and the two `scm/title` actions that are not about a
	//! resource at all: `git.refresh` re-reads the repository's status, and
	//! `git.showOutput` reveals the Git output channel. Upstream's handlers take
	//! the repository and nothing else, so neither carries a payload.
	WorkbenchCommandExecutor refresh;
	WorkbenchCommandExecutor showOutput;
	//! History-item-scoped: upstream's `scm/historyItem/context` copy commands
	//! receive the clicked commit. The payload is that commit's id, built by
	//! `BuildGitHistoryItemArguments`; the message itself is looked up in the
	//! history the view already holds rather than carried across the boundary.
	WorkbenchCommandArgumentExecutor copyCommitId;
	WorkbenchCommandArgumentExecutor copyCommitMessage;
	//! Optional Linux provider. The current SCM selection is its only operand.
	std::function<WorkbenchCommandExecutionResult(std::string_view)> remoteGit;
};

/*!
	@brief Executors for the Explorer's file-operation commands.

	Kept separate from `WorkbenchBuiltinCommandExecutors` because these belong
	to the Files Explorer feature (`workbench/contrib/files`) rather than to the
	workbench shell. A command left empty here still registers and still
	resolves, but executes as `Unsupported` - the sanctioned typed boundary.

	Every member is resource-scoped and therefore an argument executor: upstream
	passes the selected Explorer resource (`explorer.newFile`'s target folder,
	`renameFile`'s file, `copyFilePath`'s file, ...) as the command argument,
	and without it the command has no operand. The payload is the single-URI
	list `ExplorerCommandArguments.h` defines. Upstream additionally passes a
	multi-select list as a second argument to `moveFileToTrash`/`deleteFile`/
	`copyFilePath`; this native Explorer has no multi-select yet, so that second
	argument is deliberately absent from the payload contract rather than
	accepted and ignored.
*/
struct WorkbenchExplorerCommandExecutors {
	//! View-title actions use the current Explorer selection/root and carry no
	//! serialized resource payload.  The native Explorer resolves that operand.
	WorkbenchCommandExecutor createFileFromExplorer;
	WorkbenchCommandExecutor createFolderFromExplorer;
	WorkbenchCommandExecutor refreshFilesExplorer;
	WorkbenchCommandExecutor collapseExplorerFolders;
	//! `explorer.newFile` / `explorer.newFolder`. The resource is the directory
	//! the new entry is created in.
	WorkbenchCommandArgumentExecutor newFile;
	WorkbenchCommandArgumentExecutor newFolder;
	//! `renameFile` (F2). The resource is the entry being renamed; the new name
	//! comes from the Explorer's inline input, exactly as upstream's handler
	//! reads it from the tree's rename box rather than from the argument list.
	WorkbenchCommandArgumentExecutor renameFile;
	//! `moveFileToTrash` (Delete) and `deleteFile` (Shift+Delete). Two distinct
	//! upstream commands, never one executor reading a flag: "Delete" moves to
	//! the recycle bin and "Delete Permanently" does not.
	WorkbenchCommandArgumentExecutor moveFileToTrash;
	WorkbenchCommandArgumentExecutor deleteFile;
	WorkbenchCommandArgumentExecutor copyFilePath;
	WorkbenchCommandArgumentExecutor copyRelativeFilePath;
	//! `revealFileInOS`, upstream's native-window command whose label is
	//! platform-selected; on Windows it is "Reveal in File Explorer".
	WorkbenchCommandArgumentExecutor revealFileInOS;
};

/*!
	@brief Executors for the update surfaces.

	Upstream splits the same four operations across two command families: the
	Command Palette actions in `update.contribution.ts`
	(`update.checkForUpdate`, `update.downloadUpdate`, `update.installUpdate`,
	`update.restartToUpdate`, `update.showUpdateInfo`) and the gear menu's
	`7_update` group in `update.ts` (`update.check`, `update.downloadNow`,
	`update.install`, `update.restart`). Both families call the same
	`IUpdateService` methods, so one executor is bound to both members of each
	pair rather than two callbacks that could drift apart.

	The four progress entries (`update.checking`, `update.downloading`,
	`update.updating`, `update.cancelling`) take no executor at all: upstream
	registers them with `precondition: false`, so they are labels showing what
	the update is doing, not actions. They register with an enablement clause of
	`false` and terminate as `Disabled`, never as `Unsupported`, because being
	unavailable *right now* is different from not being implemented.
*/
struct WorkbenchUpdateCommandExecutors {
	WorkbenchCommandExecutor checkForUpdates;
	WorkbenchCommandExecutor downloadUpdate;
	WorkbenchCommandExecutor applyUpdate;
	WorkbenchCommandExecutor quitAndInstall;
	WorkbenchCommandExecutor showUpdateInfo;
};

/*!
	@brief Executors for the Tasks workbench commands.

	Upstream registers `workbench.action.tasks.runTask`,
	`workbench.action.tasks.build`, `workbench.action.tasks.test`, and
	`workbench.action.tasks.showLog` in `abstractTaskService.ts` and contributes
	`runTask` and `build` to the Terminal menu in `task.contribution.ts`. Only
	`build` carries a default upstream keybinding (`Ctrl+Shift+B`); the others
	register without one, so only `build`'s Keybinding surface carries the
	integer compatibility alias the native keybinding table dispatches.
	Upstream's run handlers accept an optional task payload; this native
	composition resolves the operand itself (quick pick for `runTask`, the
	default `build`/`test` group task for the group commands), so the executors
	take no argument.
*/
struct WorkbenchTaskCommandExecutors {
	WorkbenchCommandExecutor runTask;
	WorkbenchCommandExecutor build;
	WorkbenchCommandExecutor test;
	WorkbenchCommandExecutor showLog;
	//! Only a host with a Linux task implementation may opt into remote dispatch.
	std::function<WorkbenchCommandExecutionResult(std::string_view)> remoteTask;
};

struct WorkbenchTerminalCommandExecutors {
	WorkbenchCommandExecutor unsplit;
	WorkbenchCommandExecutor join;
};

/*!
	@brief Executors for the Problems view's `problems.action.*` family and its
	view-scoped `workbench.actions.*` commands.

	Upstream registers these in `markers.contribution.ts`: the marker commands
	are `KeybindingsRegistry` rules plus `MenuId.ProblemsPanelContext` entries,
	the filter toggles live in the view's `viewFilterSubmenu`, Collapse All and
	the view-mode pair live in `MenuId.ViewTitle`, and the two palette
	message-layout commands are ordinary `Action2`s. A command left empty here
	still registers and still resolves, but executes as `Unsupported` - the
	sanctioned typed boundary for commands whose service (quick fixes, the
	files-exclude store, table view mode) does not exist in this fork.

	Upstream's Enter/Ctrl+Enter/Ctrl+C/Escape chords are view-focus-scoped
	keybindings the native Problems page handles in its own message pump; the
	registry keeps the command IDs so the panel, menus, and palette converge on
	one executor instead of a parallel action table.
*/
struct WorkbenchProblemsViewCommandExecutors {
	//! `problems.action.open` (Enter) and `problems.action.openToSide` (Ctrl+Enter).
	WorkbenchCommandExecutor open;
	WorkbenchCommandExecutor openToSide;
	//! `problems.action.copy` / `problems.action.copyMessage` /
	//! `problems.action.copyRelatedInformationMessage` context commands.
	WorkbenchCommandExecutor copy;
	WorkbenchCommandExecutor copyMessage;
	WorkbenchCommandExecutor copyRelatedInformationMessage;
	//! `problems.action.clearFilterText` (Escape in the filter) /
	//! `problems.action.focusFilter` (Ctrl+F) /
	//! `problems.action.focusProblemsFromFilter` (Ctrl+Down in the filter).
	WorkbenchCommandExecutor clearFilterText;
	WorkbenchCommandExecutor focusFilter;
	WorkbenchCommandExecutor focusProblemsFromFilter;
	//! Palette-only message layout pair.
	WorkbenchCommandExecutor showMultilineMessage;
	WorkbenchCommandExecutor showSinglelineMessage;
	//! `problems.action.showQuickFixes` - unsupported without a fix service.
	WorkbenchCommandExecutor showQuickFixes;
	//! The viewFilterSubmenu severity/scope toggles.
	WorkbenchCommandExecutor toggleErrors;
	WorkbenchCommandExecutor toggleWarnings;
	WorkbenchCommandExecutor toggleInfos;
	WorkbenchCommandExecutor toggleActiveFile;
	//! `...toggleExcludedFiles` - unsupported without a files-exclude store.
	WorkbenchCommandExecutor toggleExcludedFiles;
	//! `MenuId.ViewTitle`: collapseAll and the viewAsTree/viewAsTable pair.
	WorkbenchCommandExecutor collapseAll;
	WorkbenchCommandExecutor viewAsTree;
	WorkbenchCommandExecutor viewAsTable;
	//! `workbench.actions.view.toggleProblems` (status bar + palette) and
	//! `workbench.action.showErrorsWarnings` (keybinding-registered opener).
	WorkbenchCommandExecutor toggleProblems;
	WorkbenchCommandExecutor showErrorsWarnings;
	//! `editor.action.marker.nextInFiles`/`prevInFiles` (Go menu + palette +
	//! F8/Shift+F8) and `editor.action.marker.next`/`prev` (palette +
	//! Alt+F8/Shift+Alt+F8) from upstream `gotoError.ts`.
	WorkbenchCommandExecutor markerNextInFiles;
	WorkbenchCommandExecutor markerPrevInFiles;
	WorkbenchCommandExecutor markerNext;
	WorkbenchCommandExecutor markerPrev;
};

/*!
	@brief Executors for the Output view's title actions and channel commands.

	Upstream registers these in `output.contribution.ts`: the `MenuId.ViewTitle`
	actions are `workbench.output.action.clearOutput`,
	`workbench.output.action.toggleAutoScroll` (icon and tooltip flip with
	`outputScrollLock`), `workbench.action.openActiveLogOutputFile`, and
	`workbench.action.saveActiveLogOutputAs` inside the `...` submenu, while
	`workbench.action.showOutputChannels` is a palette command that opens the
	grouped channel quick pick. `workbench.actions.workbench.panel.output.clearFilterText`
	is a keybinding-only ViewAction upstream (Escape in the filter). A command
	left empty still registers and still resolves, but executes as `Unsupported`
	- the sanctioned typed boundary for capabilities (file-backed log output)
	this fork has not landed.
*/
struct WorkbenchOutputViewCommandExecutors {
	//! `MenuId.ViewTitle` group `navigation` and `MenuId.CommandPalette`:
	//! clear the active channel.
	WorkbenchCommandExecutor clearOutput;
	//! `MenuId.ViewTitle`: lock/unlock scroll, tooltips `Turn Auto Scrolling
	//! Off`/`Turn Auto Scrolling On` by `outputScrollLock` state.
	WorkbenchCommandExecutor toggleAutoScroll;
	//! `...` submenu: `workbench.action.openActiveLogOutputFile` /
	//! `workbench.action.saveActiveLogOutputAs`.
	WorkbenchCommandExecutor openActiveLogOutputFile;
	WorkbenchCommandExecutor saveActiveLogOutputAs;
	//! Command Palette: `workbench.action.showOutputChannels`.
	WorkbenchCommandExecutor showOutputChannels;
	//! Escape in the Output filter:
	//! `workbench.actions.workbench.panel.output.clearFilterText`.
	WorkbenchCommandExecutor clearFilterText;
};

//! Upstream's title-bar entry, registered into `MenuId.TitleBarUpdate` at
//! order 0 with the title `"Update"`.
inline constexpr std::string_view kUpdateIndicatorCommandId = "workbench.actions.updateIndicator";

//! The four task command IDs upstream registers in `abstractTaskService.ts`.
inline constexpr std::string_view kTasksRunTaskCommandId = "workbench.action.tasks.runTask";
inline constexpr std::string_view kTasksBuildCommandId = "workbench.action.tasks.build";
inline constexpr std::string_view kTasksTestCommandId = "workbench.action.tasks.test";
inline constexpr std::string_view kTasksShowLogCommandId = "workbench.action.tasks.showLog";

//! Terminal command IDs from upstream terminalActions.ts.
inline constexpr std::string_view kTerminalUnsplitCommandId = "workbench.action.terminal.unsplit";
inline constexpr std::string_view kTerminalJoinCommandId = "workbench.action.terminal.join";

//! The states in which upstream's title-bar entry is visible
//! (`updateTitleBarEntry.ts`'s `ACTIONABLE_STATES`), as one `when` clause.
inline constexpr std::string_view kUpdateIndicatorWhenClause =
	"updateState == 'available for download' || updateState == 'downloaded' || updateState == 'ready'";

/*!
	@brief The command `workbench.actions.updateIndicator` delegates to.

	Upstream's title-bar entry is one button whose click runs a different command
	depending on the state it is showing. Resolving that here, from the same
	immutable context snapshot the `when` clause is evaluated against, keeps the
	choice in the pure layer and keeps the title bar from holding a second copy
	of the update state.

	Returns `std::nullopt` for any state outside `ACTIONABLE_STATES`, including a
	missing or non-string `updateState`. A non-actionable state has no command,
	which is exactly why the button is not visible in it.
*/
[[nodiscard]] std::optional<std::string> ResolveUpdateIndicatorCommand(
	const WorkbenchContextKeySnapshot& context);

enum class EWorkbenchCommandRegistrationStatus : std::uint8_t {
	Succeeded,
	NotApplicable,
	Invalid,
	Conflict,
};

struct WorkbenchCommandRegistrationResult {
	EWorkbenchCommandRegistrationStatus status = EWorkbenchCommandRegistrationStatus::Invalid;
	std::uint64_t revision{};
	[[nodiscard]] bool Succeeded() const noexcept { return status == EWorkbenchCommandRegistrationStatus::Succeeded; }
};

struct ResolvedWorkbenchCommandSurface {
	std::string commandId;
	WorkbenchCommandSurfaceBinding binding;
};

/*! 
	@brief Pure, window-local command registry shared by palettes, menus, activity, and keys.

	The registry owns command descriptors and their executor callback only. It does
	not know about HWNDs, CEditWnd, extension services, or named-pipe transports.
*/
class WorkbenchCommandRegistry final {
public:
	WorkbenchCommandRegistry() = default;
	WorkbenchCommandRegistry(const WorkbenchCommandRegistry&) = delete;
	WorkbenchCommandRegistry& operator=(const WorkbenchCommandRegistry&) = delete;

	[[nodiscard]] WorkbenchCommandRegistrationResult Register(
		WorkbenchCommandDescriptor descriptor, WorkbenchCommandExecutor executor = {});
	//! `Register` for a command whose executor needs the invocation's arguments.
	//! Deliberately a distinct name rather than an overload: `Register(d, {})`
	//! would otherwise become ambiguous, and which executor shape a command has
	//! is worth stating at the call site.
	[[nodiscard]] WorkbenchCommandRegistrationResult RegisterWithArguments(
		WorkbenchCommandDescriptor descriptor, WorkbenchCommandArgumentExecutor executor);
	[[nodiscard]] WorkbenchCommandRegistrationResult RegisterBuiltinCommands(
		WorkbenchBuiltinCommandExecutors executors = {});
	//! Registers the built-in Git provider's repository-creation commands
	//! (`git.init`, `git.clone`, `git.cloneRecursive`) and its branch commands (`git.checkout`,
	//! `git.checkoutDetached`, `git.branch`, `git.branchFrom`) and its working-
	//! tree commands (`git.stage`, `git.stageAll`, `git.unstage`,
	//! `git.unstageAll`, `git.clean`, `git.cleanAll`) and its commit commands
	//! (`git.commit`, `git.commitAmend`, `git.undoCommit`) and its remote
	//! commands (`git.fetch`, `git.fetchPrune`, `git.fetchAll`, `git.pull`,
	//! `git.pullRebase`, `git.push`, `git.sync`, `git.syncRebase`,
	//! `git.publish`) as one atomic batch, using upstream's own stable IDs,
	//! titles and repository context. Creation does not require a repository.
	//! Only git.refresh can reach the read-only remote provider.
	[[nodiscard]] WorkbenchCommandRegistrationResult RegisterGitCommands(
		WorkbenchGitCommandExecutors executors = {});
	//! Registers the Files Explorer's file-operation commands
	//! (`explorer.newFile`, `explorer.newFolder`, `renameFile`,
	//! `moveFileToTrash`, `deleteFile`, `copyFilePath`,
	//! `copyRelativeFilePath`, `revealFileInOS`) as one atomic batch, using
	//! upstream's own stable IDs and context-menu titles. Their Explorer-focus
	//! `when` conjuncts are context keys this native provider does not publish
	//! yet. Windows resource handlers require `workbenchReady && !remoteName`; see
	//! `MakeExplorerResourceDescriptor` in the implementation file.
	[[nodiscard]] WorkbenchCommandRegistrationResult RegisterExplorerCommands(
		WorkbenchExplorerCommandExecutors executors = {});
	//! Registers the update surfaces as one atomic batch: upstream's five Command
	//! Palette actions, its eight state-scoped `7_update` gear entries, and the
	//! title-bar entry `workbench.actions.updateIndicator`, using upstream's own
	//! stable IDs, titles, and `updateState` clauses.
	[[nodiscard]] WorkbenchCommandRegistrationResult RegisterUpdateCommands(
		WorkbenchUpdateCommandExecutors executors = {});
	//! Registers the Tasks commands (`workbench.action.tasks.runTask`,
	//! `workbench.action.tasks.build`, `workbench.action.tasks.test`,
	//! `workbench.action.tasks.showLog`) as one atomic batch, using upstream's
	//! own stable IDs, palette titles, and surface shape: `runTask` and `build`
	//! appear in the Terminal menu and all four appear in the Command Palette,
	//! while only `build` carries a keybinding binding.
	[[nodiscard]] WorkbenchCommandRegistrationResult RegisterTaskCommands(
		WorkbenchTaskCommandExecutors executors = {});
	//! Registers the Terminal Unsplit and Join palette commands as one atomic batch.
	[[nodiscard]] WorkbenchCommandRegistrationResult RegisterTerminalCommands(WorkbenchTerminalCommandExecutors executors = {});
	//! Registers the Problems view command family as one atomic batch, using
	//! upstream's own stable IDs from `markers.ts`/`markers.contribution.ts`:
	//! the `problems.action.*` marker/filter commands, the
	//! `workbench.actions.workbench.panel.markers.view.*` filter-submenu and
	//! view-title actions, `workbench.actions.view.toggleProblems`, and
	//! `workbench.action.showErrorsWarnings`.
	[[nodiscard]] WorkbenchCommandRegistrationResult RegisterProblemsViewCommands(
		WorkbenchProblemsViewCommandExecutors executors = {});
	//! Registers the Output view command family as one atomic batch, using
	//! upstream's own stable IDs from `output.contribution.ts`: the
	//! `workbench.output.action.*` view-title actions, the
	//! `workbench.action.*LogOutput*` `...` entries, and
	//! `workbench.action.showOutputChannels`.
	[[nodiscard]] WorkbenchCommandRegistrationResult RegisterOutputViewCommands(
		WorkbenchOutputViewCommandExecutors executors = {});
	[[nodiscard]] WorkbenchCommandRegistrationResult DisposeOwner(const WorkbenchCommandOwner& owner);
	[[nodiscard]] std::optional<WorkbenchCommandDescriptor> Find(std::string_view commandId) const;
	[[nodiscard]] std::optional<ResolvedWorkbenchCommandSurface> ResolveSurface(
		EWorkbenchCommandSurface surface, std::string_view slotId) const;
	//! Finds the stable descriptor owning an integer compatibility alias. The
	//! registry intentionally stores raw integers, never generated function enums.
	[[nodiscard]] std::optional<std::string> ResolveLegacyFunctionCode(std::int32_t functionCode) const;
	//! Returns owning descriptor copies in stable command-ID order for one surface.
	//! A command with multiple bindings for the surface appears exactly once.
	[[nodiscard]] std::vector<WorkbenchCommandDescriptor> EnumerateSurface(
		EWorkbenchCommandSurface surface) const;
	[[nodiscard]] WorkbenchCommandExecutionResult Execute(std::string_view commandId,
		const WorkbenchContextKeySnapshot& context) const noexcept;
	//! Executes with an arguments payload. A command bound to the argument-less
	//! executor ignores the payload, exactly as a VS Code handler that declares
	//! no parameters ignores the arguments it is passed; the two-argument form
	//! above is this one with an empty payload.
	[[nodiscard]] WorkbenchCommandExecutionResult Execute(std::string_view commandId,
		const WorkbenchContextKeySnapshot& context, std::string_view argumentsJson) const noexcept;
	//! Runs `workbench.actions.updateIndicator` by executing whichever command
	//! `ResolveUpdateIndicatorCommand` selects for the snapshot. A non-actionable
	//! state is `NotApplicable`, not `Failed`: the button should not have been
	//! visible, and pressing a stale one must not fabricate an update action.
	[[nodiscard]] WorkbenchCommandExecutionResult ExecuteUpdateIndicator(
		const WorkbenchContextKeySnapshot& context) const noexcept;
	[[nodiscard]] std::uint64_t Revision() const noexcept;

	[[nodiscard]] static bool IsValidCommandId(std::string_view value) noexcept;

private:
	struct Entry {
		WorkbenchCommandDescriptor descriptor;
		WorkbenchCommandExecutor executor;
		//! At most one of the two is ever bound. A command with neither is the
		//! sanctioned typed `Unsupported` boundary.
		WorkbenchCommandArgumentExecutor argumentExecutor;
		//! Exclusive dispatch for a remote window. Never retry a local executor.
		WorkbenchCommandExecutor remoteExecutor{};
		WorkbenchCommandArgumentExecutor remoteArgumentExecutor{};
	};
	//! Registers a whole batch or none of it. A conflict against an already
	//! registered command, or between two members of the batch, leaves the
	//! registry untouched.
	[[nodiscard]] WorkbenchCommandRegistrationResult RegisterAtomicBatch(std::vector<Entry> batch);
	mutable std::mutex m_mutex;
	std::uint64_t m_revision{};
	std::map<std::string, Entry, std::less<>> m_entries;
};

} // namespace workbench::commands
