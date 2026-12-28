/*! @file
 * @brief Process-local owner for workbench configuration and workspace truth.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include "config/CConfigurationService.h"
#include "config/CWorkspaceContextService.h"
#include "config/JsoncConfigurationSource.h"
#include "config/SettingsWritebackCoordinator.h"
#include <sakura/filesystem/IFileService.h>
#include "workbench/IWorkbenchRuntime.h"
#include "workbench/layout/WorkbenchContributionRegistry.h"
#include "workbench/layout/IWorkbenchLayoutMementoStore.h"
#include "workbench/layout/WorkbenchLayoutStateService.h"
#include "workbench/logs/LogFileSystem.h"
#include "workbench/logs/OutputLogFiles.h"
#include "workbench/logs/ProblemsSnapshotFile.h"
#include "workbench/output/OutputProviderFactory.h"
#include "workbench/output/OutputServiceRustCandidate.h"
#include "workbench/problems/MarkerService.h"
#include "workbench/projects/AgentSessionRestoreService.h"
#include "workbench/projects/AgentSessionViewStateService.h"
#include "workbench/projects/ProjectCatalogService.h"
#include "workbench/recent/RecentlyOpenedWorkspaceService.h"
#include "workbench/scm/SourceControlService.h"
#include "workbench/statusbar/IStatusbarVisibilityMementoStore.h"
#include "workbench/statusbar/StatusbarViewModel.h"
#include "workbench/tasks/FolderTaskCatalogRegistry.h"
#include "workbench/tasks/TaskExecutionService.h"
#include "workbench/workspace/WorkspaceConfigurationTypes.h"
#include "workbench/workspace/WorkspaceArtifactDocumentService.h"
#include "workbench/workspace/WorkspaceEditingService.h"
#include "senp/SenpManagementService.h"
#include "senp/SenpLanguageService.h"
#include "senp/SenpRuntimeService.h"

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <atomic>
#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace config {
class CConfigurationFileSourceController;
class CConfigurationFileWatchController;
enum class EConfigurationFileWatchChange : std::uint8_t;
struct ConfigurationFileSourceControllerResult;
}

namespace workbench {

namespace tasks {
class CTaskMarkerGenerationBook;
}

namespace workspace {
class CWorkspaceArtifactDocumentSourceController;
struct WorkspaceArtifactDocumentSourceResult;
}

//! Tests may supply a scheme-aware file service. Production creates the Win32
//! `file:` provider when no service is injected.
struct WorkbenchRuntimeDependencies final {
	//! #421: the session logs folder. Production names the logs root; without
	//! it (tests), no Log channel is file-backed and no problems.json exists.
	struct SessionLogs final {
		const std::filesystem::path root{};
		const std::shared_ptr<logs::ILogFileSystem> files{};
		const std::uint32_t processId{};
	};

	WorkbenchRuntimeDependencies() = default;
	explicit WorkbenchRuntimeDependencies(std::unique_ptr<platform::filesystem::IFileService> files) noexcept
		: fileService(std::move(files)) {}

	void BindWindowPersistence(std::unique_ptr<layout::IWorkbenchLayoutMementoStore> layoutStore,
		std::unique_ptr<statusbar::IStatusbarVisibilityMementoStore> visibilityStore) noexcept
	{
		layoutMementoStore = std::move(layoutStore);
		statusbarVisibilityMementoStore = std::move(visibilityStore);
	}

	void BindProfileStores(std::unique_ptr<recent::IRecentlyOpenedWorkspaceStore> recentStore,
		std::unique_ptr<projects::IProjectCatalogStore> catalog,
		std::unique_ptr<projects::IProjectCatalogStore> viewState,
		std::unique_ptr<projects::IProjectCatalogStore> restore) noexcept
	{
		recentlyOpenedWorkspaceStore = std::move(recentStore);
		projectCatalogStore = std::move(catalog);
		agentSessionViewStateStore = std::move(viewState);
		agentSessionRestoreStore = std::move(restore);
	}

	void BindExecutionServices(std::shared_ptr<tasks::ITaskExecutionSessionFactory> sessions,
		std::unique_ptr<senp::ISenpManagementService> management) noexcept
	{
		taskExecutionSessionFactory = std::move(sessions);
		senpManagementService = std::move(management);
	}

	void SelectOutputProvider(output::EOutputProviderKind kind, output::OutputProviderFactoryDependencies factory) noexcept
	{
		outputProviderKind = kind;
		outputProviderFactory = std::move(factory);
	}

	void ConfigureSessionLogs(std::filesystem::path root, std::shared_ptr<logs::ILogFileSystem> files,
		std::uint32_t processId)
	{
		sessionLogs.emplace(std::move(root), std::move(files), processId);
	}

private:
	friend class CWorkbenchRuntime;
	std::unique_ptr<platform::filesystem::IFileService> fileService{};
	//! Optional production composition seam. The pure layout model never sees
	//! control IPC or a durable writer through this interface.
	std::unique_ptr<layout::IWorkbenchLayoutMementoStore> layoutMementoStore;
	std::unique_ptr<statusbar::IStatusbarVisibilityMementoStore> statusbarVisibilityMementoStore;
	//! Optional host adapter. Tests may leave this null to prove the runtime
	//! rejects execution without creating operating-system processes.
	std::shared_ptr<tasks::ITaskExecutionSessionFactory> taskExecutionSessionFactory;
	//! Profile/User persistence stays behind a control-process adapter. The
	//! runtime owns the UI-independent service, never the durable backend.
	std::unique_ptr<recent::IRecentlyOpenedWorkspaceStore> recentlyOpenedWorkspaceStore;
	//! Separate from Open Recent: stable saved Project navigation entries use a
	//! dedicated profile record and do not inherit MRU clear/reorder semantics.
	std::unique_ptr<projects::IProjectCatalogStore> projectCatalogStore;
	//! #408: the Sessions view state (pins, archive marks, display count), a
	//! second profile record with the same store contract as the catalog.
	std::unique_ptr<projects::IProjectCatalogStore> agentSessionViewStateStore{};
	//! #406 Phase 2: the per-Project record of live agent sessions, a third
	//! profile record with the same store contract.
	std::unique_ptr<projects::IProjectCatalogStore> agentSessionRestoreStore{};
	//! Profile-scoped package authority. The runtime composes the separate
	//! process host only when this dependency is present.
	std::unique_ptr<senp::ISenpManagementService> senpManagementService;
	//! The Output authority is selected once for this runtime. The default is
	//! the compile-selected C++ provider; an explicit Rust selection never
	//! falls back to C++ when its creator is unavailable or fails.
	output::EOutputProviderKind outputProviderKind{ output::DefaultOutputProviderKind() };
	output::OutputProviderFactoryDependencies outputProviderFactory;
	std::optional<SessionLogs> sessionLogs{};
};

class CWorkbenchRuntime final : public IWorkbenchRuntime {
public:
	CWorkbenchRuntime(
		WorkbenchBootstrapContext bootstrap,
		std::vector<config::ConfigurationDescriptor> descriptors);
	CWorkbenchRuntime(
		WorkbenchBootstrapContext bootstrap,
		std::vector<config::ConfigurationDescriptor> descriptors,
		WorkbenchRuntimeDependencies dependencies);
	~CWorkbenchRuntime() override;

	CWorkbenchRuntime(const CWorkbenchRuntime&) = delete;
	CWorkbenchRuntime& operator=(const CWorkbenchRuntime&) = delete;

	[[nodiscard]] WorkbenchRuntimeResult Start();
	[[nodiscard]] WorkbenchRuntimeResult Stop() noexcept;
	//! The runtime is the sole production owner for settings writeback.  It
	//! serializes the versioned edit with the same file-source controller used by
	//! advisory watches, then resnapshots before exposing a terminal result.
	[[nodiscard]] config::SettingsWritebackResult WriteSetting(const config::SettingsWritebackRequest& request) override;

	[[nodiscard]] const WorkbenchBootstrapContext& Bootstrap() const noexcept override { return m_bootstrap; }
	[[nodiscard]] config::IConfigurationService& Configuration() noexcept override { return m_configuration; }
	[[nodiscard]] config::IWorkspaceContextService& WorkspaceContext() noexcept override { return m_workspaceContext; }
	[[nodiscard]] config::WorkspaceContextResult SwitchToFolderWorkspace(
		platform::uri::Uri folderUri, std::wstring displayName) override;
	[[nodiscard]] config::WorkspaceContextResult SwitchToWorkspaceConfiguration(
		platform::uri::Uri workspaceConfigUri) override;
	[[nodiscard]] workspace::IWorkspaceEditingService* WorkspaceEditing() noexcept override { return m_workspaceEditing.get(); }
	[[nodiscard]] workspace::WorkspaceEditingResult ReplaceCurrentWorkspaceFolders(
		const workspace::WorkspaceFoldersEditRequest& request) override;
	[[nodiscard]] recent::IRecentlyOpenedWorkspaceService* RecentlyOpenedWorkspaces() noexcept override;
	[[nodiscard]] projects::IProjectCatalogService* Projects() noexcept override;
	[[nodiscard]] projects::IAgentSessionViewStateService* AgentSessionViewState() noexcept override;
	[[nodiscard]] projects::IAgentSessionRestoreService* AgentSessionRestore() noexcept override;
	[[nodiscard]] layout::WorkbenchContributionRegistry& Contributions() noexcept override { return m_contributions; }
	[[nodiscard]] const layout::WorkbenchContributionRegistry& Contributions() const noexcept override { return m_contributions; }
	[[nodiscard]] layout::WorkbenchLayoutStateService& LayoutState() noexcept override { return m_layoutState; }
	[[nodiscard]] const layout::WorkbenchLayoutStateService& LayoutState() const noexcept override { return m_layoutState; }
	[[nodiscard]] statusbar::StatusbarViewModel& StatusbarState() noexcept override { return m_statusbarState; }
	[[nodiscard]] const statusbar::StatusbarViewModel& StatusbarState() const noexcept override { return m_statusbarState; }
	[[nodiscard]] statusbar::StatusbarMementoSaveResult PersistStatusbarVisibility() override;
	[[nodiscard]] workspace::WorkspaceConfigurationRuntimeSnapshot WorkspaceConfiguration() const override;
	[[nodiscard]] workspace::WorkspaceConfigurationParseResult InspectWorkspaceConfiguration(
		const platform::uri::Uri&) override;
	[[nodiscard]] const workspace::CWorkspaceArtifactDocumentService& WorkspaceArtifacts() const noexcept override { return *m_workspaceArtifacts; }
	[[nodiscard]] problems::MarkerService* Markers() noexcept override;
	[[nodiscard]] const problems::MarkerService* Markers() const noexcept override;
	[[nodiscard]] output::IOutputService* Output() noexcept override;
	[[nodiscard]] const output::IOutputService* Output() const noexcept override;
	[[nodiscard]] output::OutputProviderHealthSnapshot OutputProviderHealth() const noexcept override;
	[[nodiscard]] std::optional<std::filesystem::path> OutputLogFile(
		std::string_view ownerId, std::string_view channelId) const override;
	[[nodiscard]] std::optional<std::filesystem::path> ProblemsSnapshotFile() const override;
	//! Concrete-runtime diagnostics for the observational Rust candidate. The
	//! candidate remains outside IWorkbenchRuntime and never becomes an output
	//! provider or mutation authority.
	[[nodiscard]] output::OutputServiceRustCandidateDiagnostics OutputCandidateDiagnostics() const noexcept
	{
		return m_outputCandidate ? m_outputCandidate->Diagnostics() : m_outputCandidateFallbackDiagnostics;
	}
	[[nodiscard]] bool OutputCandidateAvailable() const noexcept
	{
		return m_outputCandidate && m_outputCandidate->IsAvailable();
	}
	[[nodiscard]] bool OutputCandidateMatchesAuthority() noexcept
	{
		return m_outputCandidate && m_outputCandidate->VerifySnapshot();
	}
	//! Returns the one-shot choice captured by this runtime. This value never
	//! changes after construction, including after a failed Start.
	[[nodiscard]] output::EOutputProviderKind OutputProviderKind() const noexcept
	{
		return m_outputProviderKind;
	}
	[[nodiscard]] scm::SourceControlService* Scm() noexcept override;
	[[nodiscard]] const scm::SourceControlService* Scm() const noexcept override;
	[[nodiscard]] senp::ISenpManagementService* Extensions() noexcept override;
	[[nodiscard]] senp::ISenpRuntimeService* ExtensionRuntime() noexcept override;
	[[nodiscard]] senp::ISenpLanguageService* ExtensionLanguages() noexcept override;
	[[nodiscard]] std::optional<tasks::FolderTaskCatalogSnapshot> TaskCatalogForFolder(
		const platform::uri::Uri& folderUri) const override;
	[[nodiscard]] tasks::TaskExecutionService* TaskExecution() noexcept override;
	[[nodiscard]] const tasks::TaskExecutionService* TaskExecution() const noexcept override;
	[[nodiscard]] WorkbenchRuntimeSnapshot Snapshot() const override;

private:
	friend struct WorkbenchRuntimeTestAccess;
	class ListenerGate;

	[[nodiscard]] WorkbenchRuntimeResult CurrentResult(EWorkbenchRuntimeResultCode code) const;
	[[nodiscard]] WorkbenchRuntimeResult FailStart(
		EWorkbenchRuntimeDiagnosticCode code,
		std::string message);
	[[nodiscard]] bool ApplyBootstrapWorkspace();
	void ReloadProfileSettings();
	void StartFileWatching();
	void RefreshFileWatching();
	void OnConfigurationFileWatchChange(config::EConfigurationFileWatchChange change) noexcept;
	void RestoreInitialLayoutMemento();
	void RestoreStatusbarVisibilityMemento();
	void PersistFinalLayoutMemento() noexcept;
	void ReloadWorkspaceSettings(const config::WorkspaceContextSnapshot& snapshot);
	void ReloadWorkspaceSettingsNow(const config::WorkspaceContextSnapshot& snapshot,
		const std::string* exactWorkspaceDocument = nullptr);
	void StartWorkspaceArtifacts(const config::WorkspaceContextSnapshot& snapshot);
	void UpdateWorkspaceArtifacts(const config::WorkspaceContextSnapshot& snapshot);
	void ReconcileTaskCatalogs(const config::WorkspaceContextSnapshot& snapshot) noexcept;
	void OnWorkspaceArtifactsChanged(
		const workspace::WorkspaceArtifactDocumentServiceSnapshot& snapshot) noexcept;
	void RecordWorkspaceArtifactSourceResult(const workspace::WorkspaceArtifactDocumentSourceResult& result) noexcept;
	void ClearWorkspaceFolderSettings();
	//! Returns true only after the runtime itself has published Stopped. A
	//! callback-originated owned-service Stop deliberately leaves finalization
	//! pending for a later external caller.
	[[nodiscard]] bool CompleteStopAfterListeners() noexcept;
	//! Returns false when an owned service is stopping from one of its own
	//! callbacks and must finish that callback before runtime finalization.
	[[nodiscard]] bool StopOwnedServices() noexcept;
	[[nodiscard]] bool IsStopRequested() const noexcept;
	[[nodiscard]] bool IsReadyForServiceAccessLocked() const noexcept;
	[[nodiscard]] bool InitializeOutputProvider() noexcept;
	//! #421: creates this process's session folder and starts the Log-file and
	//! problems.json writers. A failure leaves both off and sets a diagnostic;
	//! it never fails Start.
	void StartSessionLogs() noexcept;
	//! The Output service handed to borrowers: the file-backed decorator when
	//! session logs run, else the provider itself.
	[[nodiscard]] output::IOutputService* BorrowedOutputLocked() const noexcept;
	//! Projects only enabled, integrity-pinned built-in host Views into the
	//! process-local contribution registry before native pages are created.
	[[nodiscard]] bool RegisterExtensionWorkbenchContributions(
		const senp::ManagementSnapshot& snapshot);
	static void DispatchListener(
		std::shared_ptr<ListenerGate> gate,
		const std::function<void(CWorkbenchRuntime&)>& callback) noexcept;
	[[nodiscard]] bool IsExecutingListener() const noexcept;
	[[nodiscard]] std::optional<std::string> NextWorkspaceOperationId();
	void RecordWorkspaceDocumentDiagnostic(
		std::string key,
		EWorkbenchRuntimeDiagnosticCode code,
		std::string message);
	[[nodiscard]] bool ApplyWorkspaceSettings(
		const config::WorkspaceContextSnapshot& snapshot,
		const std::optional<platform::serialization::JsoncValue::Object>& settings);
	void ClearWorkspaceSettings();
	void SetWorkspaceConfigurationSnapshot(std::optional<platform::uri::Uri> resource,
		std::shared_ptr<const workspace::WorkspaceConfigurationDocument> document,
		std::vector<workspace::WorkspaceFolderResourceSnapshot> resources);
	void OnWorkspaceContextChanged(const config::WorkspaceContextChange& change) noexcept;
	void RecordFileSourceResult(
		std::string diagnosticKey,
		EWorkbenchRuntimeDiagnosticSource source,
		const config::ConfigurationFileSourceControllerResult& result);
	void SetDiagnostic(std::string key, std::optional<WorkbenchRuntimeDiagnostic> diagnostic);
	void RefreshReadyStateLocked();
	[[nodiscard]] bool HasTerminalState() const;
	[[nodiscard]] std::optional<std::string> NextWorkspaceDocumentKey();

	// Keep the gate alive until every service and its callbacks are gone.
	const std::shared_ptr<ListenerGate> m_listenerGate;
	const WorkbenchBootstrapContext m_bootstrap;
	config::CConfigurationService m_configuration;
	config::CWorkspaceContextService m_workspaceContext;
	//! Contribution built-ins are constructed before the initial layout snapshot.
	//! Registry notifications reconcile this pure model synchronously; adapters never reach HWND state directly.
	layout::WorkbenchContributionRegistry m_contributions;
	layout::WorkbenchLayoutStateService m_layoutState;
	std::unique_ptr<layout::IWorkbenchLayoutMementoStore> m_layoutMementoStore;
	statusbar::StatusbarViewModel m_statusbarState;
	std::unique_ptr<statusbar::IStatusbarVisibilityMementoStore> m_statusbarVisibilityMementoStore;
	bool m_statusbarPersistenceReady = false;
	std::atomic<std::uint64_t> m_layoutBaselineRevision { 0 };
	bool m_layoutPersistenceReady = false;
	std::shared_ptr<platform::filesystem::IFileService> m_fileService;
	std::unique_ptr<workspace::IWorkspaceEditingService> m_workspaceEditing;
	std::unique_ptr<recent::IRecentlyOpenedWorkspaceService> m_recentlyOpenedWorkspaces;
	std::unique_ptr<projects::IProjectCatalogService> m_projects;
	std::unique_ptr<projects::IAgentSessionViewStateService> m_agentSessionViewState;
	std::unique_ptr<projects::IAgentSessionRestoreService> m_agentSessionRestore;
	std::unique_ptr<senp::ISenpManagementService> m_senpManagement;
	std::unique_ptr<senp::ISenpRuntimeService> m_senpRuntime;
	std::unique_ptr<senp::ISenpLanguageService> m_senpLanguage;
	std::unique_ptr<config::CConfigurationFileSourceController> m_fileSources;
	std::unique_ptr<config::CSettingsWritebackCoordinator> m_settingsWriteback;
	//! Owns advisory watchers and their cancellation/join boundary. It reports
	//! only resource classes; this runtime resnapshots and applies through the
	//! existing revisioned file-source controller.
	std::unique_ptr<config::CConfigurationFileWatchController> m_fileWatches;
	//! Keep the pure document service alive through the file-backed controller;
	//! retired controller workers hold a shared owner until finalization.
	std::shared_ptr<workspace::CWorkspaceArtifactDocumentService> m_workspaceArtifacts;
	std::unique_ptr<workspace::CWorkspaceArtifactDocumentSourceController> m_workspaceArtifactSources;
	//! Catalog selection is semantic-folder scoped and atomically derived from
	//! the artifact service. Execution owns copied definitions, never catalogs.
	tasks::CFolderTaskCatalogRegistry m_taskCatalogs;
	//! Fresh MarkerService owner generation per task run, shared with the
	//! Tasks -> Problems run observers the execution service creates.
	std::shared_ptr<tasks::CTaskMarkerGenerationBook> m_taskMarkerGenerations;
	tasks::TaskExecutionService m_taskExecution;
	workspace::CWorkspaceArtifactDocumentService::Observation m_workspaceArtifactSubscription;
	//! These HWND-free authorities remain internal until Start reaches a ready
	//! terminal state. Their limits are explicit runtime composition policy.
	problems::MarkerService m_markers;
	const output::EOutputProviderKind m_outputProviderKind;
	output::OutputProviderFactoryDependencies m_outputProviderFactory;
	std::unique_ptr<output::IOutputService> m_outputProvider;
	output::OutputProviderHealthSnapshot m_outputProviderHealth{};
	//! C1b is attached only when the C++ provider is the selected authority.
	//! Rust-authority runtimes never construct a live C++ authority/candidate.
	std::unique_ptr<output::OutputServiceRustCandidate> m_outputCandidate;
	output::OutputServiceRustCandidateDiagnostics m_outputCandidateFallbackDiagnostics{};
	//! #421 session logs. Composed once in Start, before Ready; kept until
	//! destruction so a borrowed decorator never dangles.
	std::optional<WorkbenchRuntimeDependencies::SessionLogs> m_sessionLogs;
	std::unique_ptr<logs::COutputLogFileWriter> m_outputLogWriter;
	std::unique_ptr<logs::CFileBackedOutputService> m_fileBackedOutput;
	std::unique_ptr<logs::CProblemsSnapshotFileWriter> m_problemsSnapshotFile;
	scm::SourceControlService m_scm;
	std::optional<config::WorkspaceContextSnapshot> m_workspaceArtifactTopology;
	std::shared_ptr<std::atomic_bool> m_stopRequested;
	// Lifecycle changes can synchronously re-enter Stop. Snapshot reads and
	// service admission use the independent publication lock on ListenerGate.
	std::recursive_mutex m_lifecycleMutex;
	std::mutex m_sourceMutex;
	config::WorkspaceContextSubscription m_workspaceSubscription;
	std::map<std::wstring, std::string, std::less<>> m_activeWorkspaceDocuments;
	std::set<std::string, std::less<>> m_workspaceDiagnosticKeys;
	//! Owner identity is independent from folder order. It determines whether an
	//! incoming context replaces all previously tracked folder sources.
	std::optional<std::wstring> m_workspaceFolderOwnerIdentity;
	config::JsoncConfigurationSourceRevisions m_workspaceSettingsRevisions {};
	bool m_workspaceSettingsActive = false;
	std::optional<platform::uri::Uri> m_workspaceSettingsResource;
	std::shared_ptr<const workspace::WorkspaceConfigurationRuntimeSnapshot> m_workspaceConfiguration;
	std::optional<std::uint64_t> m_loadedWorkspaceRevision;
	//! Suppresses the ordinary context-listener reload while a CAS result is
	//! being accepted from its exact committed bytes. The accepting operation
	//! performs artifact/watch reconciliation once after the terminal decision.
	bool m_exactWorkspaceAcceptanceActive = false;
	std::optional<config::WorkspaceContextSnapshot> m_pendingWorkspaceSnapshot;
	bool m_workspaceReloadActive = false;
	bool m_startActive = false;
	std::uint64_t m_nextWorkspaceDocument = 1;
	std::uint64_t m_nextWorkspaceOperation = 1;
	std::string m_initializationFailure;
	std::string m_outputProviderInitializationFailure;
	bool m_outputProviderInitializationAttempted = false;

	EWorkbenchRuntimeState m_state = EWorkbenchRuntimeState::Created;
	std::uint64_t m_revision = 0;
	std::map<std::string, WorkbenchRuntimeDiagnostic, std::less<>> m_diagnostics;
};

} // namespace workbench
