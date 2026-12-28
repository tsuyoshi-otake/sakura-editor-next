/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <iterator>
#include <sakura/foundation/CallbackBoundary.h>

#include "workbench/commands/WorkbenchCommandRegistry.h"
#include "workbench/commands/ExplorerCommandIds.h"
#include "workbench/editor/EditorCommandIds.h"

#include <algorithm>
#include <array>
#include <map>
#include <mutex>
#include <utility>

namespace workbench::commands {
namespace {

const WorkbenchCommandOwner kBuiltinOwner{ "sakura.builtin", 1 };

// The current executors for these commands consume local Win32 resources.
// Scope them at registration so the palette and every dispatch surface agree.
constexpr char kLocalWorkbenchReady[] = "workbenchReady && !remoteName";
constexpr char kLinuxOrLocalReady[] = "workbenchReady && (!remoteName || remoteName == 'wsl' || remoteName == 'ssh-remote')";

struct DebugCommandSpec {
	const std::string_view id;
	const std::string_view title;
	const std::string_view enablement;
	const std::uint32_t titleId{};
};

// F5 starts only when inactive, but the palette may launch another session.
constexpr DebugCommandSpec kDebugCommands[] = {
	{ editor::command_ids::ShowDebug, "View: Show Run and Debug", "workbenchReady", STR_WORKBENCH_COMMAND_DEBUG_VIEW },
	{ editor::command_ids::ToggleDebugConsole, "View: Toggle Debug Console", "workbenchReady", STR_WORKBENCH_COMMAND_DEBUG_CONSOLE },
	{ editor::command_ids::DebugStart, "Debug: Start Debugging",
		"debugState == 'inactive' || debugState == 'running' || debugState == 'stopped'", STR_WORKBENCH_COMMAND_DEBUG_START },
	{ editor::command_ids::DebugContinue, "Debug: Continue", "debugState == 'stopped'", STR_WORKBENCH_COMMAND_DEBUG_CONTINUE },
	{ editor::command_ids::DebugStop, "Debug: Stop", "inDebugMode", STR_WORKBENCH_COMMAND_DEBUG_STOP },
	{ editor::command_ids::DebugRestart, "Debug: Restart", "inDebugMode", STR_WORKBENCH_COMMAND_DEBUG_RESTART },
	{ editor::command_ids::ToggleBreakpoint, "Debug: Toggle Breakpoint",
		"editorHasActiveEditor && !isInDiffEditor", STR_WORKBENCH_COMMAND_DEBUG_BREAKPOINT },
};

//! Integer mirror of generated F_TOGGLE_LEFT_EXPLORER. Keep source/high-bit flags out of this pure boundary.
constexpr std::int32_t kLegacyToggleLeftExplorerFunctionCode = 30991;
//! Compatibility alias for user-assigned native shortcuts; no default chord.
constexpr std::int32_t kLegacyToggleMaximizedPanelFunctionCode = 30999;
//! `F_RUN_BUILD_TASK` in `Funccode_x.hsrc` - the integer alias only; this pure
//! registry deliberately never includes generated function enums.
constexpr std::int32_t kLegacyRunBuildTaskFunctionCode = 31009;
//! `F_SHOW_PROBLEMS` in `Funccode_x.hsrc` - the integer alias only; this pure
//! registry deliberately never includes generated function enums.
constexpr std::int32_t kLegacyShowProblemsFunctionCode = 31011;
constexpr std::int32_t kLegacyMarkerNextInFilesFunctionCode = 31012;
constexpr std::int32_t kLegacyMarkerPrevInFilesFunctionCode = 31013;
constexpr std::int32_t kLegacyMarkerNextFunctionCode = 31014;
constexpr std::int32_t kLegacyMarkerPrevFunctionCode = 31015;
constexpr std::int32_t kLegacyToggleOutputFunctionCode = 31016;
//! Integer mirror of generated F_OPEN_WORKSPACE_FOLDER. Keep this pure boundary independent of generated headers.
constexpr std::int32_t kLegacyOpenWorkspaceFolderFunctionCode = 30997;
//! Integer mirrors of the Funccode_x.hsrc File command allocations.
constexpr std::int32_t kLegacyNewUntitledFileFunctionCode = 30101;
constexpr std::int32_t kLegacyOpenFileFunctionCode = 30102;
constexpr std::int32_t kLegacySaveFunctionCode = 30103;
constexpr std::int32_t kLegacySaveAsFunctionCode = 30104;
constexpr std::int32_t kLegacyNewWindowFunctionCode = 30110;
constexpr std::int32_t kLegacySaveAllFunctionCode = 30120;
constexpr std::int32_t kLegacyQuitFunctionCode = 30195;
constexpr std::int32_t kLegacyCloseWindowFunctionCode = 31320;
constexpr std::int32_t kLegacyOpenRecentFunctionCode = 29007;
constexpr std::int32_t kLegacyOpenWorkspaceFunctionCode = 31002;
constexpr std::int32_t kLegacyAddRootFolderFunctionCode = 31003;
constexpr std::int32_t kLegacySaveWorkspaceAsFunctionCode = 31004;
constexpr std::int32_t kLegacyDuplicateWorkspaceFunctionCode = 31005;
constexpr std::int32_t kLegacyCloseFolderFunctionCode = 31006;
constexpr std::int32_t kLegacyCloseActiveEditorFunctionCode = 31007;
constexpr std::int32_t kLegacyClearRecentFilesFunctionCode = 31008;

bool IsValidBinding(const WorkbenchCommandSurfaceBinding& binding) noexcept
{
	return !binding.slotId.empty() && binding.slotId.size() <= kMaxWorkbenchCommandIdLength
		&& binding.slotId.find('\0') == std::string::npos;
}

bool IsValidDescriptor(const WorkbenchCommandDescriptor& descriptor) noexcept
{
	if (!WorkbenchCommandRegistry::IsValidCommandId(descriptor.id) || descriptor.title.empty()
		|| descriptor.title.size() > kMaxWorkbenchCommandIdLength || !descriptor.owner.IsValid()
		|| descriptor.whenClause.size() > kMaxWorkbenchCommandExpressionLength
		|| descriptor.enablementClause.size() > kMaxWorkbenchCommandExpressionLength
		|| descriptor.surfaceBindings.size() > 32) {
		return false;
	}
	for (std::size_t index = 0; index < descriptor.surfaceBindings.size(); ++index) {
		if (!IsValidBinding(descriptor.surfaceBindings[index])) {
			return false;
		}
		for (std::size_t next = index + 1; next < descriptor.surfaceBindings.size(); ++next) {
			if (descriptor.surfaceBindings[index].surface == descriptor.surfaceBindings[next].surface
				&& descriptor.surfaceBindings[index].slotId == descriptor.surfaceBindings[next].slotId) {
				return false;
			}
		}
	}
	return true;
}

WorkbenchCommandDescriptor MakeToggleSidebarDescriptor()
{
	return {
		"workbench.action.toggleSidebarVisibility",
		"Toggle Primary Side Bar Visibility",
		kBuiltinOwner,
		"workbenchReady",
		"workbenchReady",
		EWorkbenchCommandExecutorTarget::Layout,
		{
			{ EWorkbenchCommandSurface::CommandPalette, "workbench.action.toggleSidebarVisibility.palette", std::nullopt },
			{ EWorkbenchCommandSurface::Menu, "workbench.action.toggleSidebarVisibility.menu", kLegacyToggleLeftExplorerFunctionCode },
			{ EWorkbenchCommandSurface::ActivityBar, "workbench.action.toggleSidebarVisibility.activity", std::nullopt },
			{ EWorkbenchCommandSurface::Keybinding, "workbench.action.toggleSidebarVisibility.key", kLegacyToggleLeftExplorerFunctionCode },
		},
	};
}

WorkbenchCommandDescriptor MakeToggleMaximizedPanelDescriptor()
{
	return {
		"workbench.action.toggleMaximizedPanel",
		"Toggle Maximized Panel",
		kBuiltinOwner,
		"workbenchReady",
		"workbenchReady",
		EWorkbenchCommandExecutorTarget::Layout,
		{
			{ EWorkbenchCommandSurface::CommandPalette, "workbench.action.toggleMaximizedPanel.palette", std::nullopt },
			{ EWorkbenchCommandSurface::Menu, "workbench.action.toggleMaximizedPanel.panelTitle", std::nullopt },
			{ EWorkbenchCommandSurface::Keybinding, "workbench.action.toggleMaximizedPanel.key", kLegacyToggleMaximizedPanelFunctionCode },
		},
	};
}

WorkbenchCommandDescriptor MakeActivityBarLocationDescriptor(
	std::string id, std::string title)
{
	const auto slot = id + ".palette";
	return {
		std::move(id),
		std::move(title),
		kBuiltinOwner,
		"workbenchReady",
		"workbenchReady",
		EWorkbenchCommandExecutorTarget::Layout,
		{
			{ EWorkbenchCommandSurface::CommandPalette,
				std::move(slot), std::nullopt },
		},
	};
}

WorkbenchCommandDescriptor MakeExplorerDescriptor()
{
	return {
		"workbench.view.explorer",
		"Show Explorer",
		kBuiltinOwner,
		"workbenchReady",
		"workbenchReady",
		EWorkbenchCommandExecutorTarget::Layout,
		{
			{ EWorkbenchCommandSurface::CommandPalette, "workbench.view.explorer.palette", std::nullopt },
			{ EWorkbenchCommandSurface::ActivityBar, "workbench.view.explorer.activity", std::nullopt },
		},
	};
}

WorkbenchCommandDescriptor MakeExtensionsDescriptor()
{
	return {
		"workbench.view.extensions",
		"Show Extensions",
		kBuiltinOwner,
		"workbenchReady",
		"workbenchReady",
		EWorkbenchCommandExecutorTarget::Layout,
		{
			{ EWorkbenchCommandSurface::CommandPalette, "workbench.view.extensions.palette", std::nullopt },
			{ EWorkbenchCommandSurface::ActivityBar, "workbench.view.extensions.activity", std::nullopt },
			{ EWorkbenchCommandSurface::Keybinding, "workbench.view.extensions.key", std::nullopt },
		},
	};
}

WorkbenchCommandDescriptor MakeProblemsDescriptor()
{
	return {
		"workbench.actions.view.problems",
		"Problems",
		kBuiltinOwner,
		"workbenchReady",
		"workbenchReady",
		EWorkbenchCommandExecutorTarget::Layout,
		{
			{ EWorkbenchCommandSurface::CommandPalette, "workbench.actions.view.problems.palette", std::nullopt },
			{ EWorkbenchCommandSurface::Menu, "workbench.actions.view.problems.menu", std::nullopt },
			{ EWorkbenchCommandSurface::Keybinding, "workbench.actions.view.problems.key", kLegacyShowProblemsFunctionCode },
		},
	};
}

WorkbenchCommandDescriptor MakeOutputDescriptor()
{
	return {
		"workbench.action.output.toggleOutput",
		"Toggle Output",
		kBuiltinOwner,
		"workbenchReady",
		"workbenchReady",
		EWorkbenchCommandExecutorTarget::Layout,
		{
			{ EWorkbenchCommandSurface::CommandPalette, "workbench.action.output.toggleOutput.palette", std::nullopt },
			{ EWorkbenchCommandSurface::Menu, "workbench.action.output.toggleOutput.menu", std::nullopt },
			{ EWorkbenchCommandSurface::Keybinding, "workbench.action.output.toggleOutput.key", kLegacyToggleOutputFunctionCode },
		},
	};
}

WorkbenchCommandDescriptor MakeShowCommandsDescriptor()
{
	return {
		"workbench.action.showCommands",
		"Command Palette...",
		kBuiltinOwner,
		"workbenchReady",
		"workbenchReady",
		EWorkbenchCommandExecutorTarget::Editor,
		{
			{ EWorkbenchCommandSurface::Menu, "workbench.manage.commandPalette", std::nullopt },
		},
	};
}

WorkbenchCommandDescriptor MakeOpenSettingsDescriptor()
{
	return {
		"workbench.action.openSettings",
		"Settings",
		kBuiltinOwner,
		"workbenchReady",
		"workbenchReady",
		EWorkbenchCommandExecutorTarget::LegacyNative,
		{
			{ EWorkbenchCommandSurface::Menu, "workbench.manage.settings", std::nullopt },
		},
	};
}

WorkbenchCommandDescriptor MakeOpenFolderDescriptor()
{
	return {
		"workbench.action.files.openFolder",
		"Open Folder...",
		kBuiltinOwner,
		"workbenchReady",
		"workbenchReady",
		EWorkbenchCommandExecutorTarget::Editor,
		{
			{ EWorkbenchCommandSurface::CommandPalette, "workbench.action.files.openFolder.palette", std::nullopt },
			{ EWorkbenchCommandSurface::Menu, "workbench.action.files.openFolder.menu", kLegacyOpenWorkspaceFolderFunctionCode },
			{ EWorkbenchCommandSurface::Keybinding, "workbench.action.files.openFolder.key", kLegacyOpenWorkspaceFolderFunctionCode },
		},
	};
}

WorkbenchCommandDescriptor MakeFileCommandDescriptor(
	std::string id, std::string title, std::string whenClause, std::string enablementClause,
	std::int32_t legacyFunctionCode)
{
	const std::string slotBase = id;
	return {
		std::move(id),
		std::move(title),
		kBuiltinOwner,
		std::move(whenClause),
		std::move(enablementClause),
		EWorkbenchCommandExecutorTarget::Editor,
		{
			{ EWorkbenchCommandSurface::CommandPalette, slotBase + ".palette", std::nullopt },
			{ EWorkbenchCommandSurface::Menu, slotBase + ".menu", legacyFunctionCode },
			{ EWorkbenchCommandSurface::Keybinding, slotBase + ".key", legacyFunctionCode },
		},
	};
}

WorkbenchCommandDescriptor MakeNewUntitledFileDescriptor()
{
	return MakeFileCommandDescriptor("workbench.action.files.newUntitledFile", "New Text File",
		kLocalWorkbenchReady, "workbenchReady", kLegacyNewUntitledFileFunctionCode);
}

WorkbenchCommandDescriptor MakeNewWindowDescriptor()
{
	return MakeFileCommandDescriptor("workbench.action.newWindow", "New Window",
		"workbenchReady", "workbenchReady", kLegacyNewWindowFunctionCode);
}

WorkbenchCommandDescriptor MakeOpenFileDescriptor(bool hasLinuxPicker)
{
	return MakeFileCommandDescriptor("workbench.action.files.openFile", "Open File...",
		hasLinuxPicker ? kLinuxOrLocalReady : kLocalWorkbenchReady, "workbenchReady", kLegacyOpenFileFunctionCode);
}

WorkbenchCommandDescriptor MakeOpenWorkspaceDescriptor()
{
	return MakeFileCommandDescriptor("workbench.action.openWorkspace", "Open Workspace from File...",
		kLocalWorkbenchReady, "workbenchReady", kLegacyOpenWorkspaceFunctionCode);
}

WorkbenchCommandDescriptor MakeOpenRecentDescriptor()
{
	// Empty history is an explicit cancellation/empty terminal of the owning
	// command. Keep the command enabled while the workbench is ready so that
	// keyboard and menu execution reach that terminal.
	return MakeFileCommandDescriptor("workbench.action.openRecent", "Open Recent",
		kLocalWorkbenchReady, "workbenchReady", kLegacyOpenRecentFunctionCode);
}

WorkbenchCommandDescriptor MakeClearRecentFilesDescriptor()
{
	// Upstream contributes this as a static Open Recent entry that stays
	// enabled on an empty history, where it is a no-op success rather than a
	// disabled command.
	return MakeFileCommandDescriptor("workbench.action.clearRecentFiles", "Clear Recently Opened...",
		kLocalWorkbenchReady, "workbenchReady", kLegacyClearRecentFilesFunctionCode);
}

WorkbenchCommandDescriptor MakeAddRootFolderDescriptor()
{
	return MakeFileCommandDescriptor("workbench.action.addRootFolder", "Add Folder to Workspace...",
		kLocalWorkbenchReady, "workbenchReady", kLegacyAddRootFolderFunctionCode);
}

WorkbenchCommandDescriptor MakeSaveWorkspaceAsDescriptor()
{
	return MakeFileCommandDescriptor("workbench.action.saveWorkspaceAs", "Save Workspace As...",
		kLocalWorkbenchReady, "workbenchReady", kLegacySaveWorkspaceAsFunctionCode);
}

WorkbenchCommandDescriptor MakeDuplicateWorkspaceDescriptor()
{
	return MakeFileCommandDescriptor("workbench.action.duplicateWorkspaceInNewWindow",
		"Duplicate Workspace in New Window", kLocalWorkbenchReady, "workbenchReady",
		kLegacyDuplicateWorkspaceFunctionCode);
}

WorkbenchCommandDescriptor MakeSaveDescriptor()
{
	return MakeFileCommandDescriptor("workbench.action.files.save", "Save",
		"workbenchReady", "editorHasActiveEditor", kLegacySaveFunctionCode);
}

WorkbenchCommandDescriptor MakeSaveAsDescriptor(bool hasLinuxPicker)
{
	// VS Code's SAVE_FILE_AS_COMMAND_ID and Ctrl+Shift+S route to the same
	// explicit Save As handler. The legacy alias uses this descriptor too.
	return MakeFileCommandDescriptor("workbench.action.files.saveAs", "Save As...",
		hasLinuxPicker ? kLinuxOrLocalReady : kLocalWorkbenchReady,
		"editorHasActiveEditor", kLegacySaveAsFunctionCode);
}

WorkbenchCommandDescriptor MakeSaveAllDescriptor()
{
	return MakeFileCommandDescriptor("workbench.action.files.saveAll", "Save All",
		"workbenchReady", "workbenchReady", kLegacySaveAllFunctionCode);
}

WorkbenchCommandDescriptor MakeRevertDescriptor()
{
	return {
		"workbench.action.files.revert",
		"Revert File",
		kBuiltinOwner,
		"workbenchReady",
		"activeEditorCanRevert",
		EWorkbenchCommandExecutorTarget::Editor,
		{ { EWorkbenchCommandSurface::CommandPalette, "workbench.action.files.revert.palette", std::nullopt } },
	};
}

WorkbenchCommandDescriptor MakeCloseActiveEditorDescriptor()
{
	return MakeFileCommandDescriptor("workbench.action.closeActiveEditor", "Close Active Editor",
		"workbenchReady", "editorHasActiveEditor", kLegacyCloseActiveEditorFunctionCode);
}

WorkbenchCommandDescriptor MakeCloseFolderDescriptor()
{
	return MakeFileCommandDescriptor("workbench.action.closeFolder", "Close Folder",
		"workbenchReady", "workbenchState == 'folder' || workbenchState == 'workspace' || remoteName",
		kLegacyCloseFolderFunctionCode);
}

WorkbenchCommandDescriptor MakeCloseWindowDescriptor()
{
	return MakeFileCommandDescriptor("workbench.action.closeWindow", "Close Window",
		"workbenchReady", "workbenchReady", kLegacyCloseWindowFunctionCode);
}

WorkbenchCommandDescriptor MakeQuitDescriptor()
{
	return MakeFileCommandDescriptor("workbench.action.quit", "Quit",
		"workbenchReady", "workbenchReady", kLegacyQuitFunctionCode);
}

WorkbenchCommandDescriptor MakeOpenGlobalKeybindingsDescriptor()
{
	return {
		"workbench.action.openGlobalKeybindings",
		"Keyboard Shortcuts",
		kBuiltinOwner,
		"workbenchReady",
		"workbenchReady",
		EWorkbenchCommandExecutorTarget::LegacyNative,
		{
			{ EWorkbenchCommandSurface::Menu, "workbench.manage.keybindings", std::nullopt },
		},
	};
}

WorkbenchCommandDescriptor MakeColorThemeDescriptor()
{
	return {
		"workbench.action.selectTheme",
		"Preferences: Color Theme",
		kBuiltinOwner,
		"workbenchReady",
		"workbenchReady",
		EWorkbenchCommandExecutorTarget::LegacyNative,
		{
			{ EWorkbenchCommandSurface::CommandPalette, "workbench.action.selectTheme.palette", std::nullopt },
			{ EWorkbenchCommandSurface::Menu, "workbench.manage.colorTheme", std::nullopt },
		},
	};
}

WorkbenchCommandDescriptor MakeShowNotificationsDescriptor()
{
	return {
		"notifications.showList", "Show Notifications", kBuiltinOwner,
		"workbenchReady", "workbenchReady", EWorkbenchCommandExecutorTarget::Editor, {}
	};
}

WorkbenchCommandDescriptor MakeHideNotificationsDescriptor()
{
	return {
		"notifications.hideList", "Hide Notifications", kBuiltinOwner,
		"workbenchReady", "workbenchReady", EWorkbenchCommandExecutorTarget::Editor, {}
	};
}

WorkbenchCommandDescriptor MakeToggleStatusbarDescriptor()
{
	return {
		"workbench.action.toggleStatusbarVisibility", "Toggle Status Bar Visibility", kBuiltinOwner,
		"workbenchReady", "workbenchReady", EWorkbenchCommandExecutorTarget::LegacyNative,
		{
			{ EWorkbenchCommandSurface::CommandPalette,
				"workbench.action.toggleStatusbarVisibility.palette", std::nullopt },
		}
	};
}

WorkbenchCommandDescriptor MakeDocumentPreviewDescriptor(
	std::string id, std::string title, bool hasDefaultKeybinding)
{
	const auto slotBase = id;
	std::vector<WorkbenchCommandSurfaceBinding> bindings{
		{ EWorkbenchCommandSurface::CommandPalette, slotBase + ".palette", std::nullopt },
	};
	if (hasDefaultKeybinding) {
		bindings.push_back({ EWorkbenchCommandSurface::Keybinding, slotBase + ".key", std::nullopt });
	}
	return {
		std::move(id),
		std::move(title),
		kBuiltinOwner,
		"workbenchReady",
		"editorHasActiveEditor",
		EWorkbenchCommandExecutorTarget::Editor,
		std::move(bindings),
	};
}

//! Upstream gates all four branch commands on `gitOpenRepositoryCount != 0`
//! (`extensions/git/package.json`, `menus.commandPalette`). The two remaining
//! conjuncts there, `config.git.enabled` and `!git.missing`, describe the
//! extension's own enablement and the absence of a git binary; neither is a
//! context key this native provider publishes yet, so the clause carries only
//! the conjunct backed by real state rather than a hard-coded `true`.
constexpr std::string_view kGitRepositoryWhenClause = "gitOpenRepositoryCount != 0";

//!
//! @brief The added conjunct for the selected-range commands.
//!
//! Upstream's Command Palette clause for `git.stageSelectedRanges` and
//! `git.unstageSelectedRanges` is the repository clause **and**
//! `isInDiffEditor`. That conjunct is not decoration: these commands act on the
//! selection of an open comparison, so listing them while no comparison is open
//! would offer an action with no operand.
//!
constexpr std::string_view kGitDiffEditorWhenClause = "gitOpenRepositoryCount != 0 && isInDiffEditor";

//!
//! @brief One of VS Code's API commands, which are callable but never listed.
//!
//! `ApiCommand` entries go into `CommandsRegistry` only; they have no
//! `MenuRegistry` contribution, no category, and no keybinding, so
//! `surfaceBindings` is deliberately empty. `IsValidDescriptor` accepts that -
//! a command with no surface is exactly what an API command is, and giving one
//! a Command Palette slot would put an argument-taking internal command in a
//! list where the user could invoke it with no arguments.
//!
//! Upstream imposes no
//! context condition on these at all. Local handlers stay gated. Only an
//! explicitly bound Linux providers may handle vscode.open and vscode.diff remotely.
//!
WorkbenchCommandDescriptor MakeApiCommandDescriptor(std::string id, std::string title, bool linuxProvider = false)
{
	return {
		std::move(id),
		std::move(title),
		kBuiltinOwner,
		linuxProvider ? kLinuxOrLocalReady : kLocalWorkbenchReady,
		"workbenchReady",
		EWorkbenchCommandExecutorTarget::Editor,
		{},
	};
}

enum class GitProvider { Local, Both, Remote };

WorkbenchCommandDescriptor MakeGitDescriptor(std::string id, std::string title, GitProvider provider = GitProvider::Local)
{
	const auto slot = id + ".palette";
	// A remote refresh must be able to obtain the first provider snapshot.
	// Other entries start local-only until a Linux executor is bound.
	const bool refresh = id == "git.refresh";
	const auto enabled = std::string(kGitRepositoryWhenClause)
		+ (refresh ? " || remoteName" : provider == GitProvider::Remote ? " && remoteName" : "");
	const auto when = !refresh && provider == GitProvider::Local ? enabled + " && !remoteName" : enabled;
	return {
		std::move(id),
		std::move(title),
		kBuiltinOwner,
		when,
		enabled,
		EWorkbenchCommandExecutorTarget::Editor,
		{
			{ EWorkbenchCommandSurface::CommandPalette, slot, std::nullopt },
		},
	};
}

//!
//! @brief `git.init` and `git.clone`'s descriptor: available with no repository open.
//!
//! Every other Git command in this batch requires an open repository
//! (`kGitRepositoryWhenClause`), which is exactly backwards for the two
//! commands whose entire purpose is to create that repository state. Upstream
//! gates `git.init` on `config.git.enabled && !git.missing &&
//! !operationInProgress` and `git.clone` on `config.git.enabled &&
//! !git.missing && remoteName != 'codespaces'`
//! (`extensions/git/package.json`, `menus.commandPalette`). This provider
//! currently creates repositories only on the local host. Like
//! `MakeApiCommandDescriptor`, it requires an empty remoteName. `git.init` and
//! `git.clone` are real Command Palette entries upstream, so they keep the
//! Command Palette surface binding an API command deliberately omits.
//!
WorkbenchCommandDescriptor MakeGitAlwaysAvailableDescriptor(std::string id, std::string title)
{
	const auto slot = id + ".palette";
	return {
		std::move(id),
		std::move(title),
		kBuiltinOwner,
		kLocalWorkbenchReady,
		"workbenchReady",
		EWorkbenchCommandExecutorTarget::Editor,
		{
			{ EWorkbenchCommandSurface::CommandPalette, slot, std::nullopt },
		},
	};
}

//! `MakeGitDescriptor` with the diff-editor conjunct added to both clauses.
WorkbenchCommandDescriptor MakeGitDiffEditorDescriptor(std::string id, std::string title)
{
	const auto slot = id + ".palette";
	return {
		std::move(id),
		std::move(title),
		kBuiltinOwner,
		std::string(kGitDiffEditorWhenClause) + " && !remoteName",
		std::string(kGitDiffEditorWhenClause),
		EWorkbenchCommandExecutorTarget::Editor,
		{
			{ EWorkbenchCommandSurface::CommandPalette, slot, std::nullopt },
		},
	};
}

//!
//! @brief Which surfaces one Explorer file-operation command carries.
//!
//! Upstream splits these across three shapes (`fileActions.contribution.ts`):
//! `explorer.newFile`/`explorer.newFolder` are Explorer-context-menu commands
//! with no keybinding and no Command Palette entry; `renameFile` (F2),
//! `moveFileToTrash` (Delete), and `deleteFile` (Shift+Delete) add a
//! keybinding but still no palette entry, because with no Explorer selection
//! they have no operand; `copyFilePath` (Shift+Alt+C), `copyRelativeFilePath`
//! (Ctrl+K Ctrl+Shift+C), and `revealFileInOS` (Shift+Alt+R) also appear in
//! the Command Palette, where upstream retitles them against the active file
//! ("Copy Path of Active File"). This registry carries one title per command,
//! so the palette slot reuses the context-menu title; the palette-variant
//! retitle is a recorded simplification in `CLAUDE.md`, not an accident.
//!
enum class EExplorerCommandSurfaces : std::uint8_t {
	MenuOnly,
	MenuAndKey,
	MenuKeyAndPalette,
};

//!
//! @brief One of the Explorer's resource-scoped file-operation commands.
//!
//! Upstream gates these on Files Explorer context keys -
//! `filesExplorerFocus && foldersViewVisible && !inputFocus`, resource
//! writability, and root/trash-capability negations
//! (`fileActions.contribution.ts`). None of those conjuncts are context keys
//! this native provider publishes yet. These handlers require a local window
//! because they resolve their operands through the Windows filesystem.
//!
WorkbenchCommandDescriptor MakeExplorerResourceDescriptor(
	std::string id, std::string title, EExplorerCommandSurfaces surfaces)
{
	std::vector<WorkbenchCommandSurfaceBinding> bindings;
	bindings.push_back({ EWorkbenchCommandSurface::Menu, id + ".menu", std::nullopt });
	if (surfaces != EExplorerCommandSurfaces::MenuOnly) {
		bindings.push_back({ EWorkbenchCommandSurface::Keybinding, id + ".key", std::nullopt });
	}
	if (surfaces == EExplorerCommandSurfaces::MenuKeyAndPalette) {
		bindings.push_back({ EWorkbenchCommandSurface::CommandPalette, id + ".palette", std::nullopt });
	}
	return {
		std::move(id),
		std::move(title),
		kBuiltinOwner,
		kLocalWorkbenchReady,
		"workbenchReady",
		EWorkbenchCommandExecutorTarget::Editor,
		std::move(bindings),
	};
}

//! One of the four commands contributed to the Files Explorer ViewTitle.
//! Unlike resource commands, these actions have no operand in their command
//! payload; the view resolves its current selection/root when invoked.
WorkbenchCommandDescriptor MakeExplorerViewTitleDescriptor(
	std::string id, std::string title)
{
	const auto slot = id + ".viewTitle";
	return {
		std::move(id),
		std::move(title),
		kBuiltinOwner,
		"workbenchReady",
		"workbenchReady",
		EWorkbenchCommandExecutorTarget::Editor,
		{
			{ EWorkbenchCommandSurface::ViewTitle, slot, std::nullopt },
		},
	};
}

//! `updateState == '<state>'`, the exact shape upstream's `when` clauses take.
//! The state strings carry upstream's spaces; quoting is what makes
//! `'checking for updates'` one operand rather than three tokens.
std::string UpdateStateWhenClause(std::string_view state)
{
	return "updateState == '" + std::string(state) + "'";
}

//! One of upstream's Command Palette update actions
//! (`update.contribution.ts`). Each is `f1: true` with a precondition on one
//! `updateState` value, so it is a palette entry that simply is not listed in
//! any other state.
WorkbenchCommandDescriptor MakeUpdatePaletteDescriptor(
	std::string id, std::string title, std::string_view state)
{
	const auto slot = id + ".palette";
	auto clause = UpdateStateWhenClause(state);
	return {
		std::move(id),
		std::move(title),
		kBuiltinOwner,
		clause,
		clause,
		EWorkbenchCommandExecutorTarget::Editor,
		{
			{ EWorkbenchCommandSurface::CommandPalette, slot, std::nullopt },
		},
	};
}

//!
//! @brief One entry of the gear menu's `7_update` group.
//!
//! Upstream contributes these to `MenuId.GlobalActivity` in group `7_update`,
//! each gated on a single `updateState`. The menu slot names the group so the
//! native gear menu can order them the way upstream orders them, instead of
//! inferring an order from the command IDs.
//!
//! `actionable` distinguishes upstream's two kinds of entry. An actionable one
//! carries the same enablement as its `when` clause; a progress one carries
//! upstream's `precondition: false`, so it is listed and greyed out - the entry
//! is how the user learns the update is downloading, and hiding it would just
//! make the gear menu look idle while it is not.
//!
WorkbenchCommandDescriptor MakeUpdateMenuDescriptor(
	std::string id, std::string title, std::string_view state, bool actionable)
{
	const auto slot = "workbench.manage.7_update." + id;
	auto clause = UpdateStateWhenClause(state);
	auto enablement = actionable ? clause : std::string("false");
	return {
		std::move(id),
		std::move(title),
		kBuiltinOwner,
		std::move(clause),
		std::move(enablement),
		EWorkbenchCommandExecutorTarget::Editor,
		{
			{ EWorkbenchCommandSurface::Menu, slot, std::nullopt },
		},
	};
}

//!
//! @brief One of the four upstream Tasks commands.
//!
//! Upstream registers the command IDs in `abstractTaskService.ts` and
//! contributes surfaces in `task.contribution.ts`: all four commands reach the
//! Command Palette under the "Tasks" category, `runTask` and `build` also
//! reach the Terminal menu (with the distinct menu titles "Run Task..." and
//! "Run Build Task..."), and only `build` carries a default keybinding
//! (`Ctrl+Shift+B`). This registry carries one title per command, so the
//! Terminal-menu slot reuses the palette title - the same recorded
//! simplification as the Explorer palette retitle.
//!
WorkbenchCommandDescriptor MakeTerminalTargetCommandDescriptor(
	std::string id, std::string title, bool terminalMenu, bool keybinding, bool remoteTask = false)
{
	// Rearranging existing terminals does not start a local task or shell.
	const bool topology = id == kTerminalUnsplitCommandId || id == kTerminalJoinCommandId;
	std::vector<WorkbenchCommandSurfaceBinding> bindings;
	bindings.push_back({ EWorkbenchCommandSurface::CommandPalette, id + ".palette", std::nullopt });
	if (terminalMenu) bindings.push_back({ EWorkbenchCommandSurface::Menu, id + ".menu", std::nullopt });
	if (keybinding) bindings.push_back({ EWorkbenchCommandSurface::Keybinding, id + ".key", kLegacyRunBuildTaskFunctionCode });
	return {
		std::move(id),
		std::move(title),
		kBuiltinOwner,
		topology || remoteTask ? "workbenchReady" : kLocalWorkbenchReady,
		"workbenchReady",
		EWorkbenchCommandExecutorTarget::Terminal,
		std::move(bindings),
	};
}

} // namespace

std::uint32_t ResolveBuiltinWorkbenchCommandTitleResourceId(std::string_view commandId) noexcept
{
	// This is presentation metadata only: the registry never loads language resources,
	// so model-only callers still observe stable identifiers and fallback titles.
	const auto debug = std::ranges::find_if(kDebugCommands, [commandId](const auto& command) {
		return commandId == command.id;
	});
	if (debug != std::end(kDebugCommands)) return debug->titleId;
	static constexpr std::pair<std::string_view, std::uint32_t> kTitles[] = {
		{"workbench.action.toggleSidebarVisibility", STR_WORKBENCH_COMMAND_TOGGLE_SIDEBAR},
		{"workbench.action.toggleMaximizedPanel", STR_WORKBENCH_COMMAND_TOGGLE_MAXIMIZED_PANEL},
		{"workbench.view.explorer", STR_WORKBENCH_COMMAND_EXPLORER},
		{"workbench.view.extensions", STR_WORKBENCH_COMMAND_EXTENSIONS},
		{"workbench.actions.view.problems", STR_WORKBENCH_COMMAND_PROBLEMS},
		{"workbench.action.output.toggleOutput", STR_WORKBENCH_COMMAND_OUTPUT},
		{"workbench.action.remote.showMenu", STR_WORKBENCH_REMOTE_SHOW_MENU},
		{"workbench.action.showCommands", STR_WORKBENCH_COMMAND_SHOW_COMMANDS},
		{"workbench.action.openSettings", STR_WORKBENCH_COMMAND_OPEN_SETTINGS},
		{"workbench.action.files.openFolder", STR_WORKBENCH_COMMAND_OPEN_FOLDER},
		{"workbench.action.openGlobalKeybindings", STR_WORKBENCH_COMMAND_OPEN_GLOBAL_KEYBINDINGS},
		{"workbench.action.selectTheme", STR_WORKBENCH_COMMAND_COLOR_THEME},
		{"workbench.action.files.newUntitledFile", STR_WORKBENCH_COMMAND_NEW_FILE},
		{"workbench.action.newWindow", STR_WORKBENCH_COMMAND_NEW_WINDOW},
		{"workbench.action.files.openFile", STR_WORKBENCH_COMMAND_OPEN_FILE},
		{"workbench.action.openWorkspace", STR_WORKBENCH_COMMAND_OPEN_WORKSPACE},
		{"workbench.action.openRecent", STR_WORKBENCH_COMMAND_OPEN_RECENT},
		{"workbench.action.clearRecentFiles", STR_WORKBENCH_COMMAND_CLEAR_RECENT},
		{"workbench.action.addRootFolder", STR_WORKBENCH_COMMAND_ADD_ROOT_FOLDER},
		{"workbench.action.saveWorkspaceAs", STR_WORKBENCH_COMMAND_SAVE_WORKSPACE_AS},
		{"workbench.action.duplicateWorkspaceInNewWindow", STR_WORKBENCH_COMMAND_DUPLICATE_WORKSPACE},
		{"workbench.action.files.save", STR_WORKBENCH_COMMAND_SAVE},
		{"workbench.action.files.saveAs", STR_WORKBENCH_COMMAND_SAVE_AS},
		{"workbench.action.files.saveAll", STR_WORKBENCH_COMMAND_SAVE_ALL},
		{"workbench.action.files.revert", STR_WORKBENCH_COMMAND_REVERT},
		{"workbench.action.closeActiveEditor", STR_WORKBENCH_COMMAND_CLOSE_EDITOR},
		{"workbench.action.closeFolder", STR_WORKBENCH_COMMAND_CLOSE_FOLDER},
		{"workbench.action.closeWindow", STR_WORKBENCH_COMMAND_CLOSE_WINDOW},
		{"workbench.action.quit", STR_WORKBENCH_COMMAND_QUIT},
		{"notifications.showList", STR_WORKBENCH_COMMAND_SHOW_NOTIFICATIONS},
		{"notifications.hideList", STR_WORKBENCH_COMMAND_HIDE_NOTIFICATIONS},
		{"workbench.action.toggleStatusbarVisibility", STR_WORKBENCH_COMMAND_TOGGLE_STATUSBAR},
		{"latex-workshop.build", STR_WORKBENCH_TEX_BUILD},
		{"latex-workshop.view", STR_WORKBENCH_TEX_VIEW},
		{"markdown.showPreview", STR_WORKBENCH_COMMAND_MARKDOWN_PREVIEW},
		{"markdown.showPreviewToSide", STR_WORKBENCH_COMMAND_MARKDOWN_PREVIEW_SIDE},
		{"markdown.showLockedPreviewToSide", STR_WORKBENCH_COMMAND_MARKDOWN_LOCKED_SIDE},
		{"markdown.showSource", STR_WORKBENCH_COMMAND_MARKDOWN_SOURCE},
		{"markdown.showPreviewSecuritySelector", STR_WORKBENCH_COMMAND_MARKDOWN_SECURITY},
		{"markdown.preview.refresh", STR_WORKBENCH_COMMAND_MARKDOWN_REFRESH},
		{"markdown.preview.toggleLock", STR_WORKBENCH_COMMAND_MARKDOWN_TOGGLE_LOCK},
		{"markdown.reopenAsPreview", STR_WORKBENCH_COMMAND_MARKDOWN_REOPEN_PREVIEW},
		{"markdown.reopenAsSource", STR_WORKBENCH_COMMAND_MARKDOWN_REOPEN_SOURCE},
		{"markdown.togglePreview", STR_WORKBENCH_COMMAND_MARKDOWN_TOGGLE},
		{"git.init", STR_WORKBENCH_COMMAND_GIT_INIT}, {"git.clone", STR_WORKBENCH_COMMAND_GIT_CLONE},
		{"git.cloneRecursive", STR_WORKBENCH_COMMAND_GIT_CLONE_RECURSIVE}, {"git.checkout", STR_WORKBENCH_COMMAND_GIT_CHECKOUT},
		{"git.checkoutDetached", STR_WORKBENCH_COMMAND_GIT_CHECKOUT_DETACHED}, {"git.branch", STR_WORKBENCH_COMMAND_GIT_BRANCH},
		{"git.branchFrom", STR_WORKBENCH_COMMAND_GIT_BRANCH_FROM}, {"git.openChange", STR_WORKBENCH_COMMAND_GIT_OPEN_CHANGE},
		{"git.stage", STR_WORKBENCH_COMMAND_GIT_STAGE}, {"git.stageAll", STR_WORKBENCH_COMMAND_GIT_STAGE_ALL},
		{"git.unstage", STR_WORKBENCH_COMMAND_GIT_UNSTAGE}, {"git.unstageAll", STR_WORKBENCH_COMMAND_GIT_UNSTAGE_ALL},
		{"git.clean", STR_WORKBENCH_COMMAND_GIT_CLEAN}, {"git.cleanAll", STR_WORKBENCH_COMMAND_GIT_CLEAN_ALL},
		{"git.commitStaged", STR_WORKBENCH_COMMAND_GIT_COMMIT_STAGED},
		{"git.openHEADFile", STR_WORKBENCH_GIT_REMOTE_OPEN_HEAD_COMMAND},
		{"git.stash", STR_WORKBENCH_COMMAND_GIT_STASH},
		{"git.stashApply", STR_WORKBENCH_COMMAND_GIT_STASH_APPLY},
		{"git.stashPop", STR_WORKBENCH_COMMAND_GIT_STASH_POP},
		{"git.commit", STR_WORKBENCH_COMMAND_GIT_COMMIT}, {"git.commitAmend", STR_WORKBENCH_COMMAND_GIT_COMMIT_AMEND},
		{"git.undoCommit", STR_WORKBENCH_COMMAND_GIT_UNDO_COMMIT}, {"git.stageSelectedRanges", STR_WORKBENCH_COMMAND_GIT_STAGE_RANGES},
		{"git.unstageSelectedRanges", STR_WORKBENCH_COMMAND_GIT_UNSTAGE_RANGES}, {"git.fetch", STR_WORKBENCH_COMMAND_GIT_FETCH},
		{"git.fetchPrune", STR_WORKBENCH_COMMAND_GIT_FETCH_PRUNE}, {"git.fetchAll", STR_WORKBENCH_COMMAND_GIT_FETCH_ALL},
		{"git.pull", STR_WORKBENCH_COMMAND_GIT_PULL}, {"git.pullRebase", STR_WORKBENCH_COMMAND_GIT_PULL_REBASE},
		{"git.push", STR_WORKBENCH_COMMAND_GIT_PUSH}, {"git.sync", STR_WORKBENCH_COMMAND_GIT_SYNC},
		{"git.syncRebase", STR_WORKBENCH_COMMAND_GIT_SYNC_REBASE}, {"git.publish", STR_WORKBENCH_COMMAND_GIT_PUBLISH},
		{"explorer.newFile", STR_WORKBENCH_COMMAND_EXPLORER_NEW_FILE}, {"explorer.newFolder", STR_WORKBENCH_COMMAND_EXPLORER_NEW_FOLDER},
		{"explorer.refresh", STR_WORKBENCH_COMMAND_EXPLORER_REFRESH}, {"explorer.collapseFolders", STR_WORKBENCH_COMMAND_EXPLORER_COLLAPSE},
		{"renameFile", STR_WORKBENCH_COMMAND_EXPLORER_RENAME}, {"moveFileToTrash", STR_WORKBENCH_COMMAND_EXPLORER_TRASH},
		{"deleteFile", STR_WORKBENCH_COMMAND_EXPLORER_DELETE}, {"copyFilePath", STR_WORKBENCH_COMMAND_EXPLORER_COPY_PATH},
		{"copyRelativeFilePath", STR_WORKBENCH_COMMAND_EXPLORER_COPY_RELATIVE}, {"revealFileInOS", STR_WORKBENCH_COMMAND_EXPLORER_REVEAL},
		{"update.checkForUpdate", STR_WORKBENCH_COMMAND_UPDATE_CHECK}, {"update.downloadUpdate", STR_WORKBENCH_COMMAND_UPDATE_DOWNLOAD},
		{"update.installUpdate", STR_WORKBENCH_COMMAND_UPDATE_INSTALL}, {"update.restartToUpdate", STR_WORKBENCH_COMMAND_UPDATE_RESTART},
		{"update.showUpdateInfo", STR_WORKBENCH_COMMAND_UPDATE_INFO}, {"update.checking", STR_WORKBENCH_COMMAND_UPDATE_CHECKING},
		{"update.downloading", STR_WORKBENCH_COMMAND_UPDATE_DOWNLOADING}, {"update.updating", STR_WORKBENCH_COMMAND_UPDATE_UPDATING},
		{"update.cancelling", STR_WORKBENCH_COMMAND_UPDATE_CANCELLING}, {"update", STR_WORKBENCH_COMMAND_UPDATE_INDICATOR},
		{"workbench.action.tasks.runTask", STR_WORKBENCH_COMMAND_TASKS_RUN_TASK},
		{"workbench.action.tasks.build", STR_WORKBENCH_COMMAND_TASKS_BUILD},
		{"workbench.action.tasks.test", STR_WORKBENCH_COMMAND_TASKS_TEST},
		{"workbench.action.tasks.showLog", STR_WORKBENCH_COMMAND_TASKS_SHOW_LOG},
		{"editor.action.marker.nextInFiles", STR_WORKBENCH_COMMAND_MARKER_NEXT_IN_FILES},
		{"editor.action.marker.prevInFiles", STR_WORKBENCH_COMMAND_MARKER_PREV_IN_FILES},
		{"editor.action.marker.next", STR_WORKBENCH_COMMAND_MARKER_NEXT},
		{"editor.action.marker.prev", STR_WORKBENCH_COMMAND_MARKER_PREV},
		{"workbench.output.action.clearOutput", STR_WORKBENCH_PANEL_OUTPUT_CLEAR},
		{"workbench.output.action.toggleAutoScroll", STR_WORKBENCH_PANEL_OUTPUT_TOGGLE_AUTO_SCROLL},
		{"workbench.action.openActiveLogOutputFile", STR_WORKBENCH_PANEL_OUTPUT_OPEN_IN_EDITOR},
		{"workbench.action.saveActiveLogOutputAs", STR_WORKBENCH_PANEL_OUTPUT_SAVE_AS},
		{"workbench.action.showOutputChannels", STR_WORKBENCH_COMMAND_SHOW_OUTPUT_CHANNELS},
	};
	for (const auto& [id, resourceId] : kTitles) if (id == commandId) return resourceId;
	return 0;
}

std::optional<std::string> ResolveUpdateIndicatorCommand(const WorkbenchContextKeySnapshot& context)
{
	const auto found = context.values.find("updateState");
	if (found == context.values.end()) return std::nullopt;
	const auto* state = std::get_if<std::string>(&found->second);
	if (state == nullptr) return std::nullopt;
	// Upstream's `updateTitleBarEntry.ts` maps exactly these three states to
	// exactly these three commands. Every other state - `idle`, `disabled`, the
	// four progress states - has no entry at all, so it resolves to nothing
	// rather than to a nearest-looking action.
	if (*state == "available for download") return std::string("update.downloadNow");
	if (*state == "downloaded") return std::string("update.install");
	if (*state == "ready") return std::string("update.restart");
	return std::nullopt;
}

bool WorkbenchCommandRegistry::IsValidCommandId(std::string_view value) noexcept
{
	return !value.empty() && value.size() <= kMaxWorkbenchCommandIdLength && value.find('\0') == std::string_view::npos;
}

class WorkbenchCommandRegistry::Entry final {
public:
	enum class Title { Builtin, Supplied };

