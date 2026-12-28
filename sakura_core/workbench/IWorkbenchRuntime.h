/*! @file
 * @brief Process-local workbench service boundary.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include "config/IConfigurationService.h"
#include "config/IWorkspaceContextService.h"
#include "config/SettingsWritebackCoordinator.h"
#include "workbench/WorkbenchBootstrapContext.h"
#include "workbench/output/OutputProviderTypes.h"
#include "workbench/tasks/FolderTaskCatalogRegistry.h"
#include "workbench/tasks/TaskExecutionService.h"
#include "workbench/workspace/WorkspaceConfigurationTypes.h"
#include "workbench/workspace/WorkspaceEditingService.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>
#include <string>
#include <utility>
#include <vector>

namespace workbench::layout {
class WorkbenchContributionRegistry;
class WorkbenchLayoutStateService;
}

namespace workbench::workspace {
	class CWorkspaceArtifactDocumentService;
}

namespace workbench::recent {
	class IRecentlyOpenedWorkspaceService;
}

namespace workbench::projects {
	class IProjectCatalogService;
	class IAgentSessionViewStateService;
	class IAgentSessionRestoreService;
}

namespace workbench::problems {
class MarkerService;
}

namespace workbench::output {
class IOutputService;
}

namespace workbench::scm {
class SourceControlService;
}

namespace senp {
class ISenpLanguageService;
class ISenpManagementService;
class ISenpRuntimeService;
}

namespace workbench::statusbar {
class StatusbarViewModel;
struct StatusbarMementoSaveResult;
}

namespace workbench {

//! Only terminal states are observable outside the runtime. Starting and
//! stopping remain implementation details owned by the composition root.
enum class EWorkbenchRuntimeState : std::uint8_t {
	Created,
	Ready,
	ReadyWithDiagnostics,
	Failed,
	Stopped,
};

enum class EWorkbenchRuntimeResultCode : std::uint8_t {
	Ready,
	ReadyWithDiagnostics,
	AlreadyReady,
	//! A lifecycle operation is already in progress on this runtime. In
	//! particular, a reentrant Start never begins a second bootstrap sequence.
	Busy,
	Stopped,
	Failed,
};

enum class EWorkbenchRuntimeDiagnosticSource : std::uint8_t {
	Bootstrap,
	ProfileSettings,
	WorkspaceSettings,
	WorkspaceContext,
	WorkspaceArtifacts,
	Layout,
	Extensions,
	//! #421: the session logs folder, its Log files, and problems.json.
	SessionLogs,
};

enum class EWorkbenchRuntimeDiagnosticCode : std::uint8_t {
	ReadFailed,
	ParseFailed,
	ApplyFailed,
	UnsupportedWorkspaceConfiguration,
	WorkspaceTransitionFailed,
	LayoutReconcileFailed,
	LayoutRestoreFailed,
	LayoutPersistenceUnavailable,
	LayoutPersistenceConflict,
	LayoutPersistFailed,
	WorkspaceFolderDuplicate,
	InternalFailure,
};

//! Diagnostics intentionally omit profile IDs and resource paths. Consumers
//! can route them to Problems/Output without exposing local secrets or paths.
class WorkbenchRuntimeDiagnostic final {
public:
	WorkbenchRuntimeDiagnostic(EWorkbenchRuntimeDiagnosticSource source, EWorkbenchRuntimeDiagnosticCode code,
		std::string message) noexcept : m_source(source), m_code(code), m_message(std::move(message)) {}

	[[nodiscard]] EWorkbenchRuntimeDiagnosticSource Source() const noexcept { return m_source; }
	[[nodiscard]] EWorkbenchRuntimeDiagnosticCode Code() const noexcept { return m_code; }
	[[nodiscard]] const std::string& Message() const noexcept { return m_message; }
	[[nodiscard]] bool SameContent(const WorkbenchRuntimeDiagnostic& other) const noexcept
	{
		return m_source == other.m_source && m_code == other.m_code && m_message == other.m_message;
	}

private:
	EWorkbenchRuntimeDiagnosticSource m_source;
	EWorkbenchRuntimeDiagnosticCode m_code;
	std::string m_message;
};

class WorkbenchRuntimeSnapshot final {
public:
	WorkbenchRuntimeSnapshot() = default;
	WorkbenchRuntimeSnapshot(EWorkbenchRuntimeState phase, std::uint64_t observedRevision,
		std::vector<WorkbenchRuntimeDiagnostic> diagnostics) noexcept
		: state(phase), revision(observedRevision), m_diagnostics(std::move(diagnostics)) {}

	const EWorkbenchRuntimeState state{ EWorkbenchRuntimeState::Created };
	const std::uint64_t revision{};
	[[nodiscard]] const std::vector<WorkbenchRuntimeDiagnostic>& Diagnostics() const noexcept { return m_diagnostics; }

private:
	std::vector<WorkbenchRuntimeDiagnostic> m_diagnostics;
};

class WorkbenchRuntimeResult final {
public:
	WorkbenchRuntimeResult(EWorkbenchRuntimeResultCode outcome, WorkbenchRuntimeSnapshot observed) noexcept
		: code(outcome), m_snapshot(std::move(observed)) {}

	const EWorkbenchRuntimeResultCode code;
	[[nodiscard]] const WorkbenchRuntimeSnapshot& Snapshot() const noexcept { return m_snapshot; }
	[[nodiscard]] bool IsUsable() const noexcept
	{
		return code == EWorkbenchRuntimeResultCode::Ready
			|| code == EWorkbenchRuntimeResultCode::ReadyWithDiagnostics
			|| code == EWorkbenchRuntimeResultCode::AlreadyReady;
	}
private:
	WorkbenchRuntimeSnapshot m_snapshot;
};

//! Narrow service surface borrowed by the native window. Lifetime and final
//! Stop ownership remain in CEditApp, so a window cannot outlive service truth.
class IWorkbenchRuntime {
public:
	virtual ~IWorkbenchRuntime() = default;

	[[nodiscard]] virtual const WorkbenchBootstrapContext& Bootstrap() const noexcept = 0;
	[[nodiscard]] virtual config::IConfigurationService& Configuration() noexcept = 0;
	[[nodiscard]] virtual config::IWorkspaceContextService& WorkspaceContext() noexcept = 0;
	//! Enter a single-folder workspace in this process. The runtime owns the
	//! bounded operation id, CAS revision, settings/artifact reload, and watcher
	//! refresh; native windows only project the accepted terminal snapshot.
	[[nodiscard]] virtual config::WorkspaceContextResult SwitchToFolderWorkspace(
		platform::uri::Uri, std::wstring)
	{
		return {
			.outcome = config::EWorkspaceContextOutcome::Failed,
			.reason = "runtime does not support an in-process folder transition",
			.snapshot = WorkspaceContext().Snapshot(),
		};
	}
	//! Runtime-owned editor for .code-workspace documents. It is the only window-facing
	//! write path and keeps the process-local file provider private.
	[[nodiscard]] virtual workspace::IWorkspaceEditingService* WorkspaceEditing() noexcept = 0;
	//! Production overrides this operation to make a successful CAS edit and the
	//! corresponding semantic workspace/context update one synchronous terminal
	//! result. Narrow test runtimes retain a fail-closed default.
	[[nodiscard]] virtual workspace::WorkspaceEditingResult ReplaceCurrentWorkspaceFolders(
		const workspace::WorkspaceFoldersEditRequest&)
	{
		return workspace::WorkspaceEditingResult::Failed("runtime does not support synchronous workspace-folder acceptance");
	}
	//! Control-owned Profile/User recent-workspace state.  A default null borrow
	//! keeps existing narrow test runtimes source compatible; production exposes
	//! it only while the runtime is ready.
	[[nodiscard]] virtual recent::IRecentlyOpenedWorkspaceService* RecentlyOpenedWorkspaces() noexcept { return nullptr; }
	//! Saved Project navigation catalog. Entries point to Folder or Workspace
	//! identities; WorkspaceContext remains the only active workspace authority.
	[[nodiscard]] virtual projects::IProjectCatalogService* Projects() noexcept { return nullptr; }
	//! #408: the Sessions view's pins, archive marks, and display count,
	//! shared by the profile. UI thread only; the view loads it on refresh.
	[[nodiscard]] virtual projects::IAgentSessionViewStateService* AgentSessionViewState() noexcept { return nullptr; }
	//! #406 Phase 2: which agent sessions were live when a window left each
	//! Project, shared by the profile. UI thread only; the window loads it
	//! before planning a restore and updates it on close and Project switches.
	[[nodiscard]] virtual projects::IAgentSessionRestoreService* AgentSessionRestore() noexcept { return nullptr; }
	//! Stable-ID contributions and HWND-free layout state remain separate from native workbench adapters.
	[[nodiscard]] virtual layout::WorkbenchContributionRegistry& Contributions() noexcept = 0;
	[[nodiscard]] virtual const layout::WorkbenchContributionRegistry& Contributions() const noexcept = 0;
	[[nodiscard]] virtual layout::WorkbenchLayoutStateService& LayoutState() noexcept = 0;
	[[nodiscard]] virtual const layout::WorkbenchLayoutStateService& LayoutState() const noexcept = 0;
	[[nodiscard]] virtual statusbar::StatusbarViewModel& StatusbarState() noexcept = 0;
	[[nodiscard]] virtual const statusbar::StatusbarViewModel& StatusbarState() const noexcept = 0;
	[[nodiscard]] virtual statusbar::StatusbarMementoSaveResult PersistStatusbarVisibility() = 0;
	//! Typed workspace-document state. This is metadata only; consumers must use
	//! Configuration() for effective settings and cannot accidentally merge tasks,
	//! launch, or extension declarations into it.
	[[nodiscard]] virtual workspace::WorkspaceConfigurationRuntimeSnapshot WorkspaceConfiguration() const = 0;
	//! Read-only inspection for a saved .code-workspace Project.  It never
	//! changes WorkspaceContext, configuration, watchers, or runtime revision.
	//! A missing document is the typed fail-closed result for narrow runtimes.
	[[nodiscard]] virtual workspace::WorkspaceConfigurationParseResult InspectWorkspaceConfiguration(
		const platform::uri::Uri&)
	{
		return {};
	}
	//! Typed task/debug/recommendation documents stay outside Configuration().
	//! The runtime remains their lifetime owner; consumers receive read-only
	//! routing and last-good document state only.
	[[nodiscard]] virtual const workspace::CWorkspaceArtifactDocumentService& WorkspaceArtifacts() const noexcept = 0;
	//! Nullable running-only borrows. These accessors never construct or
	//! resurrect a service for an inactive runtime.
	[[nodiscard]] virtual problems::MarkerService* Markers() noexcept = 0;
	[[nodiscard]] virtual const problems::MarkerService* Markers() const noexcept = 0;
	[[nodiscard]] virtual output::IOutputService* Output() noexcept = 0;
	[[nodiscard]] virtual const output::IOutputService* Output() const noexcept = 0;
	//! #421: the file backing a Log channel (VS Code's "Open Output in
	//! Editor" target). Nothing when session logs are off or the channel is
	//! not a live Log channel.
	[[nodiscard]] virtual std::optional<std::filesystem::path> OutputLogFile(
		std::string_view ownerId, std::string_view channelId) const
	{
		(void)ownerId;
		(void)channelId;
		return std::nullopt;
	}
	//! #421: this window's problems.json, when session logs are on.
	[[nodiscard]] virtual std::optional<std::filesystem::path> ProblemsSnapshotFile() const { return std::nullopt; }
	//! Payload-free copied health for the one-shot Output authority selection.
	//! Narrow test runtimes may retain the not-attempted default.
	[[nodiscard]] virtual output::OutputProviderHealthSnapshot OutputProviderHealth() const noexcept
	{
		return {};
	}
	//! Enter a saved .code-workspace in this process after validating its
	//! document. The runtime owns the read/parse/CAS sequence.
	[[nodiscard]] virtual config::WorkspaceContextResult SwitchToWorkspaceConfiguration(
		platform::uri::Uri)
	{
		return {
			.outcome = config::EWorkspaceContextOutcome::Failed,
			.reason = "runtime does not support an in-process workspace transition",
			.snapshot = WorkspaceContext().Snapshot(),
		};
	}
	[[nodiscard]] virtual scm::SourceControlService* Scm() noexcept = 0;
	[[nodiscard]] virtual const scm::SourceControlService* Scm() const noexcept = 0;
	//! Profile-scoped package management and isolated runtime are distinct
	//! services. Both are running-only borrows and never expose Wasm internals.
	[[nodiscard]] virtual senp::ISenpManagementService* Extensions() noexcept { return nullptr; }
	[[nodiscard]] virtual senp::ISenpRuntimeService* ExtensionRuntime() noexcept { return nullptr; }
	[[nodiscard]] virtual senp::ISenpLanguageService* ExtensionLanguages() noexcept { return nullptr; }
	//! Explicit folder lookup only. Empty workbenches and unknown folders return
	//! no catalog instead of silently borrowing a first/default workspace folder.
	[[nodiscard]] virtual std::optional<tasks::FolderTaskCatalogSnapshot> TaskCatalogForFolder(
		const platform::uri::Uri& folderUri) const = 0;
	//! Nullable running-only execution authority. Definitions passed to Start are
	//! immutable copies, so catalog refresh cannot mutate an in-flight run.
	[[nodiscard]] virtual tasks::TaskExecutionService* TaskExecution() noexcept = 0;
	[[nodiscard]] virtual const tasks::TaskExecutionService* TaskExecution() const noexcept = 0;
	[[nodiscard]] virtual WorkbenchRuntimeSnapshot Snapshot() const = 0;
	//! The sole production-facing Settings writeback entry point. It is on this
	//! interface rather than only on the concrete runtime because native window
	//! borrowers must depend on the stable workbench boundary and never on the
	//! runtime implementation.
	//! A runtime that is not running returns a `Stopped` status instead of
	//! performing any filesystem work, so callers have one status to branch on.
	[[nodiscard]] virtual config::SettingsWritebackResult WriteSetting(
		const config::SettingsWritebackRequest& request) = 0;
};

} // namespace workbench