	// Resolve presentation metadata at construction. No lookup can change a
	// published descriptor, including when the selected language changes.
	Entry(const WorkbenchCommandDescriptor& source, WorkbenchCommandExecutor local,
		WorkbenchCommandArgumentExecutor arguments, WorkbenchCommandExecutor remote = {},
		WorkbenchCommandArgumentExecutor remoteArguments = {}, Title title = Title::Builtin)
		: descriptor{ source.id, source.title, source.owner, source.whenClause, source.enablementClause,
			source.executorTarget, source.surfaceBindings,
			source.titleResourceId || title == Title::Supplied ? source.titleResourceId
				: ResolveBuiltinWorkbenchCommandTitleResourceId(source.id) }
		, executor(std::move(local)), argumentExecutor(std::move(arguments))
		, remoteExecutor(std::move(remote)), remoteArgumentExecutor(std::move(remoteArguments)) {}

	const WorkbenchCommandDescriptor descriptor;

private:
	friend class WorkbenchCommandRegistry;

	//! At most one of the two is ever bound. A command with neither is the
	//! sanctioned typed Unsupported boundary.
	WorkbenchCommandExecutor executor;
	WorkbenchCommandArgumentExecutor argumentExecutor;
	//! Exclusive dispatch for a remote window. Never retry a local executor.
	WorkbenchCommandExecutor remoteExecutor;
	WorkbenchCommandArgumentExecutor remoteArgumentExecutor;
};

// Each index pins the immutable entry that owns its string views. Preallocate
// all nodes before locking, then commit all three indexes as one revision.
// Retired callbacks may reenter the registry, so release them after unlocking.
class WorkbenchCommandRegistry::Catalog final {
	using Record = std::shared_ptr<const Entry>;
	using Slot = std::pair<EWorkbenchCommandSurface, std::string_view>;
	using Commands = std::map<std::string_view, Record, std::less<>>;
	using Slots = std::map<Slot, Record>;
	using Aliases = std::map<std::int32_t, Record>;
	using Status = EWorkbenchCommandRegistrationStatus;

public:
	[[nodiscard]] WorkbenchCommandRegistrationResult Publish(std::vector<Entry> batch)
	{
		Commands commands;
		Slots slots;
		Aliases aliases;
		for (auto& candidate : batch) {
			if (!IsValidDescriptor(candidate.descriptor)) return { Status::Invalid, Revision() };
			const auto record = std::make_shared<const Entry>(std::move(candidate));
			const auto& descriptor = record->descriptor;
			if (!commands.emplace(descriptor.id, record).second) return { Status::Conflict, Revision() };
			for (const auto& binding : descriptor.surfaceBindings) {
				if (!slots.emplace(Slot{ binding.surface, binding.slotId }, record).second) {
					return { Status::Conflict, Revision() };
				}
				// A menu and a keybinding for the same command may share an alias.
				if (binding.legacyFunctionCode) {
					const auto [it, inserted] = aliases.emplace(*binding.legacyFunctionCode, record);
					if (!inserted && it->second != record) return { Status::Conflict, Revision() };
				}
			}
		}

		std::lock_guard lock(m_mutex);
		if (Overlaps(m_commands, commands) || Overlaps(m_slots, slots) || Overlaps(m_aliases, aliases)) {
			return { Status::Conflict, m_revision };
		}
		m_commands.merge(commands);
		m_slots.merge(slots);
		m_aliases.merge(aliases);
		return { Status::Succeeded, ++m_revision };
	}

	[[nodiscard]] WorkbenchCommandRegistrationResult Remove(const WorkbenchCommandOwner& owner)
	{
		Commands retired;
		std::lock_guard lock(m_mutex);
		for (auto it = m_commands.begin(); it != m_commands.end();) {
			const auto& descriptor = it->second->descriptor;
			if (!(descriptor.owner == owner)) {
				++it;
				continue;
			}
			for (const auto& binding : descriptor.surfaceBindings) {
				m_slots.erase(Slot{ binding.surface, binding.slotId });
				if (binding.legacyFunctionCode) m_aliases.erase(*binding.legacyFunctionCode);
			}
			retired.insert(m_commands.extract(it++));
		}
		if (retired.empty()) return { Status::NotApplicable, m_revision };
		return { Status::Succeeded, ++m_revision };
	}

	[[nodiscard]] Record Retain(std::string_view id)
	{
		std::lock_guard lock(m_mutex);
		const auto found = m_commands.find(id);
		return found != m_commands.end() ? found->second : nullptr;
	}

	[[nodiscard]] Record Resolve(EWorkbenchCommandSurface surface, std::string_view slotId)
	{
		std::lock_guard lock(m_mutex);
		const auto found = m_slots.find(Slot{ surface, slotId });
		return found != m_slots.end() ? found->second : nullptr;
	}

	[[nodiscard]] Record Resolve(std::int32_t functionCode)
	{
		std::lock_guard lock(m_mutex);
		const auto found = m_aliases.find(functionCode);
		return found != m_aliases.end() ? found->second : nullptr;
	}

	[[nodiscard]] std::vector<Record> Snapshot(EWorkbenchCommandSurface surface)
	{
		std::lock_guard lock(m_mutex);
		std::vector<Record> records;
		records.reserve(m_commands.size());
		for (const auto& [id, record] : m_commands) {
			const auto& bindings = record->descriptor.surfaceBindings;
			if (std::any_of(bindings.begin(), bindings.end(), [surface](const auto& binding) {
				return binding.surface == surface;
			})) records.push_back(record);
		}
		return records;
	}

	[[nodiscard]] std::uint64_t Revision() noexcept
	{
		std::lock_guard lock(m_mutex);
		return m_revision;
	}

private:
	template<class Index>
	static bool Overlaps(const Index& existing, const Index& additions)
	{
		return std::any_of(additions.begin(), additions.end(), [&](const auto& item) {
			return existing.contains(item.first);
		});
	}

	std::mutex m_mutex;
	std::uint64_t m_revision{};
	Commands m_commands;
	Slots m_slots;
	Aliases m_aliases;
};

WorkbenchCommandRegistry::WorkbenchCommandRegistry() : m_catalog(std::make_unique<Catalog>()) {}
WorkbenchCommandRegistry::~WorkbenchCommandRegistry() = default;

WorkbenchCommandRegistrationResult WorkbenchCommandRegistry::Register(
	const WorkbenchCommandDescriptor& descriptor, WorkbenchCommandExecutor executor)
{
	std::vector<Entry> batch;
	batch.push_back(Entry{ descriptor, std::move(executor), {}, {}, {}, Entry::Title::Supplied });
	return RegisterAtomicBatch(std::move(batch));
}

WorkbenchCommandRegistrationResult WorkbenchCommandRegistry::RegisterWithArguments(
	const WorkbenchCommandDescriptor& descriptor, WorkbenchCommandArgumentExecutor executor)
{
	std::vector<Entry> batch;
	batch.push_back(Entry{ descriptor, {}, std::move(executor) });
	return RegisterAtomicBatch(std::move(batch));
}

WorkbenchCommandRegistrationResult WorkbenchCommandRegistry::RegisterBuiltinCommands(
	const WorkbenchBuiltinCommandExecutors& executors)
{
	std::vector<Entry> builtins{
		Entry{ MakeToggleSidebarDescriptor(), executors.toggleSidebarVisibility, {} },
		Entry{ MakeToggleMaximizedPanelDescriptor(), executors.toggleMaximizedPanel, {} },
		Entry{ MakeActivityBarLocationDescriptor(
			"workbench.action.activityBarLocation.default", "Move Activity Bar to Side"),
			executors.activityBarLocationDefault, {} },
		Entry{ MakeActivityBarLocationDescriptor(
			"workbench.action.activityBarLocation.top", "Move Activity Bar to Top"),
			executors.activityBarLocationTop, {} },
		Entry{ MakeActivityBarLocationDescriptor(
			"workbench.action.activityBarLocation.bottom", "Move Activity Bar to Bottom"),
			executors.activityBarLocationBottom, {} },
		Entry{ MakeExplorerDescriptor(), executors.showExplorer, {} },
		Entry{ MakeExtensionsDescriptor(), executors.showExtensions, {} },
		Entry{ MakeProblemsDescriptor(), executors.showProblems, {} },
		Entry{ MakeOutputDescriptor(), executors.toggleOutput, {} },
		Entry{ {
			"workbench.action.remote.showMenu", "Remote: Show Remote Menu", kBuiltinOwner,
			"workbenchReady", "workbenchReady", EWorkbenchCommandExecutorTarget::Layout,
			{{ EWorkbenchCommandSurface::CommandPalette, "workbench.action.remote.showMenu.palette", std::nullopt }}
		}, executors.remoteMenu, {} },
		Entry{ MakeShowCommandsDescriptor(), executors.showCommands, {} },
		Entry{ MakeOpenSettingsDescriptor(), executors.openSettings, {} },
		Entry{ MakeOpenFolderDescriptor(), executors.openFolder, {} },
		Entry{ MakeOpenGlobalKeybindingsDescriptor(), executors.openGlobalKeybindings, {} },
		Entry{ MakeColorThemeDescriptor(), executors.selectTheme, {} },
		Entry{ MakeNewUntitledFileDescriptor(), executors.newUntitledFile, {} },
		Entry{ MakeNewWindowDescriptor(), executors.newWindow, {} },
		Entry{ MakeOpenFileDescriptor(static_cast<bool>(executors.remoteOpenFile)),
			executors.openFile, {}, executors.remoteOpenFile },
		Entry{ MakeOpenWorkspaceDescriptor(), executors.openWorkspace, {} },
		Entry{ MakeOpenRecentDescriptor(), executors.openRecent, {} },
		Entry{ MakeClearRecentFilesDescriptor(), executors.clearRecentFiles, {} },
		Entry{ MakeAddRootFolderDescriptor(), executors.addRootFolder, {} },
		Entry{ MakeSaveWorkspaceAsDescriptor(), executors.saveWorkspaceAs, {} },
		Entry{ MakeDuplicateWorkspaceDescriptor(), executors.duplicateWorkspaceInNewWindow, {} },
		Entry{ MakeSaveDescriptor(), executors.save, {} },
		Entry{ MakeSaveAsDescriptor(static_cast<bool>(executors.remoteSaveAs)),
			executors.saveAs, {}, executors.remoteSaveAs },
		Entry{ MakeSaveAllDescriptor(), executors.saveAll, {} },
		Entry{ MakeRevertDescriptor(), executors.revert, {} },
		Entry{ MakeCloseActiveEditorDescriptor(), executors.closeActiveEditor, {} },
		Entry{ MakeCloseFolderDescriptor(), executors.closeFolder, {} },
		Entry{ MakeCloseWindowDescriptor(), executors.closeWindow, {} },
		Entry{ MakeQuitDescriptor(), executors.quit, {} },
		Entry{ MakeShowNotificationsDescriptor(), executors.showNotifications, {} },
		Entry{ MakeHideNotificationsDescriptor(), executors.hideNotifications, {} },
		Entry{ MakeToggleStatusbarDescriptor(), executors.toggleStatusbarVisibility, {} },
		Entry{ MakeDocumentPreviewDescriptor("latex-workshop.build", "LaTeX Workshop: Build LaTeX project", false),
			executors.texBuild, {} },
		Entry{ MakeDocumentPreviewDescriptor("latex-workshop.view", "LaTeX Workshop: View LaTeX PDF", false),
			executors.texView, {} },
		Entry{ MakeDocumentPreviewDescriptor("markdown.showPreview", "Markdown: Open Preview", false),
			executors.markdownShowPreview, {} },
		Entry{ MakeDocumentPreviewDescriptor("markdown.showPreviewToSide", "Markdown: Open Preview to the Side", true),
			executors.markdownShowPreviewToSide, {} },
		Entry{ MakeDocumentPreviewDescriptor("markdown.showLockedPreviewToSide", "Markdown: Open Locked Preview to the Side", false),
			executors.markdownShowLockedPreviewToSide, {} },
		Entry{ MakeDocumentPreviewDescriptor("markdown.showSource", "Markdown: Show Source", false),
			executors.markdownShowSource, {} },
		Entry{ MakeDocumentPreviewDescriptor("markdown.showPreviewSecuritySelector", "Markdown: Change Preview Security Settings", false),
			executors.markdownShowPreviewSecuritySelector, {} },
		Entry{ MakeDocumentPreviewDescriptor("markdown.preview.refresh", "Markdown: Refresh Preview", false),
			executors.markdownPreviewRefresh, {} },
		Entry{ MakeDocumentPreviewDescriptor("markdown.preview.toggleLock", "Markdown: Toggle Locked Preview", false),
			executors.markdownPreviewToggleLock, {} },
		Entry{ MakeDocumentPreviewDescriptor("markdown.reopenAsPreview", "Markdown: Reopen with Preview", false),
			executors.markdownReopenAsPreview, {} },
		Entry{ MakeDocumentPreviewDescriptor("markdown.reopenAsSource", "Markdown: Reopen with Text Editor", false),
			executors.markdownReopenAsSource, {} },
		Entry{ MakeDocumentPreviewDescriptor("markdown.togglePreview", "Markdown: Toggle Preview", true),
			executors.markdownTogglePreview, {} },
		// Titles are upstream's own `ApiCommand` descriptions, verbatim.
		Entry{ MakeApiCommandDescriptor("vscode.diff",
				   "Opens the provided resources in the diff editor to compare their contents.",
				   static_cast<bool>(executors.remoteVscodeDiff)),
			{}, executors.vscodeDiff, {}, executors.remoteVscodeDiff },
		Entry{ MakeApiCommandDescriptor("vscode.open", "Opens the provided resource in the editor.",
				   static_cast<bool>(executors.remoteVscodeOpen)),
			{}, executors.vscodeOpen, {}, executors.remoteVscodeOpen },
		Entry{ MakeApiCommandDescriptor("vscode.openFolder", "Opens a folder as a workspace."),
			{}, executors.vscodeOpenFolder },
	};
	for (const auto& command : kDebugCommands) {
		const std::string id(command.id);
		std::vector<WorkbenchCommandSurfaceBinding> surfaces{
			{ EWorkbenchCommandSurface::CommandPalette, id + ".palette", std::nullopt },
			{ EWorkbenchCommandSurface::Keybinding, id + ".key", std::nullopt },
		};
		if (command.id == editor::command_ids::ShowDebug) {
			surfaces.push_back({ EWorkbenchCommandSurface::ActivityBar, id + ".activity", std::nullopt });
		}
		WorkbenchCommandExecutor executor;
		if (executors.debugCommand) {
			executor = [dispatch = executors.debugCommand, commandId = command.id] { return dispatch(commandId); };
		}
		builtins.push_back(Entry{
			{ id, std::string(command.title), kBuiltinOwner, kLocalWorkbenchReady, std::string(command.enablement),
				EWorkbenchCommandExecutorTarget::Debug, std::move(surfaces) },
			std::move(executor), {}
		});
	}
	return RegisterAtomicBatch(std::move(builtins));
}

WorkbenchCommandRegistrationResult WorkbenchCommandRegistry::RegisterGitCommands(
	const WorkbenchGitCommandExecutors& executors)
{
	// Command IDs, contribution shapes, and enablement follow upstream. The
	// descriptor keeps its English fallback while the composition root resolves
	// the registered title resource through the selected language DLL.
	// (`command.init`, `command.clone`, `command.cloneRecursive`, `command.checkout`,
	// `command.checkoutDetached`, `command.branch`,
	// `command.branchFrom`, `command.openChange`, `command.stage`, `command.stageAll`,
	// `command.unstage`, `command.unstageAll`, `command.clean`,
	// `command.cleanAll`, `command.commit`, `command.commitAmend`,
	// `command.undoCommit`, `command.stageSelectedRanges`,
	// `command.unstageSelectedRanges`, `command.fetch`, `command.fetchPrune`,
	// `command.fetchAll`, `command.pull`, `command.pullRebase`, `command.push`,
	// `command.sync`, `command.syncRebase`, `command.publish`), prefixed with the
	// `Git` category `package.json` declares for every one of them.
	// Only these explicit dual-provider bindings may dispatch to Linux.
	// Resource arguments supplied by a local extension must never name Linux operands.
	const auto gitCommand = [&](std::string id, std::string title, WorkbenchCommandExecutor local,
		WorkbenchCommandArgumentExecutor arguments) {
		WorkbenchCommandExecutor remote;
		if (const auto& run = executors.remoteGit) remote = [run, id] { return run(id); };
		const auto provider = remote ? GitProvider::Both : GitProvider::Local;
		return Entry{ MakeGitDescriptor(std::move(id), std::move(title), provider),
			std::move(local), std::move(arguments), std::move(remote) };
	};
	std::vector<Entry> commands{
		Entry{ MakeGitAlwaysAvailableDescriptor("git.init", "Git: Initialize Repository"),
			{}, executors.init },
		Entry{ MakeGitAlwaysAvailableDescriptor("git.clone", "Git: Clone"), executors.clone, {} },
		Entry{ MakeGitAlwaysAvailableDescriptor("git.cloneRecursive", "Git: Clone (Recursive)"),
			executors.cloneRecursive, {} },
		gitCommand("git.checkout", "Git: Checkout to...", executors.checkout, {}),
		Entry{ MakeGitDescriptor("git.checkoutDetached", "Git: Checkout to (Detached)..."),
			executors.checkoutDetached, {} },
		gitCommand("git.branch", "Git: Create Branch...", executors.branch, {}),
		Entry{ MakeGitDescriptor("git.branchFrom", "Git: Create Branch From..."), executors.branchFrom, {} },
		gitCommand("git.openChange", "Git: Open Changes", {}, executors.openChange),
		gitCommand("git.stage", "Git: Stage Changes", {}, executors.stage),
		Entry{ MakeGitDescriptor("git.stageAll", "Git: Stage All Changes"), executors.stageAll, {} },
		gitCommand("git.unstage", "Git: Unstage Changes", {}, executors.unstage),
		Entry{ MakeGitDescriptor("git.unstageAll", "Git: Unstage All Changes"), executors.unstageAll, {} },
		Entry{ MakeGitDescriptor("git.clean", "Git: Discard Changes"), {}, executors.clean },
		Entry{ MakeGitDescriptor("git.cleanAll", "Git: Discard All Changes"), executors.cleanAll, {} },
		gitCommand("git.commit", "Git: Commit", {}, executors.commit),
		Entry{ MakeGitDescriptor("git.commitAmend", "Git: Amend Commit"), executors.commitAmend, {} },
		Entry{ MakeGitDescriptor("git.undoCommit", "Git: Undo Last Commit"), executors.undoCommit, {} },
		Entry{ MakeGitDiffEditorDescriptor("git.stageSelectedRanges", "Git: Stage Selected Ranges"),
			executors.stageSelectedRanges, {} },
		Entry{ MakeGitDiffEditorDescriptor("git.unstageSelectedRanges", "Git: Unstage Selected Ranges"),
			executors.unstageSelectedRanges, {} },
		gitCommand("git.fetch", "Git: Fetch", executors.fetch, {}),
		Entry{ MakeGitDescriptor("git.fetchPrune", "Git: Fetch (Prune)"), executors.fetchPrune, {} },
		Entry{ MakeGitDescriptor("git.fetchAll", "Git: Fetch from All Remotes"), executors.fetchAll, {} },
		gitCommand("git.pull", "Git: Pull", executors.pull, {}),
		gitCommand("git.pullRebase", "Git: Pull (Rebase)", executors.pullRebase, {}),
		gitCommand("git.push", "Git: Push", executors.push, {}),
		gitCommand("git.sync", "Git: Sync", executors.sync, {}),
		gitCommand("git.syncRebase", "Git: Sync (Rebase)", executors.syncRebase, {}),
		Entry{ MakeGitDescriptor("git.publish", "Git: Publish Branch..."), executors.publish, {} },
		gitCommand("git.refresh", "Git: Refresh", executors.refresh, {}),
		Entry{ MakeGitAlwaysAvailableDescriptor("git.showOutput", "Git: Show Git Output"),
			executors.showOutput, {} },
		Entry{ MakeGitDescriptor("git.copyCommitId", "Git: Copy Commit Hash"), {},
			executors.copyCommitId },
		Entry{ MakeGitDescriptor("git.copyCommitMessage", "Git: Copy Commit Message"), {},
			executors.copyCommitMessage },
	};
	if (const auto& run = executors.remoteGit) {
		const auto addRemote = [&](std::string id, std::string title) {
			commands.push_back(Entry{ MakeGitDescriptor(id, std::move(title), GitProvider::Remote),
				{}, {}, [run, id] { return run(id); } });
		};
		addRemote("git.commitStaged", "Git: Commit Staged");
		addRemote("git.openHEADFile", "Git: Open File (HEAD)");
		addRemote("git.stash", "Git: Stash");
		addRemote("git.stashApply", "Git: Apply Stash...");
		addRemote("git.stashPop", "Git: Pop Stash...");
	}
	return RegisterAtomicBatch(std::move(commands));
}

WorkbenchCommandRegistrationResult WorkbenchCommandRegistry::RegisterExplorerCommands(
	const WorkbenchExplorerCommandExecutors& executors)
{
	// IDs, contribution shapes, and command semantics follow upstream. The native
	// composition resolves each registered title through Sakura's selected language
	// DLL, retaining the descriptor's English text only as a headless fallback.
	// and the labels from `fileActions.ts` (`NEW_FILE_LABEL`, `NEW_FOLDER_LABEL`,
	// `TRIGGER_RENAME_LABEL`, `MOVE_FILE_TO_TRASH_LABEL`), the rename/delete IDs
	// and "Delete Permanently" from `fileActions.contribution.ts`, "Copy Path"/
	// "Copy Relative Path" from `fileConstants.ts`'s commands, and the Windows
	// branch of `REVEAL_IN_OS_LABEL` from the electron-browser contribution.
	// Bind the ID, label and operation together. An absent executor stays
	// unsupported even when the other removal operation is available.
	const auto removal = [&executors](EExplorerRemoval operation) {
		const bool permanent = operation == EExplorerRemoval::Permanent;
		const auto& handler = permanent ? executors.removePermanently : executors.moveFileToTrash;
		WorkbenchCommandArgumentExecutor invoke;
		if (handler) {
			invoke = [handler, operation](std::string_view arguments) { return handler(arguments, operation); };
		}
		return Entry{ MakeExplorerResourceDescriptor(
				std::string(permanent ? kDeleteFileCommandId : kMoveFileToTrashCommandId),
				permanent ? "Delete Permanently" : "Delete", EExplorerCommandSurfaces::MenuAndKey),
			{}, std::move(invoke) };
	};

	std::vector<Entry> commands{
		Entry{ MakeExplorerViewTitleDescriptor(
				std::string(kCreateFileFromExplorerCommandId), "New File..."),
			executors.createFileFromExplorer, {} },
		Entry{ MakeExplorerViewTitleDescriptor(
				std::string(kCreateFolderFromExplorerCommandId), "New Folder..."),
			executors.createFolderFromExplorer, {} },
		Entry{ MakeExplorerViewTitleDescriptor(
				std::string(kRefreshFilesExplorerCommandId), "Refresh Explorer"),
			executors.refreshFilesExplorer, {} },
		Entry{ MakeExplorerViewTitleDescriptor(
				std::string(kCollapseExplorerFoldersCommandId), "Collapse Folders in Explorer"),
			executors.collapseExplorerFolders, {} },
		Entry{ MakeExplorerResourceDescriptor("explorer.newFile", "New File...",
				EExplorerCommandSurfaces::MenuOnly),
			{}, executors.newFile },
		Entry{ MakeExplorerResourceDescriptor("explorer.newFolder", "New Folder...",
				EExplorerCommandSurfaces::MenuOnly),
			{}, executors.newFolder },
		Entry{ MakeExplorerResourceDescriptor("renameFile", "Rename...",
				EExplorerCommandSurfaces::MenuAndKey),
			{}, executors.renameFile },
		removal(EExplorerRemoval::RecycleBin),
		removal(EExplorerRemoval::Permanent),
		Entry{ MakeExplorerResourceDescriptor("copyFilePath", "Copy Path",
				EExplorerCommandSurfaces::MenuKeyAndPalette),
			{}, executors.copyFilePath },
		Entry{ MakeExplorerResourceDescriptor("copyRelativeFilePath", "Copy Relative Path",
				EExplorerCommandSurfaces::MenuKeyAndPalette),
			{}, executors.copyRelativeFilePath },
		Entry{ MakeExplorerResourceDescriptor("revealFileInOS", "Reveal in File Explorer",
				EExplorerCommandSurfaces::MenuKeyAndPalette),
			{}, executors.revealFileInOS },
	};
	return RegisterAtomicBatch(std::move(commands));
}

WorkbenchCommandRegistrationResult WorkbenchCommandRegistry::RegisterUpdateCommands(
	const WorkbenchUpdateCommandExecutors& executors)
{
	// Command IDs, state gates, and menu shape follow upstream. User-facing titles
	// are selected at render time from the language resource. The trailing `(1)` on
	// three gear entries is upstream's literal text, not a placeholder: it is the
	// badge count VS Code shows beside the gear, spelled out in the menu label.
	std::vector<Entry> commands{
		Entry{ MakeUpdatePaletteDescriptor("update.checkForUpdate", "Check for Updates...", "idle"),
			executors.checkForUpdates, {} },
		Entry{ MakeUpdatePaletteDescriptor("update.downloadUpdate", "Download Update", "available for download"),
			executors.downloadUpdate, {} },
		Entry{ MakeUpdatePaletteDescriptor("update.installUpdate", "Install Update", "downloaded"),
			executors.applyUpdate, {} },
		Entry{ MakeUpdatePaletteDescriptor("update.restartToUpdate", "Restart to Update", "ready"),
			executors.quitAndInstall, {} },
		// Deliberately gated on `workbenchReady` rather than on a state. What this
		// command shows is what the editor currently knows about updating, which
		// is a meaningful answer in every state - including `disabled` and a state
		// that just failed, where it is the only way to read the diagnostic.
		Entry{ WorkbenchCommandDescriptor{
				   "update.showUpdateInfo", "Show Update Info", kBuiltinOwner,
				   "workbenchReady", "workbenchReady", EWorkbenchCommandExecutorTarget::Editor,
				   { { EWorkbenchCommandSurface::CommandPalette, "update.showUpdateInfo.palette", std::nullopt } } },
			executors.showUpdateInfo, {} },

		Entry{ MakeUpdateMenuDescriptor("update.check", "Check for Updates...", "idle", true),
			executors.checkForUpdates, {} },
		Entry{ MakeUpdateMenuDescriptor("update.checking", "Checking for Updates...", "checking for updates", false),
			{}, {} },
		Entry{ MakeUpdateMenuDescriptor("update.downloadNow", "Download Update (1)", "available for download", true),
			executors.downloadUpdate, {} },
		Entry{ MakeUpdateMenuDescriptor("update.downloading", "Downloading Update...", "downloading", false),
			{}, {} },
		Entry{ MakeUpdateMenuDescriptor("update.install", "Install Update... (1)", "downloaded", true),
			executors.applyUpdate, {} },
		Entry{ MakeUpdateMenuDescriptor("update.updating", "Installing Update...", "updating", false), {}, {} },
		Entry{ MakeUpdateMenuDescriptor("update.cancelling", "Cancelling Update...", "cancelling", false), {}, {} },
		Entry{ MakeUpdateMenuDescriptor("update.restart", "Restart to Update (1)", "ready", true),
			executors.quitAndInstall, {} },

		// The title-bar entry itself. No executor: `Execute` delegates it to
		// whichever of the three actionable commands the current state selects.
		Entry{ WorkbenchCommandDescriptor{
				   std::string(kUpdateIndicatorCommandId), "Update", kBuiltinOwner,
				   std::string(kUpdateIndicatorWhenClause), std::string(kUpdateIndicatorWhenClause),
				   EWorkbenchCommandExecutorTarget::Editor,
				   { { EWorkbenchCommandSurface::Menu, "workbench.titleBar.update", std::nullopt } } },
			{}, {} },
	};
	return RegisterAtomicBatch(std::move(commands));
}

WorkbenchCommandRegistrationResult WorkbenchCommandRegistry::RegisterTaskCommands(
	const WorkbenchTaskCommandExecutors& executors)
{
	// Command IDs, contribution shapes, and titles follow upstream's
	// `abstractTaskService.ts` and `task.contribution.ts`. `runTask` and
	// `build` reach the Terminal menu; every command reaches the Command
	// Palette; only `build` binds `Ctrl+Shift+B`, carried here as the integer
	// compatibility alias the native keybinding table dispatches.
	const auto task = [&](std::string_view command, std::string title, bool menu, bool keybinding,
		const WorkbenchCommandExecutor& local) {
		WorkbenchCommandExecutor remote;
		if (const auto& run = executors.remoteTask) {
			remote = [run, id = std::string(command)] { return run(id); };
		}
		// Choose the scope from the host capability before transferring its
		// callable to Entry. Palette visibility and dispatch must agree.
		const auto descriptor = MakeTerminalTargetCommandDescriptor(std::string(command),
			std::move(title), menu, keybinding, static_cast<bool>(executors.remoteTask));
		return Entry{ descriptor, local, {}, std::move(remote) };
	};
	std::vector<Entry> commands{
		task(kTasksRunTaskCommandId, "Tasks: Run Task", true, false, executors.runTask),
		task(kTasksBuildCommandId, "Tasks: Run Build Task", true, true, executors.build),
		task(kTasksTestCommandId, "Tasks: Run Test Task", false, false, executors.test),
		task(kTasksShowLogCommandId, "Tasks: Show Task Log", false, false, executors.showLog),
	};
	return RegisterAtomicBatch(std::move(commands));
}

WorkbenchCommandRegistrationResult WorkbenchCommandRegistry::RegisterTerminalCommands(
	const WorkbenchTerminalCommandExecutors& executors)
{
	// Upstream terminalActions.ts registers both actions in the Terminal category.
	std::vector<Entry> commands{
		Entry{ MakeTerminalTargetCommandDescriptor(std::string(kTerminalUnsplitCommandId), "Terminal: Unsplit Terminal", false, false),
			executors.unsplit, {} },
		Entry{ MakeTerminalTargetCommandDescriptor(std::string(kTerminalJoinCommandId), "Terminal: Join Terminals...", false, false),
			executors.join, {} },
	};
	return RegisterAtomicBatch(std::move(commands));
}

WorkbenchCommandRegistrationResult WorkbenchCommandRegistry::RegisterProblemsViewCommands(
	const WorkbenchProblemsViewCommandExecutors& executors)
{
	// IDs, titles, and surfaces follow upstream `markers.ts` and
	// `markers.contribution.ts`. Upstream's ProblemsPanelContext entries map to
	// the Menu surface (they are menus, not palette entries), the
	// viewFilterSubmenu and `MenuId.ViewTitle` contributions map to ViewTitle,
	// and the keybinding-registered rules keep a Keybinding slot with no
	// integer alias because the native view handles those chords itself.
	// `problemFocus`-style when clauses are context keys this provider does
	// not publish, so every descriptor uses `workbenchReady`.
	const auto descriptor = [](std::string id, std::string title,
		std::vector<WorkbenchCommandSurfaceBinding> bindings) {
		return WorkbenchCommandDescriptor{
			std::move(id), std::move(title), kBuiltinOwner,
			"workbenchReady", "workbenchReady",
			EWorkbenchCommandExecutorTarget::LegacyNative, std::move(bindings)
		};
	};
	const auto keyBinding = [](std::string_view id) {
		return std::vector<WorkbenchCommandSurfaceBinding>{
			{ EWorkbenchCommandSurface::Keybinding, std::string(id) + ".key", std::nullopt } };
	};
	const auto contextMenu = [](std::string_view id, const bool key) {
		std::vector<WorkbenchCommandSurfaceBinding> bindings{
			{ EWorkbenchCommandSurface::Menu, std::string(id) + ".context", std::nullopt } };
		if (key) {
			bindings.push_back(
				{ EWorkbenchCommandSurface::Keybinding, std::string(id) + ".key", std::nullopt });
		}
		return bindings;
	};
	constexpr std::string_view kMarkersView = "workbench.actions.workbench.panel.markers.view.";
	constexpr std::string_view kMarkersTreeView = "workbench.actions.treeView.workbench.panel.markers.view.";
	constexpr std::string_view kMarkersTableView = "workbench.actions.table.workbench.panel.markers.view.";
	const auto viewAction = [](std::string_view base, std::string_view name) {
		return std::vector<WorkbenchCommandSurfaceBinding>{
			{ EWorkbenchCommandSurface::ViewTitle, std::string(base) + std::string(name), std::nullopt } };
	};
	// `editor.action.marker.*` are upstream EditorActions (`EditorContextKeys.focus`
	// is not published here, so `workbenchReady` like the rest of this batch).
	// Their Keybinding slots carry the integer alias the native F8-family table
	// dispatches; `goMenu` is nullopt for the pair that has no Go-menu entry.
	const auto markerDescriptor = [](std::string id, std::string title,
		std::optional<std::string> goMenuSlot, std::int32_t functionCode) {
		std::vector<WorkbenchCommandSurfaceBinding> bindings{
			{ EWorkbenchCommandSurface::CommandPalette, id + ".palette", std::nullopt } };
		if (goMenuSlot) {
			bindings.push_back({ EWorkbenchCommandSurface::Menu, std::move(*goMenuSlot), std::nullopt });
		}
		bindings.push_back({ EWorkbenchCommandSurface::Keybinding, id + ".key", functionCode });
		return WorkbenchCommandDescriptor{
			std::move(id), std::move(title), kBuiltinOwner,
			"workbenchReady", "workbenchReady",
			EWorkbenchCommandExecutorTarget::Editor, std::move(bindings)
		};
	};
	std::vector<Entry> commands{
		Entry{ descriptor("problems.action.open", "Open", keyBinding("problems.action.open")),
			executors.open, {} },
		Entry{ descriptor("problems.action.openToSide", "Open to the Side",
			keyBinding("problems.action.openToSide")), executors.openToSide, {} },
		Entry{ descriptor("problems.action.copy", "Copy", contextMenu("problems.action.copy", true)),
			executors.copy, {} },
		Entry{ descriptor("problems.action.copyMessage", "Copy Message",
			contextMenu("problems.action.copyMessage", false)), executors.copyMessage, {} },
		Entry{ descriptor("problems.action.copyRelatedInformationMessage", "Copy Message",
			contextMenu("problems.action.copyRelatedInformationMessage", false)),
			executors.copyRelatedInformationMessage, {} },
		Entry{ descriptor("problems.action.clearFilterText", "Clear filters text",
			keyBinding("problems.action.clearFilterText")), executors.clearFilterText, {} },
		Entry{ descriptor("problems.action.focusFilter", "Focus problems filter",
			keyBinding("problems.action.focusFilter")), executors.focusFilter, {} },
		Entry{ descriptor("problems.action.focusProblemsFromFilter", "Focus problems view",
			keyBinding("problems.action.focusProblemsFromFilter")),
			executors.focusProblemsFromFilter, {} },
		Entry{ descriptor("problems.action.showMultilineMessage",
			"Problems: Show message in multiple lines",
			{ { EWorkbenchCommandSurface::CommandPalette,
				"problems.action.showMultilineMessage.palette", std::nullopt } }),
			executors.showMultilineMessage, {} },
		Entry{ descriptor("problems.action.showSinglelineMessage",
			"Problems: Show message in single line",
			{ { EWorkbenchCommandSurface::CommandPalette,
				"problems.action.showSinglelineMessage.palette", std::nullopt } }),
			executors.showSinglelineMessage, {} },
		Entry{ descriptor("problems.action.showQuickFixes", "Show fixes",
			keyBinding("problems.action.showQuickFixes")), executors.showQuickFixes, {} },
		Entry{ descriptor(std::string(kMarkersView) + "toggleErrors", "Show Errors",
			viewAction(kMarkersView, "toggleErrors")), executors.toggleErrors, {} },
		Entry{ descriptor(std::string(kMarkersView) + "toggleWarnings", "Show Warnings",
			viewAction(kMarkersView, "toggleWarnings")), executors.toggleWarnings, {} },
		Entry{ descriptor(std::string(kMarkersView) + "toggleInfos", "Show Infos",
			viewAction(kMarkersView, "toggleInfos")), executors.toggleInfos, {} },
		Entry{ descriptor(std::string(kMarkersView) + "toggleActiveFile", "Show Active File Only",
			viewAction(kMarkersView, "toggleActiveFile")), executors.toggleActiveFile, {} },
		Entry{ descriptor(std::string(kMarkersView) + "toggleExcludedFiles", "Show Excluded Files",
			viewAction(kMarkersView, "toggleExcludedFiles")),
			executors.toggleExcludedFiles, {} },
		Entry{ descriptor(std::string(kMarkersTreeView) + "collapseAll", "Collapse All",
			viewAction(kMarkersTreeView, "collapseAll")), executors.collapseAll, {} },
		Entry{ descriptor(std::string(kMarkersTableView) + "viewAsTree", "View as Tree",
			viewAction(kMarkersTableView, "viewAsTree")), executors.viewAsTree, {} },
		Entry{ descriptor(std::string(kMarkersTableView) + "viewAsTable", "View as Table",
			viewAction(kMarkersTableView, "viewAsTable")), executors.viewAsTable, {} },
		Entry{ descriptor("workbench.actions.view.toggleProblems",
			"Toggle Problems (Errors, Warnings, Infos)",
			{ { EWorkbenchCommandSurface::CommandPalette,
				"workbench.actions.view.toggleProblems.palette", std::nullopt } }),
			executors.toggleProblems, {} },
		Entry{ descriptor("workbench.action.showErrorsWarnings",
			"Focus Problems (Errors, Warnings, Infos)",
			keyBinding("workbench.action.showErrorsWarnings")),
			executors.showErrorsWarnings, {} },
		// Upstream `gotoError.ts`: the InFiles pair contributes to
		// `MenuId.MenubarGoMenu` group `6_problem_nav` with the short menu
		// titles "Next &&Problem"/"Previous &&Problem"; this registry carries
		// one title per command, so the Go-menu slot reuses the action title -
		// the same recorded per-surface-title simplification as Explorer's.
		// `editor.action.marker.next`/`prev` contribute only to the
		// MarkerNavigationWidget title menu, which does not exist here, so they
		// carry palette + keybinding surfaces alone.
		Entry{ markerDescriptor("editor.action.marker.nextInFiles",
			"Go to Next Problem in Files (Error, Warning, Info)",
			"editor.action.marker.nextInFiles.goMenu",
			kLegacyMarkerNextInFilesFunctionCode),
			executors.markerNextInFiles, {} },
		Entry{ markerDescriptor("editor.action.marker.prevInFiles",
			"Go to Previous Problem in Files (Error, Warning, Info)",
			"editor.action.marker.prevInFiles.goMenu",
			kLegacyMarkerPrevInFilesFunctionCode),
			executors.markerPrevInFiles, {} },
		Entry{ markerDescriptor("editor.action.marker.next",
			"Go to Next Problem (Error, Warning, Info)", {},
			kLegacyMarkerNextFunctionCode),
			executors.markerNext, {} },
		Entry{ markerDescriptor("editor.action.marker.prev",
			"Go to Previous Problem (Error, Warning, Info)", {},
			kLegacyMarkerPrevFunctionCode),
			executors.markerPrev, {} },
	};
	return RegisterAtomicBatch(std::move(commands));
}

WorkbenchCommandRegistrationResult WorkbenchCommandRegistry::RegisterOutputViewCommands(
	const WorkbenchOutputViewCommandExecutors& executors)
{
	// IDs, titles, and surfaces follow upstream `output.contribution.ts`. The
	// channel selector itself is a `SubmenuItemAction`, not a command, so the
	// ViewTitle surface carries only the three registered actions; the two
	// `...` overflow commands keep a ViewTitle slot of their own,
	// `showOutputChannels` is a palette-only Action2, and `clearFilterText` is
	// upstream's keybinding-only ViewAction (Escape while the filter has
	// focus), so it keeps a Keybinding slot with no integer alias like the
	// Problems key rules. `outputChannelFocus`-style when clauses are context
	// keys this provider does not publish, so every descriptor uses
	// `workbenchReady`.
	const auto descriptor = [](std::string id, std::string title,
		std::vector<WorkbenchCommandSurfaceBinding> bindings) {
		return WorkbenchCommandDescriptor{
			std::move(id), std::move(title), kBuiltinOwner,
			"workbenchReady", "workbenchReady",
			EWorkbenchCommandExecutorTarget::LegacyNative, std::move(bindings)
		};
	};
	const auto viewAction = [](std::string_view id) {
		return std::vector<WorkbenchCommandSurfaceBinding>{
			{ EWorkbenchCommandSurface::ViewTitle, std::string(id), std::nullopt } };
	};
	std::vector<Entry> commands{
		// Upstream also contributes clearOutput to `MenuId.CommandPalette` (and
		// to `MenuId.EditorContext` under `inOutput`, a surface this provider
		// does not have).
		Entry{ descriptor("workbench.output.action.clearOutput", "Clear Output",
			{ { EWorkbenchCommandSurface::ViewTitle,
				"workbench.output.action.clearOutput", std::nullopt },
				{ EWorkbenchCommandSurface::CommandPalette,
					"workbench.output.action.clearOutput.palette", std::nullopt } }),
			executors.clearOutput, {} },
		// Upstream's registered title is `Toggle Auto Scrolling`; the toggled
		// `outputScrollLock` state only swaps the tooltip to
		// `Turn Auto Scrolling On`.
		Entry{ descriptor("workbench.output.action.toggleAutoScroll",
			"Toggle Auto Scrolling",
			viewAction("workbench.output.action.toggleAutoScroll")),
			executors.toggleAutoScroll, {} },
		Entry{ descriptor("workbench.action.openActiveLogOutputFile",
			"Open Output in Editor",
			viewAction("workbench.action.openActiveLogOutputFile")),
			executors.openActiveLogOutputFile, {} },
		Entry{ descriptor("workbench.action.saveActiveLogOutputAs", "Save Output As...",
			viewAction("workbench.action.saveActiveLogOutputAs")),
			executors.saveActiveLogOutputAs, {} },
		Entry{ descriptor("workbench.action.showOutputChannels",
			"Output: Show Output Channels...",
			{ { EWorkbenchCommandSurface::CommandPalette,
				"workbench.action.showOutputChannels.palette", std::nullopt } }),
			executors.showOutputChannels, {} },
		Entry{ descriptor("workbench.actions.workbench.panel.output.clearFilterText",
			"Clear filters text",
			{ { EWorkbenchCommandSurface::Keybinding,
				"workbench.actions.workbench.panel.output.clearFilterText.key",
				std::nullopt } }),
			executors.clearFilterText, {} },
	};
	return RegisterAtomicBatch(std::move(commands));
}

WorkbenchCommandRegistrationResult WorkbenchCommandRegistry::RegisterAtomicBatch(std::vector<Entry> batch)
{
	return m_catalog->Publish(std::move(batch));
}

WorkbenchCommandRegistrationResult WorkbenchCommandRegistry::DisposeOwner(const WorkbenchCommandOwner& owner)
{
	if (!owner.IsValid()) {
		return { EWorkbenchCommandRegistrationStatus::Invalid, Revision() };
	}
	return m_catalog->Remove(owner);
}

std::optional<WorkbenchCommandDescriptor> WorkbenchCommandRegistry::Find(std::string_view commandId) const
{
	const auto record = m_catalog->Retain(commandId);
	if (!record) return std::nullopt;
	return record->descriptor;
}

std::optional<ResolvedWorkbenchCommandSurface> WorkbenchCommandRegistry::ResolveSurface(
	EWorkbenchCommandSurface surface, std::string_view slotId) const
{
	const auto record = m_catalog->Resolve(surface, slotId);
	if (!record) return std::nullopt;
	const auto& bindings = record->descriptor.surfaceBindings;
	const auto match = std::ranges::find_if(bindings, [surface, slotId](const auto& binding) {
		return binding.surface == surface && binding.slotId == slotId;
	});
	if (match == bindings.end()) return std::nullopt;
	return ResolvedWorkbenchCommandSurface{ record->descriptor.id, *match };
}

std::optional<std::string> WorkbenchCommandRegistry::ResolveLegacyFunctionCode(std::int32_t functionCode) const
{
	const auto record = m_catalog->Resolve(functionCode);
	if (!record) return std::nullopt;
	return record->descriptor.id;
}

std::vector<WorkbenchCommandDescriptor> WorkbenchCommandRegistry::EnumerateSurface(
	EWorkbenchCommandSurface surface) const
{
	const auto records = m_catalog->Snapshot(surface);
	std::vector<WorkbenchCommandDescriptor> descriptors;
	descriptors.reserve(records.size());
	for (const auto& record : records) descriptors.push_back(record->descriptor);
	return descriptors;
}

WorkbenchCommandExecutionResult WorkbenchCommandRegistry::Execute(std::string_view commandId,
	const WorkbenchContextKeySnapshot& context) const noexcept
{
	return Execute(commandId, context, std::string_view{});
}

WorkbenchCommandExecutionResult WorkbenchCommandRegistry::Execute(std::string_view commandId,
	const WorkbenchContextKeySnapshot& context, std::string_view argumentsJson) const noexcept
{
	return platform::foundation::CallbackBoundary::Invoke([&]() -> WorkbenchCommandExecutionResult {
		const auto retained = m_catalog->Retain(commandId);
		if (!retained) {
			return { EWorkbenchCommandExecutionStatus::UnknownCommand, "unknown command" };
		}
		// Copy only the selected callback, outside the catalog lock and within
		// the invocation boundary. A target's copy constructor may reenter or throw.
		const auto& entry = *retained;
		if (!WorkbenchWhenClauseEvaluator::Evaluate(entry.descriptor.whenClause, context)) {
			return { EWorkbenchCommandExecutionStatus::NotApplicable, "when clause did not match" };
		}
		if (!WorkbenchWhenClauseEvaluator::Evaluate(entry.descriptor.enablementClause, context)) {
			return { EWorkbenchCommandExecutionStatus::Disabled, "enablement clause did not match" };
		}
		if (entry.remoteArgumentExecutor && WorkbenchWhenClauseEvaluator::Evaluate("remoteName", context)) {
			const auto execute = entry.remoteArgumentExecutor;
			return execute(argumentsJson);
		}
		if (entry.remoteExecutor && WorkbenchWhenClauseEvaluator::Evaluate("remoteName", context)) {
			if (!argumentsJson.empty() && argumentsJson != "[]") {
				return { EWorkbenchCommandExecutionStatus::Unsupported, "remote commands do not accept local operands" };
			}
			const auto execute = entry.remoteExecutor;
			return execute();
		}
		// The title-bar indicator is a delegating command, exactly as upstream's
		// `updateTitleBarEntry.ts` is: its `run` picks `update.downloadNow`,
		// `update.install`, or `update.restart` from the state it is showing. It
		// therefore has no executor of its own, and resolving the target here
		// rather than in the title bar keeps the button from carrying a second
		// copy of the update state. The target is never the indicator itself, so
		// this cannot recurse.
		if (entry.descriptor.id == kUpdateIndicatorCommandId && !entry.executor && !entry.argumentExecutor) {
			return ExecuteUpdateIndicator(context);
		}
		if (entry.descriptor.executorTarget == EWorkbenchCommandExecutorTarget::None
			|| (!entry.executor && !entry.argumentExecutor)) {
			return { EWorkbenchCommandExecutionStatus::Unsupported, "executor target is not bound" };
		}
		if (entry.argumentExecutor) {
			const auto execute = entry.argumentExecutor;
			return execute(argumentsJson);
		}
		const auto execute = entry.executor;
		return execute();
	}, [&]() -> WorkbenchCommandExecutionResult {
		return { EWorkbenchCommandExecutionStatus::Failed, "executor threw" };
	});
}

WorkbenchCommandExecutionResult WorkbenchCommandRegistry::ExecuteUpdateIndicator(
	const WorkbenchContextKeySnapshot& context) const noexcept
{
	const auto target = ResolveUpdateIndicatorCommand(context);
	if (!target) {
		// The button is only drawn in an actionable state, so arriving here means
		// the state changed between paint and click. Reporting NotApplicable
		// leaves the stale press with no effect rather than picking whichever
		// update action looks closest.
		return { EWorkbenchCommandExecutionStatus::NotApplicable, "update state is not actionable" };
	}
	return Execute(*target, context, std::string_view{});
}

std::uint64_t WorkbenchCommandRegistry::Revision() const noexcept
{
	return m_catalog->Revision();
}

} // namespace workbench::commands
