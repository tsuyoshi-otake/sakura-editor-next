/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"
#include <iterator>
#include <sakura/foundation/CallbackBoundary.h>

#include "workbench/CWorkbenchRuntime.h"
#include "debug/StartupTrace.h"

#include "config/ConfigurationFileSourceController.h"
#include "config/ConfigurationFileWatchController.h"
#include "config/JsoncConfigurationSource.h"
#include <sakura/filesystem/FileSystemFactory.h>
#include <sakura/uri/UriIdentity.h>
#include "workbench/layout/WorkbenchIds.h"
#include "workbench/output/OutputProviderFactory.h"
#include "workbench/output/OutputService.h"
#include "workbench/output/OutputServiceRustProvider.h"
#include "workbench/tasks/TaskProblemCollector.h"
#include "workbench/workspace/WorkspaceConfigurationDocumentParser.h"
#include "workbench/workspace/WorkspaceArtifactDocumentSourceController.h"
#include "workbench/workspace/WorkspaceResourceDescriptors.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <limits>
#include <utility>

namespace workbench {
namespace {

using config::ConfigurationFileSourceControllerResult;
using config::ConfigurationSource;
using config::ConfigurationTarget;
using config::EConfigurationFileSourceControllerStatus;
using config::EConfigurationOutcome;
using config::EConfigurationScope;
	using config::EWorkspaceContextOutcome;
	using config::EWorkspaceKind;
	using workspace::EWorkspaceArtifactDocumentSourceStatus;
using platform::foundation::CallbackBoundary;
using platform::uri::Uri;
using platform::uri::UriIdentityService;

constexpr std::string_view kProfileDocumentKey = "profile.settings";
constexpr std::string_view kWorkspaceDocumentPrefix = "workspace.folder.settings/";
constexpr std::string_view kWorkspaceSettingsSourceId = "workspace.settings";

std::optional<std::string> WideToUtf8Strict(const std::wstring_view value)
{
	if (value.empty()) return std::string{};
	if (value.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return std::nullopt;
	const auto length = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
		static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
	if (length <= 0) return std::nullopt;
	std::string result(static_cast<std::size_t>(length), '\0');
	if (::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
		static_cast<int>(value.size()), result.data(), length, nullptr, nullptr) != length) return std::nullopt;
	return result;
}

std::optional<std::string> ContainerIconName(const std::wstring_view value)
{
	const auto manifestIcon = WideToUtf8Strict(value);
	if (!manifestIcon) return std::nullopt;
	return layout::WorkbenchContributionRegistry::ContainerIconName(*manifestIcon);
}

//! The file-source controller deliberately owns parse/apply/CAS tracking as one
//! operation. This boundary makes a read that completes after Stop terminally
//! cancelled before the controller can begin its post-read work.
class StopAwareFileService final : public platform::filesystem::IFileService {
public:
	StopAwareFileService(
		std::shared_ptr<platform::filesystem::IFileService> inner,
		std::shared_ptr<std::atomic_bool> stopRequested)
		: m_inner(std::move(inner))
		, m_stopRequested(std::move(stopRequested))
	{
	}

	platform::filesystem::FileResult<platform::filesystem::FileStat> Stat(const Uri& resource) override
	{
		return IsStopped()
			? platform::filesystem::FileResult<platform::filesystem::FileStat>::Failure(platform::filesystem::EFileResultStatus::Cancelled)
			: m_inner->Stat(resource);
	}

	platform::filesystem::FileResult<std::vector<platform::filesystem::DirectoryEntry>> Enumerate(const Uri& resource) override
	{
		return IsStopped()
			? platform::filesystem::FileResult<std::vector<platform::filesystem::DirectoryEntry>>::Failure(platform::filesystem::EFileResultStatus::Cancelled)
			: m_inner->Enumerate(resource);
	}

	platform::filesystem::FileResult<platform::filesystem::FileBytes> Read(
		const Uri& resource, const platform::filesystem::FileReadOptions& options) override
	{
		if (IsStopped()) return platform::filesystem::FileResult<platform::filesystem::FileBytes>::Failure(
			platform::filesystem::EFileResultStatus::Cancelled);
		auto result = m_inner->Read(resource, options);
		return IsStopped()
			? platform::filesystem::FileResult<platform::filesystem::FileBytes>::Failure(platform::filesystem::EFileResultStatus::Cancelled)
			: result;
	}

	platform::filesystem::FileResult<platform::filesystem::FileContentSnapshot> ReadVersioned(
		const Uri& resource, const platform::filesystem::FileReadOptions& options) override
	{
		if (IsStopped()) return platform::filesystem::FileResult<platform::filesystem::FileContentSnapshot>::Failure(
			platform::filesystem::EFileResultStatus::Cancelled);
		auto result = m_inner->ReadVersioned(resource, options);
		return IsStopped()
			? platform::filesystem::FileResult<platform::filesystem::FileContentSnapshot>::Failure(platform::filesystem::EFileResultStatus::Cancelled)
			: result;
	}

	platform::filesystem::FileConditionalReplaceResult ConditionalAtomicReplace(
		const Uri& resource,
		const platform::filesystem::FileBytes& bytes,
		const platform::filesystem::FileConditionalReplaceOptions& options) override
	{
		if (IsStopped()) return platform::filesystem::FileConditionalReplaceResult::Failure();
		auto result = m_inner->ConditionalAtomicReplace(resource, bytes, options);
		return IsStopped() ? platform::filesystem::FileConditionalReplaceResult::Failure() : result;
	}

	platform::filesystem::FileResult<std::unique_ptr<platform::filesystem::IFileWatch>> Watch(
		const Uri& resource, const platform::filesystem::FileWatchOptions& options) override
	{
		return IsStopped()
			? platform::filesystem::FileResult<std::unique_ptr<platform::filesystem::IFileWatch>>::Failure(platform::filesystem::EFileResultStatus::Cancelled)
			: m_inner->Watch(resource, options);
	}

private:
	[[nodiscard]] bool IsStopped() const noexcept
	{
		return m_stopRequested && m_stopRequested->load(std::memory_order_acquire);
	}

	std::shared_ptr<platform::filesystem::IFileService> m_inner;
	std::shared_ptr<std::atomic_bool> m_stopRequested;
};

// A listener can enter another runtime before stopping its own. Keep the
// entire nesting chain on the calling stack so admission never allocates.
class RuntimeCall final {
public:
	enum class Kind { Listener, Finalization };

	RuntimeCall(const void* gate, Kind kind) noexcept
		: m_gate(gate), m_kind(kind), m_previous(std::exchange(s_current, this)) {}
	~RuntimeCall() { s_current = m_previous; }
	RuntimeCall(const RuntimeCall&) = delete;
	RuntimeCall& operator=(const RuntimeCall&) = delete;

	[[nodiscard]] static bool Active(const void* gate, Kind kind) noexcept
	{
		for (const auto* call = s_current; call; call = call->m_previous) {
			if (call->m_gate == gate && call->m_kind == kind) return true;
		}
		return false;
	}

private:
	inline static thread_local const RuntimeCall* s_current = nullptr;
	const void* const m_gate;
	const Kind m_kind;
	const RuntimeCall* const m_previous;
};

// The owner relinquishes its claim under the source lock when the pending
// queue becomes empty. Unwinding must release the same claim without
// swallowing the underlying read failure or clearing a newer pending snapshot.
class WorkspaceReloadClaim final {
public:
	WorkspaceReloadClaim(std::mutex& mutex, bool& active) noexcept : m_mutex(mutex), m_active(active) {}
	WorkspaceReloadClaim(const WorkspaceReloadClaim&) = delete;
	WorkspaceReloadClaim& operator=(const WorkspaceReloadClaim&) = delete;
	~WorkspaceReloadClaim()
	{
		if (m_owned) {
			std::lock_guard lock(m_mutex);
			ReleaseLocked();
		}
	}

	void ReleaseLocked() noexcept
	{
		m_active = false;
		m_owned = false;
	}

private:
	std::mutex& m_mutex;
	bool& m_active;
	bool m_owned = true;
};

// Failure reporting can itself allocate. False means neither the operation
// nor its path-free diagnostic completed. Only a critical caller may then
// fail the runtime; advisory observers never own its lifecycle.
template<class Operation, class Report>
[[nodiscard]] bool CompleteOrDiagnose(Operation&& operation, Report&& report) noexcept
{
	return CallbackBoundary::Try(operation) || CallbackBoundary::Try(report);
}

std::wstring WorkspaceDocumentIdentity(
	const config::WorkspaceContextSnapshot& workspace,
	const Uri& folder)
{
	const auto folderIdentity = UriIdentityService::MakeComparisonKey(folder);
	// Folder documents keep their own stable URI identity. A multi-folder
	// workspace adds only its immutable configuration resource, never folder
	// order or the current membership list, so controller CAS tracking survives
	// add/remove/reorder transitions.
	std::wstring result = workspace.Kind() == EWorkspaceKind::Workspace && workspace.WorkspaceConfigUri()
		? UriIdentityService::MakeComparisonKey(*workspace.WorkspaceConfigUri())
		: folderIdentity;
	result = workspace.Kind() == EWorkspaceKind::Workspace
		? std::wstring(L"workspace:") + result
		: std::wstring(L"folder:") + result;
	result += L"|folder:";
	result += std::to_wstring(folderIdentity.size());
	result.push_back(L':');
	result += folderIdentity;
	return result;
}

bool HasSameFolders(
	const config::WorkspaceContextSnapshot& workspace,
	const std::vector<workspace::WorkspaceConfigurationFolder>& folders) noexcept
{
	if (workspace.Folders().size() != folders.size()) return false;
	for (std::size_t index = 0; index < folders.size(); ++index) {
		if (workspace.Folders()[index].displayName != folders[index].displayName
			|| !UriIdentityService::IsEqual(workspace.Folders()[index].uri, folders[index].uri)) return false;
	}
	return true;
}

std::vector<Uri> WorkspaceFolderUris(const config::WorkspaceContextSnapshot& workspace)
{
	std::vector<Uri> folders;
	folders.reserve(workspace.Folders().size());
	std::ranges::transform(workspace.Folders(), std::back_inserter(folders),
		[](const auto& folder) -> const Uri& { return folder.uri; });
	return folders;
}

config::ConfigurationFileWatchRequest SettingsWatchRequest(
	const Uri& profile, const config::WorkspaceContextSnapshot& workspace)
{
	return { profile, WorkspaceFolderUris(workspace), workspace.WorkspaceConfigUri() };
}

void RememberWorkspaceSettingsRevisions(
	config::JsoncConfigurationSourceRevisions& revisions,
	const config::ConfigurationBatchResult& result,
	const ConfigurationSource& source)
{
	revisions = config::JsoncConfigurationSourceRevisions::FromAccepted(result, [&](const auto& item) {
		return item.scope == source.scope && item.sourceId == source.sourceId;
	});
}

bool IsConfigurationSuccess(EConfigurationOutcome outcome) noexcept
{
	return outcome == EConfigurationOutcome::Applied
		|| outcome == EConfigurationOutcome::NoChange
		|| outcome == EConfigurationOutcome::Replayed;
}

bool HasSameConfigurationShape(
	const config::WorkspaceContextSnapshot& left,
	const config::WorkspaceContextSnapshot& right) noexcept
{
	if (left.Kind() != right.Kind() || left.IdentityKey() != right.IdentityKey()
		|| left.WorkspaceConfigUri().has_value() != right.WorkspaceConfigUri().has_value()
		|| left.Folders().size() != right.Folders().size()) {
		return false;
	}
	if (left.WorkspaceConfigUri()
		&& !UriIdentityService::IsEqual(*left.WorkspaceConfigUri(), *right.WorkspaceConfigUri())) {
		return false;
	}
	for (std::size_t index = 0; index < left.Folders().size(); ++index) {
		if (!UriIdentityService::IsEqual(left.Folders()[index].uri, right.Folders()[index].uri)) {
			return false;
		}
	}
	return true;
}

workspace::WorkspaceArtifactDocumentSourceRequest ArtifactRequest(const config::WorkspaceContextSnapshot& snapshot)
{
	return {
		.generation = snapshot.Revision() + 1,
		.workspaceFolders = WorkspaceFolderUris(snapshot),
		.workspaceConfiguration = snapshot.Kind() == EWorkspaceKind::Workspace
			? snapshot.WorkspaceConfigUri() : std::nullopt,
	};
}

bool HasSameArtifactTopology(
	const config::WorkspaceContextSnapshot& left,
	const config::WorkspaceContextSnapshot& right) noexcept
{
	if (left.Kind() != right.Kind() || left.IdentityKey() != right.IdentityKey()
		|| left.WorkspaceConfigUri().has_value() != right.WorkspaceConfigUri().has_value()
		|| left.Folders().size() != right.Folders().size()) {
		return false;
	}
	if (left.WorkspaceConfigUri()
		&& !UriIdentityService::IsEqual(*left.WorkspaceConfigUri(), *right.WorkspaceConfigUri())) {
		return false;
	}
	// Folder order affects Explorer presentation and settings reload order, but
	// it is not artifact source identity. Avoid clearing/re-reading `.vscode`
	// documents solely because the same multi-root members were reordered.
	return std::is_permutation(
		left.Folders().begin(), left.Folders().end(),
		right.Folders().begin(), right.Folders().end(),
		[](const auto& first, const auto& second) {
			return UriIdentityService::IsEqual(first.uri, second.uri);
		});
}

EWorkbenchRuntimeDiagnosticCode DiagnosticCodeFor(const ConfigurationFileSourceControllerResult& result)
{
	switch (result.status) {
	case EConfigurationFileSourceControllerStatus::ReadFailed:
		return EWorkbenchRuntimeDiagnosticCode::ReadFailed;
	case EConfigurationFileSourceControllerStatus::ParseFailed:
		return EWorkbenchRuntimeDiagnosticCode::ParseFailed;
	default:
		return EWorkbenchRuntimeDiagnosticCode::ApplyFailed;
	}
}

std::string DiagnosticMessageFor(const ConfigurationFileSourceControllerResult& result)
{
	if (result.status == EConfigurationFileSourceControllerStatus::ParseFailed && result.JsoncDiagnostic()) {
		return result.JsoncDiagnostic()->Message();
	}
	return result.Diagnostic().empty() ? "configuration source did not reach an accepted terminal state" : result.Diagnostic();
}

bool IsWorkspaceMutationSuccess(EWorkspaceContextOutcome outcome) noexcept
{
	return outcome == EWorkspaceContextOutcome::Succeeded || outcome == EWorkspaceContextOutcome::NotApplicable;
}

output::OutputServiceLimits RuntimeOutputServiceLimits() noexcept
{
	return output::OutputServiceLimits {
		.maximumOwners = 128U,
		.maximumChannels = 128U,
		.maximumTextBytesPerChannel = 1U << 20,
		.maximumPayloadBytes = 64U << 10,
		.maximumLogEntriesPerChannel = 4'096U,
		.maximumSubscriptions = 256U,
		.maximumRememberedOperations = 512U,
		.maximumPendingNotifications = 512U,
	};
}

} // namespace

// A callback pins the gate, not the runtime. Admission tracks borrowed owners
// through the last callback's handoff to lifecycle finalization. Service reads
// use a distinct lock so the drain never waits with publication locked.
class CWorkbenchRuntime::ListenerGate final {
public:
	explicit ListenerGate(CWorkbenchRuntime& owner) noexcept : m_owner(&owner) {}

	[[nodiscard]] std::lock_guard<std::mutex> LockState() { return std::lock_guard(m_stateMutex); }

	[[nodiscard]] CWorkbenchRuntime* Enter()
	{
		const std::lock_guard lock(m_admissionMutex);
		if (m_closed || !m_owner) return nullptr;
		++m_active;
		return m_owner;
	}

	void CloseAdmission()
	{
		const std::lock_guard lock(m_admissionMutex);
		m_closed = true;
	}

	[[nodiscard]] bool NeedsFinalization(const CWorkbenchRuntime& owner)
	{
		const std::lock_guard lock(m_admissionMutex);
		// Returning the slot and deciding who owns a deferred Stop must be
		// atomic. Keep the last slot counted until lifecycle exclusion is held.
		if (m_closed && m_owner == &owner && m_active == 1) return true;
		ReleaseLocked();
		return false;
	}

	void ReleaseFinal()
	{
		const std::lock_guard lock(m_admissionMutex);
		ReleaseLocked();
	}

	void WaitForDrain()
	{
		std::unique_lock lock(m_admissionMutex);
		m_drained.wait(lock, [this] { return m_active == 0; });
	}

	void Detach()
	{
		const std::lock_guard lock(m_admissionMutex);
		m_owner = nullptr;
	}

private:
	void ReleaseLocked() noexcept
	{
		if (--m_active == 0) m_drained.notify_all();
	}

	std::mutex m_stateMutex;
	std::mutex m_admissionMutex;
	std::condition_variable m_drained;
	CWorkbenchRuntime* m_owner;
	std::size_t m_active = 0;
	bool m_closed = false;
};

CWorkbenchRuntime::CWorkbenchRuntime(
	WorkbenchBootstrapContext bootstrap,
	std::vector<config::ConfigurationDescriptor> descriptors)
	: CWorkbenchRuntime(std::move(bootstrap), std::move(descriptors), {})
{
}

CWorkbenchRuntime::CWorkbenchRuntime(
	WorkbenchBootstrapContext bootstrap,
	std::vector<config::ConfigurationDescriptor> descriptors,
	WorkbenchRuntimeDependencies dependencies)
	: m_listenerGate(std::make_shared<ListenerGate>(*this))
	, m_bootstrap(std::move(bootstrap))
	, m_configuration(std::move(descriptors))
	, m_workspaceContext(m_bootstrap.WindowInstanceIdentity())
	, m_contributions()
	, m_layoutState(m_contributions.Snapshot())
	, m_layoutMementoStore(std::move(dependencies.layoutMementoStore))
	, m_statusbarVisibilityMementoStore(std::move(dependencies.statusbarVisibilityMementoStore))
	, m_fileService(std::move(dependencies.fileService))
	, m_recentlyOpenedWorkspaces(dependencies.recentlyOpenedWorkspaceStore
		? std::make_unique<recent::CRecentlyOpenedWorkspaceService>(std::move(dependencies.recentlyOpenedWorkspaceStore))
		: nullptr)
	, m_projects(dependencies.projectCatalogStore
		? std::make_unique<projects::CProjectCatalogService>(std::move(dependencies.projectCatalogStore))
		: nullptr)
	, m_agentSessionViewState(dependencies.agentSessionViewStateStore
		? std::make_unique<projects::CAgentSessionViewStateService>(
			std::move(dependencies.agentSessionViewStateStore))
		: nullptr)
	, m_agentSessionRestore(dependencies.agentSessionRestoreStore
		? std::make_unique<projects::CAgentSessionRestoreService>(
			std::move(dependencies.agentSessionRestoreStore))
		: nullptr)
	, m_senpManagement(std::move(dependencies.senpManagementService))
	, m_senpRuntime(m_senpManagement ? senp::CreateWin32SenpRuntimeService(*m_senpManagement) : nullptr)
	, m_senpLanguage(m_senpManagement ? senp::CreateSenpLanguageService(*m_senpManagement) : nullptr)
	, m_workspaceArtifacts(std::make_shared<workspace::CWorkspaceArtifactDocumentService>())
	, m_taskMarkerGenerations(std::make_shared<tasks::CTaskMarkerGenerationBook>())
	, m_taskExecution(std::move(dependencies.taskExecutionSessionFactory), {},
		[this](const std::uint64_t runId, const tasks::TaskConfigurationDefinition& definition)
			-> std::shared_ptr<tasks::ITaskRunObserver> {
			// The output provider is composed after this service; a run can
			// only start after Ready publication, so resolve it lazily here.
			output::IOutputService* output = nullptr;
			{
				const auto lock = m_listenerGate->LockState();
				output = BorrowedOutputLocked();
			}
			if (output == nullptr) return {};
			return tasks::MakeTaskRunObserverFactory(m_markers, *output, m_taskMarkerGenerations)(runId, definition);
		})
	, m_markers(problems::MarkerServiceLimits {
		.maximumOwners = 128U,
	})
	, m_outputProviderKind(dependencies.outputProviderKind)
	, m_outputProviderFactory(std::move(dependencies.outputProviderFactory))
	, m_sessionLogs(std::move(dependencies.sessionLogs))
	, m_scm(scm::SourceControlServiceLimits {
		.maximumOwners = 128U,
		.maximumProviders = 128U,
		.maximumGroupsPerProvider = 128U,
		.maximumResourcesPerGroup = 4'096U,
		.maximumPayloadBytes = 1U << 20,
		.maximumSubscriptions = 256U,
	})
	, m_stopRequested(std::make_shared<std::atomic_bool>(false))
{
	if (!m_fileService) {
		auto files = platform::filesystem::CreateWin32FileService();
		if (!files.Succeeded() || !files.Value()) {
			m_initializationFailure = files.Diagnostic().empty()
				? "local filesystem provider registration failed"
				: WideToUtf8Strict(files.Diagnostic()).value_or("local filesystem provider registration failed");
		} else {
		m_fileService = std::shared_ptr<platform::filesystem::IFileService>(std::move(files).TakeValue());
		}
	}
	if (m_fileService) {
		m_fileService = std::make_shared<StopAwareFileService>(std::move(m_fileService), m_stopRequested);
		m_workspaceEditing = std::make_unique<workspace::CWorkspaceEditingService>(*m_fileService);
		m_fileSources = std::make_unique<config::CConfigurationFileSourceController>(
			*m_fileService, m_configuration);
		m_settingsWriteback = std::make_unique<config::CSettingsWritebackCoordinator>(
			*m_fileService, *m_fileSources);
		m_fileWatches = std::make_unique<config::CConfigurationFileWatchController>(*m_fileService);
		m_workspaceArtifactSources = std::make_unique<workspace::CWorkspaceArtifactDocumentSourceController>(
			m_fileService, m_workspaceArtifacts);
	}
	const auto gate = m_listenerGate;
	m_workspaceArtifactSubscription = m_workspaceArtifacts->Observe(
		[gate](const workspace::WorkspaceArtifactDocumentServiceSnapshot& snapshot) {
			CWorkbenchRuntime::DispatchListener(gate, [&snapshot](CWorkbenchRuntime& owner) {
				owner.OnWorkspaceArtifactsChanged(snapshot);
			});
		});
	if (!m_workspaceArtifactSubscription) {
		m_initializationFailure = "workspace artifact listener registration failed";
	}
	m_outputProviderHealth.kind = m_outputProviderKind;
	m_outputProviderHealth.compiledIn = m_outputProviderKind == output::EOutputProviderKind::Cpp
		|| (m_outputProviderKind == output::EOutputProviderKind::Rust
			&& output::OutputServiceRustProvider::IsCompiledIn());
	// Compose the selected authority before Start so the C++ observational
	// candidate is attached before any producer can mutate the service. Rust
	// construction failure is retained as a Start-time typed failure; this
	// constructor never substitutes a C++ authority for an explicit Rust pick.
	(void)InitializeOutputProvider();
}

recent::IRecentlyOpenedWorkspaceService* CWorkbenchRuntime::RecentlyOpenedWorkspaces() noexcept
{
	const auto lock = m_listenerGate->LockState();
	return IsReadyForServiceAccessLocked() ? m_recentlyOpenedWorkspaces.get() : nullptr;
}

projects::IProjectCatalogService* CWorkbenchRuntime::Projects() noexcept
{
	const auto lock = m_listenerGate->LockState();
	return IsReadyForServiceAccessLocked() ? m_projects.get() : nullptr;
}

projects::IAgentSessionViewStateService* CWorkbenchRuntime::AgentSessionViewState() noexcept
{
	const auto lock = m_listenerGate->LockState();
	return IsReadyForServiceAccessLocked() ? m_agentSessionViewState.get() : nullptr;
}

projects::IAgentSessionRestoreService* CWorkbenchRuntime::AgentSessionRestore() noexcept
{
	const auto lock = m_listenerGate->LockState();
	return IsReadyForServiceAccessLocked() ? m_agentSessionRestore.get() : nullptr;
}

senp::ISenpManagementService* CWorkbenchRuntime::Extensions() noexcept
{
	const auto lock = m_listenerGate->LockState();
	return IsReadyForServiceAccessLocked() ? m_senpManagement.get() : nullptr;
}

bool CWorkbenchRuntime::RegisterExtensionWorkbenchContributions(
	const senp::ManagementSnapshot& snapshot)
{
	std::vector<layout::WorkbenchViewContainerDescriptor> containers;
	std::vector<layout::WorkbenchViewDescriptor> views;
	for (const auto& extension : snapshot.Extensions()) {
		// V2 declarations belong to the editor window's lazy runtime owner.
		if (extension.Runtime().SchemaVersion() == 2) continue;
		if (!extension.Installed() || !extension.Enabled() || !extension.BuiltIn()
			|| extension.Trust() != L"builtin") continue;

		const auto beforeContainers = containers.size();
		const auto beforeViews = views.size();
		for (const auto& contribution : extension.ViewContainers()) {
			const auto id = WideToUtf8Strict(contribution.Id());
			const auto title = WideToUtf8Strict(contribution.Title());
			const auto icon = ContainerIconName(contribution.Icon());
			if (!id || !title || !icon) return false;
			containers.push_back({
				.id = *id,
				.title = *title,
				.location = layout::EViewContainerLocation::Sidebar,
				.order = contribution.Order(),
				.icon = *icon,
				.supportedLocations = { layout::EViewContainerLocation::Sidebar,
					layout::EViewContainerLocation::AuxiliaryBar },
			});
		}
		for (const auto& contribution : extension.Views()) {
			// Host providers are executable product code, not package authority.
			// Unknown providers fail closed even for an integrity-pinned package.
			if (contribution.Provider() != L"sakura.projects") return false;
			const auto id = WideToUtf8Strict(contribution.Id());
			const auto containerId = WideToUtf8Strict(contribution.ContainerId());
			const auto title = WideToUtf8Strict(contribution.Title());
			if (!id || !containerId || !title) return false;
			views.push_back({
				.id = *id,
				.containerId = *containerId,
				.title = *title,
				.order = contribution.Order(),
				.provider = "sakura.projects",
			});
		}
		if ((containers.size() == beforeContainers) != (views.size() == beforeViews)) return false;
	}
	if (containers.empty() && views.empty()) return true;
	if (!m_contributions.RegisterExtensionContributions(containers, views)) return false;
	const auto reconciled = m_layoutState.Reconcile(m_contributions.Snapshot(), {
		.operation = {
			.operationId = "startup.senp.workbench-contributions",
			.expectedRevision = m_layoutState.Snapshot().Revision(),
		},
	});
	return reconciled.status == layout::EWorkbenchLayoutOperationStatus::Succeeded
		|| reconciled.status == layout::EWorkbenchLayoutOperationStatus::NotApplicable;
}

senp::ISenpRuntimeService* CWorkbenchRuntime::ExtensionRuntime() noexcept
{
	const auto lock = m_listenerGate->LockState();
	return IsReadyForServiceAccessLocked() ? m_senpRuntime.get() : nullptr;
}

senp::ISenpLanguageService* CWorkbenchRuntime::ExtensionLanguages() noexcept
{
	const auto lock = m_listenerGate->LockState();
	return IsReadyForServiceAccessLocked() ? m_senpLanguage.get() : nullptr;
}

CWorkbenchRuntime::~CWorkbenchRuntime()
{
	(void)Stop();
}

config::SettingsWritebackResult CWorkbenchRuntime::WriteSetting(const config::SettingsWritebackRequest& request)
{
	std::lock_guard lifecycleLock(m_lifecycleMutex);
	{
		const auto stateLock = m_listenerGate->LockState();
		if (IsStopRequested() || (m_state != EWorkbenchRuntimeState::Ready && m_state != EWorkbenchRuntimeState::ReadyWithDiagnostics)) {
			return { config::ESettingsWritebackStatus::Stopped, "workbench settings owner is not ready" };
		}
	}
	if (!m_settingsWriteback) {
		return { config::ESettingsWritebackStatus::Failed, "workbench settings writeback owner is unavailable" };
	}
	auto result = m_settingsWriteback->Write(request);
	return result;
}

config::WorkspaceContextResult CWorkbenchRuntime::SwitchToFolderWorkspace(
	platform::uri::Uri folderUri, std::wstring displayName)
{
	const auto failed = [this](std::string reason) {
		return config::WorkspaceContextResult {
			.outcome = EWorkspaceContextOutcome::Failed,
			.reason = std::move(reason),
			.snapshot = m_workspaceContext.Snapshot(),
		};
	};
	std::lock_guard lifecycleLock(m_lifecycleMutex);
	{
		const auto stateLock = m_listenerGate->LockState();
		if (!IsReadyForServiceAccessLocked()) return failed("workbench runtime is not ready");
	}
	const auto before = m_workspaceContext.Snapshot();
	auto operationId = NextWorkspaceOperationId();
	if (!operationId) return failed("workspace operation identifier space is exhausted");
	return m_workspaceContext.SetFolder({
		.operation = {
			.operationId = std::move(*operationId),
			.expectedRevision = before.Revision(),
		},
		.folderUri = std::move(folderUri),
		.displayName = std::move(displayName),
	});
}

workspace::WorkspaceEditingResult CWorkbenchRuntime::ReplaceCurrentWorkspaceFolders(
	const workspace::WorkspaceFoldersEditRequest& request)
{
	std::lock_guard lifecycleLock(m_lifecycleMutex);
	{
		const auto stateLock = m_listenerGate->LockState();
		if (!IsReadyForServiceAccessLocked()) return workspace::WorkspaceEditingResult::Failed("workbench runtime is not ready");
	}
	if (!m_workspaceEditing) return workspace::WorkspaceEditingResult::Failed("workspace editor is unavailable");
	const auto before = m_workspaceContext.Snapshot();
	if (before.Kind() != EWorkspaceKind::Workspace || !before.WorkspaceConfigUri()
		|| !UriIdentityService::IsEqual(*before.WorkspaceConfigUri(), request.source)
		|| !UriIdentityService::IsEqual(request.source, request.target)) {
		return workspace::WorkspaceEditingResult::Failed("workspace edit does not target the active saved workspace");
	}
	{
		std::lock_guard sourceLock(m_sourceMutex);
		if (m_workspaceReloadActive || m_exactWorkspaceAcceptanceActive) {
			return workspace::WorkspaceEditingResult::Failed("workspace semantic reload is already active");
		}
	}

	auto edited = m_workspaceEditing->ReplaceFolders(request);
	const auto& committed = edited.Committed();
	if (!committed) return edited;
	const auto expected = workspace::CWorkspaceConfigurationDocumentParser::Parse(
		committed->Document(), request.target);
	if (!expected.Succeeded()) return workspace::WorkspaceEditingResult::Failed("committed workspace document could not be parsed");

	{
		std::lock_guard sourceLock(m_sourceMutex);
		m_exactWorkspaceAcceptanceActive = true;
	}
	if (!platform::foundation::CallbackBoundary::Try([&] {
		ReloadWorkspaceSettingsNow(before, &committed->Document());
	})) {
		std::lock_guard sourceLock(m_sourceMutex);
		m_exactWorkspaceAcceptanceActive = false;
		return workspace::WorkspaceEditingResult::Failed("committed workspace document acceptance failed unexpectedly");
	}
	{
		std::lock_guard sourceLock(m_sourceMutex);
		m_exactWorkspaceAcceptanceActive = false;
		m_loadedWorkspaceRevision = m_workspaceContext.Snapshot().Revision();
	}

	const auto acceptedContext = m_workspaceContext.Snapshot();
	const auto acceptedDocument = WorkspaceConfiguration();
	if (acceptedContext.Kind() != EWorkspaceKind::Workspace
		|| !acceptedContext.WorkspaceConfigUri()
		|| !UriIdentityService::IsEqual(*acceptedContext.WorkspaceConfigUri(), request.target)
		|| !HasSameFolders(acceptedContext, expected.document->folders)
		|| !acceptedDocument.resource || !acceptedDocument.document
		|| !UriIdentityService::IsEqual(*acceptedDocument.resource, request.target)
		|| !HasSameFolders(acceptedContext, acceptedDocument.document->folders)) {
		UpdateWorkspaceArtifacts(acceptedContext);
		RefreshFileWatching();
		return workspace::WorkspaceEditingResult::Failed("committed workspace document was not accepted by the semantic workspace");
	}

	// The exact-acceptance guard suppressed the context listener. Reconcile the
	// two advisory consumers once, from the accepted semantic snapshot.
	UpdateWorkspaceArtifacts(acceptedContext);
	RefreshFileWatching();
	return edited;
}

workspace::WorkspaceConfigurationRuntimeSnapshot CWorkbenchRuntime::WorkspaceConfiguration() const
{
	std::shared_ptr<const workspace::WorkspaceConfigurationRuntimeSnapshot> current;
	{
		const auto lock = m_listenerGate->LockState();
		current = m_workspaceConfiguration;
	}
	// Copy folder metadata after releasing the publication lock. JSONC stays shared.
	return current ? *current : workspace::WorkspaceConfigurationRuntimeSnapshot{};
}

bool CWorkbenchRuntime::IsReadyForServiceAccessLocked() const noexcept
{
	return !IsStopRequested()
		&& (m_state == EWorkbenchRuntimeState::Ready
		|| m_state == EWorkbenchRuntimeState::ReadyWithDiagnostics);
}

problems::MarkerService* CWorkbenchRuntime::Markers() noexcept
{
	const auto lock = m_listenerGate->LockState();
	return IsReadyForServiceAccessLocked() ? &m_markers : nullptr;
}

const problems::MarkerService* CWorkbenchRuntime::Markers() const noexcept
{
	const auto lock = m_listenerGate->LockState();
	return IsReadyForServiceAccessLocked() ? &m_markers : nullptr;
}

output::IOutputService* CWorkbenchRuntime::Output() noexcept
{
	const auto lock = m_listenerGate->LockState();
	return IsReadyForServiceAccessLocked() ? BorrowedOutputLocked() : nullptr;
}

output::IOutputService* CWorkbenchRuntime::BorrowedOutputLocked() const noexcept
{
	if (m_fileBackedOutput) return m_fileBackedOutput.get();
	return m_outputProvider.get();
}

std::optional<std::filesystem::path> CWorkbenchRuntime::OutputLogFile(
	std::string_view ownerId, std::string_view channelId) const
{
	const auto lock = m_listenerGate->LockState();
	if (!IsReadyForServiceAccessLocked() || !m_fileBackedOutput) return std::nullopt;
	return m_fileBackedOutput->LogFileFor(ownerId, channelId);
}

std::optional<std::filesystem::path> CWorkbenchRuntime::ProblemsSnapshotFile() const
{
	const auto lock = m_listenerGate->LockState();
	if (!IsReadyForServiceAccessLocked() || !m_problemsSnapshotFile) return std::nullopt;
	return m_problemsSnapshotFile->File();
}

void CWorkbenchRuntime::StartSessionLogs() noexcept
{
	if (!m_sessionLogs || !m_sessionLogs->files || !m_outputProvider || m_outputLogWriter || m_problemsSnapshotFile) return;
	const auto failed = [this](std::string key, std::string message) {
		SetDiagnostic(std::move(key), WorkbenchRuntimeDiagnostic {
			EWorkbenchRuntimeDiagnosticSource::SessionLogs,
			EWorkbenchRuntimeDiagnosticCode::InternalFailure,
			std::move(message),
		});
	};
	// A failed Log writer leaves its in-memory service authoritative, even
	// if projecting the setup failure into a runtime diagnostic also fails.
	(void)CompleteOrDiagnose([&] {
		const logs::LogSessionLayout layout{
			.root = m_sessionLogs->root,
			.sessionName = logs::FormatLogSessionFolderName(logs::CurrentLocalLogTimestamp(), m_sessionLogs->processId),
		};
		const auto files = m_sessionLogs->files;
		if (!files->CreateDirectories(layout.WindowFolder())) {
			failed("logs.session", "the session logs folder could not be created; Output and Problems stay in memory only");
			return;
		}
		const auto gate = m_listenerGate;
		const auto reportFailing = [gate](std::string key, std::string message) {
			return [gate, key = std::move(key), message = std::move(message)](bool failing) {
				CWorkbenchRuntime::DispatchListener(gate, [&](CWorkbenchRuntime& owner) {
					if (!failing) {
						owner.SetDiagnostic(key, std::nullopt);
						return;
					}
					owner.SetDiagnostic(key, WorkbenchRuntimeDiagnostic {
						EWorkbenchRuntimeDiagnosticSource::SessionLogs,
						EWorkbenchRuntimeDiagnosticCode::InternalFailure,
						message,
					});
				});
			};
		};
		auto writer = std::make_unique<logs::COutputLogFileWriter>(layout.WindowFolder(), files,
			logs::OutputLogFileWriterLimits{},
			reportFailing("logs.output", "a Log channel's file could not be written; the channel itself is unaffected"));
		// Retention deletes old session folders; do that I/O on the writer's
		// worker, not on the starting thread, and give it up once Stop begins.
		std::unique_ptr<logs::CFileBackedOutputService> fileBacked;
		if (writer->Start([files, layout](const std::function<bool()>& stopRequested) {
				(void)logs::PrepareLogSession(*files, layout, logs::IsLogSessionProcessRunning, stopRequested);
			})) {
			fileBacked = std::make_unique<logs::CFileBackedOutputService>(*m_outputProvider, *writer);
		} else {
			writer.reset();
			failed("logs.output", "the Log file writer could not start; Log channels stay in memory only");
		}
		// problems.json does not depend on the Log writer.
		auto problemsFile = std::make_unique<logs::CProblemsSnapshotFileWriter>(m_markers,
			layout.WindowFolder() / std::wstring(logs::kProblemsSnapshotFileName), files,
			logs::CProblemsSnapshotFileWriter::WritePolicy{},
			reportFailing("logs.problems", "problems.json could not be written; the Problems view is unaffected"));
		if (!problemsFile->Start()) {
			problemsFile.reset();
			failed("logs.problems", "the problems.json writer could not start");
		}
		const auto lock = m_listenerGate->LockState();
		m_outputLogWriter = std::move(writer);
		m_fileBackedOutput = std::move(fileBacked);
		m_problemsSnapshotFile = std::move(problemsFile);
	}, [&] {
		failed("logs.session", "session logs could not start; Output and Problems stay in memory only");
	});
}

config::WorkspaceContextResult CWorkbenchRuntime::SwitchToWorkspaceConfiguration(
	platform::uri::Uri workspaceConfigUri)
{
	const auto failed = [this](std::string reason) {
		return config::WorkspaceContextResult{
			.outcome = EWorkspaceContextOutcome::Failed,
			.reason = std::move(reason),
			.snapshot = m_workspaceContext.Snapshot(),
		};
	};
	if (workspaceConfigUri.Scheme() != L"file") return failed("workspace configuration must be a file URI");
	std::lock_guard lifecycleLock(m_lifecycleMutex);
	{
		const auto stateLock = m_listenerGate->LockState();
		if (!IsReadyForServiceAccessLocked()) return failed("workbench runtime is not ready");
	}
	const auto read = m_fileService->Read(workspaceConfigUri,
		{ .maximumBytes = config::CJsoncConfigurationSource::kMaximumInputBytes });
	if (!read.Succeeded() || !read.Value()) return failed("workspace configuration document could not be read");
	std::string utf8(read.Value()->begin(), read.Value()->end());
	const auto parsed = workspace::CWorkspaceConfigurationDocumentParser::Parse(utf8, workspaceConfigUri);
	if (!parsed.Succeeded()) return failed("workspace configuration document could not be parsed");
	std::vector<config::WorkspaceFolderDescriptor> folders;
	folders.reserve(parsed.document->folders.size());
	for (const auto& folder : parsed.document->folders) folders.push_back({ folder.uri, folder.displayName });
	const auto before = m_workspaceContext.Snapshot();
	const auto operationId = NextWorkspaceOperationId();
	if (!operationId) return failed("workspace operation identifier space is exhausted");
	return m_workspaceContext.SetWorkspace({
		.operation = { .operationId = *operationId, .expectedRevision = before.Revision() },
		.workspaceConfigUri = std::move(workspaceConfigUri),
		.folders = std::move(folders),
	});
}

workspace::WorkspaceConfigurationParseResult CWorkbenchRuntime::InspectWorkspaceConfiguration(
	const platform::uri::Uri& workspaceConfigUri)
{
	if (workspaceConfigUri.Scheme() != L"file") return {};
	std::lock_guard lifecycleLock(m_lifecycleMutex);
	{
		const auto stateLock = m_listenerGate->LockState();
		if (!IsReadyForServiceAccessLocked()) return {};
	}
	const auto read = m_fileService->Read(workspaceConfigUri,
		{ .maximumBytes = config::CJsoncConfigurationSource::kMaximumInputBytes });
	if (!read.Succeeded() || !read.Value()) return {};
	const std::string utf8(read.Value()->begin(), read.Value()->end());
	return workspace::CWorkspaceConfigurationDocumentParser::Parse(utf8, workspaceConfigUri);
}

const output::IOutputService* CWorkbenchRuntime::Output() const noexcept
{
	const auto lock = m_listenerGate->LockState();
	return IsReadyForServiceAccessLocked() ? BorrowedOutputLocked() : nullptr;
}

output::OutputProviderHealthSnapshot CWorkbenchRuntime::OutputProviderHealth() const noexcept
{
	// Provider identity and the factory snapshot are immutable after construction.
	// Do not take the runtime lifecycle lock here: an advisory callback may read
	// health while an external Stop owns that lock and waits for callback drain.
	auto health = m_outputProviderHealth;
	if (!m_outputProvider) return health;
	// The provider owns all live counters and terminal state. Only immutable
	// factory composition metadata is overlaid here; never infer health from a
	// model snapshot or from a concrete provider RTTI type.
	health = m_outputProvider->Health();
	health.kind = m_outputProviderHealth.kind;
	health.factoryStatus = m_outputProviderHealth.factoryStatus;
	health.testOverrideActive = m_outputProviderHealth.testOverrideActive;
	health.compiledIn = m_outputProviderHealth.compiledIn;
	return health;
}

bool CWorkbenchRuntime::InitializeOutputProvider() noexcept
{
	if (m_outputProvider) return true;
	if (m_outputProviderInitializationAttempted) return false;
	m_outputProviderInitializationAttempted = true;
	m_outputProviderHealth.kind = m_outputProviderKind;
	m_outputProviderHealth.initializationStage =
		output::EOutputProviderInitializationStage::FactorySelection;
	m_outputProviderHealth.counters.initializationAttempts = 1;

	output::OutputProviderFactoryResult result;
	if (!CallbackBoundary::Try([&] {
		result = output::CreateOutputProvider({
			.kind = m_outputProviderKind,
			.limits = RuntimeOutputServiceLimits(),
		}, m_outputProviderFactory);
	})) {
		// Commit the one-shot health result before attempting any diagnostic
		// allocation. A failed factory is never retried with another provider.
		m_outputProviderHealth.factoryStatus = output::EOutputProviderFactoryStatus::InitializationFailed;
		m_outputProviderHealth.lifecycle = output::EOutputProviderLifecycle::Unavailable;
		m_outputProviderHealth.fault = output::EOutputProviderFault::Initialization;
		m_outputProviderHealth.lastBoundary = output::EOutputProviderBoundary::Factory;
		m_outputProviderHealth.failureBoundary = output::EOutputProviderBoundary::Factory;
		m_outputProviderHealth.available = false;
		m_outputProviderHealth.counters.boundaryFailures = 1;
		m_outputProviderHealth.testOverrideActive = m_outputProviderFactory.OverrideFor(m_outputProviderKind) != nullptr;
		if (!CallbackBoundary::Try([this] {
			m_outputProviderInitializationFailure = "Output provider initialization failed unexpectedly";
		})) {
			// Start supplies the fixed fallback when no detail can be stored.
			m_outputProviderInitializationFailure.clear();
		}
		return false;
	}

	m_outputProviderHealth = result.Health();
	if (!result.Succeeded()) {
		m_outputProviderInitializationFailure = std::move(result).TakeDiagnostic();
		return false;
	}

	// Publish the selected authority once. The migration candidate is an
	// observer, so its failure cannot turn an installed provider into a
	// failed initialization or construct a fallback authority.
	m_outputProvider = std::move(result).TakeProvider();
	if (m_outputProviderKind == output::EOutputProviderKind::Cpp) {
		if (auto* cppAuthority = dynamic_cast<output::OutputService*>(m_outputProvider.get())) {
			m_outputCandidate = CallbackBoundary::Invoke([&] {
				return std::make_unique<output::OutputServiceRustCandidate>(*cppAuthority, RuntimeOutputServiceLimits());
			}, []() noexcept { return std::unique_ptr<output::OutputServiceRustCandidate>{}; });
		}
	}
	return true;
}

scm::SourceControlService* CWorkbenchRuntime::Scm() noexcept
{
	const auto lock = m_listenerGate->LockState();
	return IsReadyForServiceAccessLocked() ? &m_scm : nullptr;
}

const scm::SourceControlService* CWorkbenchRuntime::Scm() const noexcept
{
	const auto lock = m_listenerGate->LockState();
	return IsReadyForServiceAccessLocked() ? &m_scm : nullptr;
}

std::optional<tasks::FolderTaskCatalogSnapshot> CWorkbenchRuntime::TaskCatalogForFolder(
	const platform::uri::Uri& folderUri) const
{
	const auto lock = m_listenerGate->LockState();
	if (!IsReadyForServiceAccessLocked()) return std::nullopt;
	return m_taskCatalogs.SnapshotForFolder(folderUri);
}

tasks::TaskExecutionService* CWorkbenchRuntime::TaskExecution() noexcept
{
	const auto lock = m_listenerGate->LockState();
	return IsReadyForServiceAccessLocked() ? &m_taskExecution : nullptr;
}

const tasks::TaskExecutionService* CWorkbenchRuntime::TaskExecution() const noexcept
{
	const auto lock = m_listenerGate->LockState();
	return IsReadyForServiceAccessLocked() ? &m_taskExecution : nullptr;
}

WorkbenchRuntimeSnapshot CWorkbenchRuntime::Snapshot() const
{
	const auto lock = m_listenerGate->LockState();
	std::vector<WorkbenchRuntimeDiagnostic> diagnostics;
	diagnostics.reserve(m_diagnostics.size());
	for (const auto& item : m_diagnostics) diagnostics.push_back(item.second);
	return { m_state, m_revision, std::move(diagnostics) };
}

WorkbenchRuntimeResult CWorkbenchRuntime::CurrentResult(EWorkbenchRuntimeResultCode code) const
{
	return { code, Snapshot() };
}

bool CWorkbenchRuntime::IsStopRequested() const noexcept
{
	return m_stopRequested && m_stopRequested->load(std::memory_order_acquire);
}

bool CWorkbenchRuntime::IsExecutingListener() const noexcept
{
	return RuntimeCall::Active(m_listenerGate.get(), RuntimeCall::Kind::Listener);
}

void CWorkbenchRuntime::DispatchListener(
	std::shared_ptr<ListenerGate> gate,
	const std::function<void(CWorkbenchRuntime&)>& callback) noexcept
{
	auto* const activeOwner = gate->Enter();
	if (!activeOwner) return;
	{
		const RuntimeCall listener(gate.get(), RuntimeCall::Kind::Listener);
		// The observer owns its domain diagnostic. Even a throwing observer
		// must return its active count and hand off a pending Stop below.
		(void)CallbackBoundary::Try([&] { callback(*activeOwner); });
	}

	if (!gate->NeedsFinalization(*activeOwner)) return;
	// Keep this callback counted until the runtime lifecycle lock protects the
	// raw owner. A concurrent destructor therefore cannot drain the gate and
	// destroy the runtime in the gap between callback completion and finalization.
	std::lock_guard lifecycleLock(activeOwner->m_lifecycleMutex);
	gate->ReleaseFinal();
	(void)activeOwner->CompleteStopAfterListeners();
}

WorkbenchRuntimeResult CWorkbenchRuntime::FailStart(
	EWorkbenchRuntimeDiagnosticCode code,
	std::string message)
{
	m_workspaceSubscription.Reset();
	m_workspaceArtifactSubscription.reset();
	// A failed bootstrap is terminal. The services may not have been exposed,
	// but their callback-draining Stop boundary must still be completed.
	(void)StopOwnedServices();
	{
		const auto lock = m_listenerGate->LockState();
		m_state = EWorkbenchRuntimeState::Failed;
		if (m_revision != std::numeric_limits<std::uint64_t>::max()) ++m_revision;
		if (!CallbackBoundary::Try([&] {
			m_diagnostics.insert_or_assign("bootstrap", WorkbenchRuntimeDiagnostic {
				EWorkbenchRuntimeDiagnosticSource::Bootstrap,
				code,
				std::move(message),
			});
		})) {
			// The state is already final. Report it without a second allocation
			// for a copy of the diagnostic list under the same memory pressure.
			return { EWorkbenchRuntimeResultCode::Failed, { m_state, m_revision, {} } };
		}
	}
	return CurrentResult(EWorkbenchRuntimeResultCode::Failed);
}

void CWorkbenchRuntime::RefreshReadyStateLocked()
{
	if (m_state == EWorkbenchRuntimeState::Ready || m_state == EWorkbenchRuntimeState::ReadyWithDiagnostics) {
		m_state = m_diagnostics.empty() ? EWorkbenchRuntimeState::Ready : EWorkbenchRuntimeState::ReadyWithDiagnostics;
	}
}

bool CWorkbenchRuntime::HasTerminalState() const
{
	const auto lock = m_listenerGate->LockState();
	return m_state == EWorkbenchRuntimeState::Failed || m_state == EWorkbenchRuntimeState::Stopped;
}

void CWorkbenchRuntime::SetDiagnostic(std::string key, std::optional<WorkbenchRuntimeDiagnostic> diagnostic)
{
	const auto lock = m_listenerGate->LockState();
	if (m_state == EWorkbenchRuntimeState::Stopped || m_state == EWorkbenchRuntimeState::Failed) return;
	bool changed = false;
	if (diagnostic) {
		auto found = m_diagnostics.find(key);
		if (found == m_diagnostics.end() || !found->second.SameContent(*diagnostic)) {
			m_diagnostics.insert_or_assign(std::move(key), std::move(*diagnostic));
			changed = true;
		}
	} else {
		changed = m_diagnostics.erase(key) != 0;
	}
	if (changed) {
		if (m_revision == std::numeric_limits<std::uint64_t>::max()) {
			m_state = EWorkbenchRuntimeState::Failed;
			return;
		}
		++m_revision;
	}
	RefreshReadyStateLocked();
}

std::optional<std::string> CWorkbenchRuntime::NextWorkspaceDocumentKey()
{
	if (m_nextWorkspaceDocument == std::numeric_limits<std::uint64_t>::max()) return std::nullopt;
	return std::string(kWorkspaceDocumentPrefix) + std::to_string(m_nextWorkspaceDocument++);
}

std::optional<std::string> CWorkbenchRuntime::NextWorkspaceOperationId()
{
	if (m_nextWorkspaceOperation == std::numeric_limits<std::uint64_t>::max()) return std::nullopt;
	return "sakura.workbench.workspace.v1/" + std::to_string(m_nextWorkspaceOperation++);
}

void CWorkbenchRuntime::RecordWorkspaceDocumentDiagnostic(
	std::string key, EWorkbenchRuntimeDiagnosticCode code, std::string message)
{
	SetDiagnostic(std::move(key), WorkbenchRuntimeDiagnostic {
		EWorkbenchRuntimeDiagnosticSource::WorkspaceSettings,
		code,
		std::move(message),
	});
}

void CWorkbenchRuntime::SetWorkspaceConfigurationSnapshot(std::optional<platform::uri::Uri> resource,
	std::shared_ptr<const workspace::WorkspaceConfigurationDocument> document,
	std::vector<workspace::WorkspaceFolderResourceSnapshot> resources)
{
	if (IsStopRequested()) return;
	std::shared_ptr<const workspace::WorkspaceConfigurationRuntimeSnapshot> retired;
	{
		const auto lock = m_listenerGate->LockState();
		if (m_state == EWorkbenchRuntimeState::Stopped || m_state == EWorkbenchRuntimeState::Failed) return;
		const auto revision = m_workspaceConfiguration ? m_workspaceConfiguration->revision : 0;
		const auto next = revision == std::numeric_limits<std::uint64_t>::max() ? 0 : revision + 1;
		auto accepted = std::make_shared<const workspace::WorkspaceConfigurationRuntimeSnapshot>(
			next, std::move(resource), std::move(document), std::move(resources));
		retired = std::exchange(m_workspaceConfiguration, std::move(accepted));
	}
}

bool CWorkbenchRuntime::ApplyWorkspaceSettings(
	const config::WorkspaceContextSnapshot& snapshot,
	const std::optional<platform::serialization::JsoncValue::Object>& settings)
{
	if (IsStopRequested()) return false;
	if (!snapshot.WorkspaceConfigUri()) {
		RecordWorkspaceDocumentDiagnostic("workspace.settings", EWorkbenchRuntimeDiagnosticCode::ApplyFailed,
			"workspace settings have no workspace configuration identity");
		return false;
	}
	if (m_workspaceSettingsActive && m_workspaceSettingsResource
		&& !UriIdentityService::IsEqual(*m_workspaceSettingsResource, *snapshot.WorkspaceConfigUri())) {
		ClearWorkspaceSettings();
		if (m_workspaceSettingsActive) return false;
	}
	auto operationId = NextWorkspaceOperationId();
	if (!operationId) {
		RecordWorkspaceDocumentDiagnostic("workspace.settings", EWorkbenchRuntimeDiagnosticCode::ApplyFailed,
			"workspace configuration operation identifier space is exhausted");
		return false;
	}
	const ConfigurationTarget target{ m_bootstrap.UserDataProfile().SelectedProfileId(), snapshot.WorkspaceConfigUri() };
	const ConfigurationSource source {
		EConfigurationScope::Workspace, target, std::string(kWorkspaceSettingsSourceId), 0,
	};
	const platform::serialization::JsoncValue::Object empty;
	const auto applied = config::CJsoncConfigurationSource::ApplyObject(
		m_configuration, settings ? *settings : empty, source, std::move(*operationId),
		m_workspaceSettingsActive ? std::optional(m_workspaceSettingsRevisions) : std::nullopt);
	if (IsStopRequested()) return false;
	if (!applied.Parsed()) {
		RecordWorkspaceDocumentDiagnostic("workspace.settings", EWorkbenchRuntimeDiagnosticCode::ParseFailed,
			"workspace settings could not be adapted as configuration");
		return false;
	}
	if (!IsConfigurationSuccess(applied.result.outcome)) {
		RecordWorkspaceDocumentDiagnostic("workspace.settings", EWorkbenchRuntimeDiagnosticCode::ApplyFailed,
			"workspace settings replacement did not reach an accepted terminal state");
		return false;
	}
	RememberWorkspaceSettingsRevisions(m_workspaceSettingsRevisions, applied.result, source);
	m_workspaceSettingsActive = true;
	m_workspaceSettingsResource = snapshot.WorkspaceConfigUri();
	SetDiagnostic("workspace.settings", std::nullopt);
	return true;
}

void CWorkbenchRuntime::ClearWorkspaceSettings()
{
	if (IsStopRequested()) return;
	if (!m_workspaceSettingsActive || !m_workspaceSettingsResource) return;
	auto operationId = NextWorkspaceOperationId();
	if (!operationId) {
		RecordWorkspaceDocumentDiagnostic("workspace.settings", EWorkbenchRuntimeDiagnosticCode::ApplyFailed,
			"workspace configuration operation identifier space is exhausted");
		return;
	}
	const ConfigurationTarget target{ m_bootstrap.UserDataProfile().SelectedProfileId(), m_workspaceSettingsResource };
	const ConfigurationSource source {
		EConfigurationScope::Workspace, target, std::string(kWorkspaceSettingsSourceId), 0,
	};
	const platform::serialization::JsoncValue::Object empty;
	const auto applied = config::CJsoncConfigurationSource::ApplyObject(
		m_configuration, empty, source, std::move(*operationId), m_workspaceSettingsRevisions);
	if (!applied.Parsed() || !IsConfigurationSuccess(applied.result.outcome)) {
		RecordWorkspaceDocumentDiagnostic("workspace.settings", EWorkbenchRuntimeDiagnosticCode::ApplyFailed,
			"previous workspace settings could not be cleared");
		return;
	}
	m_workspaceSettingsRevisions = {};
	m_workspaceSettingsActive = false;
	m_workspaceSettingsResource.reset();
	SetDiagnostic("workspace.settings", std::nullopt);
}

void CWorkbenchRuntime::ClearWorkspaceFolderSettings()
{
	for (auto active = m_activeWorkspaceDocuments.begin(); active != m_activeWorkspaceDocuments.end();) {
		if (IsStopRequested()) return;
		const auto key = active->second;
		const auto removed = m_fileSources->Remove(key);
		RecordFileSourceResult(key, EWorkbenchRuntimeDiagnosticSource::WorkspaceSettings, removed);
		if (removed.Succeeded()) {
			active = m_activeWorkspaceDocuments.erase(active);
		} else {
			++active;
		}
	}
	for (const auto& diagnosticKey : m_workspaceDiagnosticKeys) {
		if (std::none_of(m_activeWorkspaceDocuments.begin(), m_activeWorkspaceDocuments.end(),
			[&diagnosticKey](const auto& active) { return active.second == diagnosticKey; })) {
			SetDiagnostic(diagnosticKey, std::nullopt);
		}
	}
	m_workspaceDiagnosticKeys.clear();
	for (const auto& active : m_activeWorkspaceDocuments) m_workspaceDiagnosticKeys.insert(active.second);
}

void CWorkbenchRuntime::RecordFileSourceResult(
	std::string diagnosticKey,
	EWorkbenchRuntimeDiagnosticSource source,
	const ConfigurationFileSourceControllerResult& result)
{
	if (IsStopRequested()) return;
	if (result.Succeeded()) {
		SetDiagnostic(std::move(diagnosticKey), std::nullopt);
		return;
	}
	SetDiagnostic(std::move(diagnosticKey), WorkbenchRuntimeDiagnostic {
		source,
		DiagnosticCodeFor(result),
		DiagnosticMessageFor(result),
	});
}

void CWorkbenchRuntime::RestoreInitialLayoutMemento()
{
	if (!m_layoutMementoStore) return;
	m_layoutPersistenceReady = false;
	const auto result = m_layoutMementoStore->Load();
	const auto recordFailure = [this](EWorkbenchRuntimeDiagnosticCode code, std::string message) {
		SetDiagnostic("layout.restore", WorkbenchRuntimeDiagnostic {
			EWorkbenchRuntimeDiagnosticSource::Layout,
			code,
			std::move(message),
		});
	};

	switch (result.status) {
	case layout::EWorkbenchLayoutMementoLoadStatus::Loaded: {
		if (!result.snapshot) {
			recordFailure(EWorkbenchRuntimeDiagnosticCode::LayoutRestoreFailed,
				"layout memento store returned no snapshot for a loaded result");
			return;
		}
		const auto hydrated = m_layoutState.HydrateInitialState(*result.snapshot);
		if (!hydrated.Succeeded()) {
			recordFailure(EWorkbenchRuntimeDiagnosticCode::LayoutRestoreFailed,
				"stored layout memento could not be applied atomically");
			return;
		}
		m_layoutBaselineRevision = hydrated.Snapshot().Revision();
		m_layoutPersistenceReady = true;
		SetDiagnostic("layout.restore", std::nullopt);
		return;
	}
	case layout::EWorkbenchLayoutMementoLoadStatus::NotFound:
		m_layoutBaselineRevision = m_layoutState.Snapshot().Revision();
		m_layoutPersistenceReady = true;
		SetDiagnostic("layout.restore", std::nullopt);
		return;
	case layout::EWorkbenchLayoutMementoLoadStatus::InvalidStoredMemento:
		recordFailure(EWorkbenchRuntimeDiagnosticCode::LayoutRestoreFailed,
			"stored layout memento is invalid and was preserved without replacement");
		return;
	case layout::EWorkbenchLayoutMementoLoadStatus::Unavailable:
		recordFailure(EWorkbenchRuntimeDiagnosticCode::LayoutPersistenceUnavailable,
			"layout persistence was unavailable during startup");
		return;
	case layout::EWorkbenchLayoutMementoLoadStatus::Failed:
		recordFailure(EWorkbenchRuntimeDiagnosticCode::LayoutRestoreFailed,
			"layout memento restore failed");
		return;
	}
	recordFailure(EWorkbenchRuntimeDiagnosticCode::LayoutRestoreFailed,
		"layout memento restore returned an unknown terminal state");
}

void CWorkbenchRuntime::RestoreStatusbarVisibilityMemento()
{
	m_statusbarPersistenceReady = false;
	if (!m_statusbarVisibilityMementoStore) return;
	const auto result = m_statusbarVisibilityMementoStore->Load();
	using LoadStatus = statusbar::EStatusbarMementoLoadStatus;
	switch (result.status) {
	case LoadStatus::Loaded:
	case LoadStatus::NotFound:
		if (!result.hiddenIds || !m_statusbarState.RestoreHiddenIds(*result.hiddenIds)) {
			SetDiagnostic("statusbar.restore", WorkbenchRuntimeDiagnostic{
				EWorkbenchRuntimeDiagnosticSource::Layout,
				EWorkbenchRuntimeDiagnosticCode::LayoutRestoreFailed,
				"status bar visibility memento could not be applied",
			});
			return;
		}
		m_statusbarPersistenceReady = true;
		SetDiagnostic("statusbar.restore", std::nullopt);
		return;
	case LoadStatus::Unavailable:
		SetDiagnostic("statusbar.restore", WorkbenchRuntimeDiagnostic{
			EWorkbenchRuntimeDiagnosticSource::Layout,
			EWorkbenchRuntimeDiagnosticCode::LayoutPersistenceUnavailable,
			"status bar visibility persistence was unavailable",
		});
		return;
	case LoadStatus::Invalid:
	case LoadStatus::Failed:
		SetDiagnostic("statusbar.restore", WorkbenchRuntimeDiagnostic{
			EWorkbenchRuntimeDiagnosticSource::Layout,
			EWorkbenchRuntimeDiagnosticCode::LayoutRestoreFailed,
			"status bar visibility memento was invalid or failed",
		});
		return;
	}
}

statusbar::StatusbarMementoSaveResult CWorkbenchRuntime::PersistStatusbarVisibility()
{
	using SaveStatus = statusbar::EStatusbarMementoSaveStatus;
	if (!m_statusbarVisibilityMementoStore || !m_statusbarPersistenceReady) {
		return { SaveStatus::Unavailable, L"status bar visibility persistence is unavailable" };
	}
	const auto snapshot = m_statusbarState.Snapshot();
	const auto result = m_statusbarVisibilityMementoStore->Save(snapshot.HiddenIds());
	if (result.Succeeded()) SetDiagnostic("statusbar.persist", std::nullopt);
	else SetDiagnostic("statusbar.persist", WorkbenchRuntimeDiagnostic{
		EWorkbenchRuntimeDiagnosticSource::Layout,
		result.status == SaveStatus::Conflict
			? EWorkbenchRuntimeDiagnosticCode::LayoutPersistenceConflict
			: EWorkbenchRuntimeDiagnosticCode::LayoutPersistFailed,
		"status bar visibility memento was not persisted",
	});
	return result;
}

void CWorkbenchRuntime::PersistFinalLayoutMemento() noexcept
{
	if (!m_layoutMementoStore || !m_layoutPersistenceReady) return;
	// An unreportable save failure cannot veto Stop or trigger a second write.
	(void)CompleteOrDiagnose([&] {
		const auto snapshot = m_layoutState.MementoSnapshot();
		if (snapshot.Revision() == m_layoutBaselineRevision) return;
		const auto result = m_layoutMementoStore->Save(snapshot);
		switch (result.status) {
		case layout::EWorkbenchLayoutMementoSaveStatus::Persisted:
		case layout::EWorkbenchLayoutMementoSaveStatus::NotDirty:
			SetDiagnostic("layout.persist", std::nullopt);
			return;
		case layout::EWorkbenchLayoutMementoSaveStatus::Conflict:
			SetDiagnostic("layout.persist", WorkbenchRuntimeDiagnostic {
				EWorkbenchRuntimeDiagnosticSource::Layout,
				EWorkbenchRuntimeDiagnosticCode::LayoutPersistenceConflict,
				"layout memento was not overwritten after a storage conflict",
			});
			return;
		case layout::EWorkbenchLayoutMementoSaveStatus::Unavailable:
		case layout::EWorkbenchLayoutMementoSaveStatus::Stopped:
			SetDiagnostic("layout.persist", WorkbenchRuntimeDiagnostic {
				EWorkbenchRuntimeDiagnosticSource::Layout,
				EWorkbenchRuntimeDiagnosticCode::LayoutPersistenceUnavailable,
				"layout persistence became unavailable during shutdown",
			});
			return;
		case layout::EWorkbenchLayoutMementoSaveStatus::RetryExhausted:
		case layout::EWorkbenchLayoutMementoSaveStatus::Failed:
			SetDiagnostic("layout.persist", WorkbenchRuntimeDiagnostic {
				EWorkbenchRuntimeDiagnosticSource::Layout,
				EWorkbenchRuntimeDiagnosticCode::LayoutPersistFailed,
				"layout memento did not reach a durable terminal success",
			});
			return;
		}
		SetDiagnostic("layout.persist", WorkbenchRuntimeDiagnostic {
			EWorkbenchRuntimeDiagnosticSource::Layout,
			EWorkbenchRuntimeDiagnosticCode::LayoutPersistFailed,
			"layout memento save returned an unknown terminal state",
		});
	}, [this] {
		SetDiagnostic("layout.persist", WorkbenchRuntimeDiagnostic {
			EWorkbenchRuntimeDiagnosticSource::Layout,
			EWorkbenchRuntimeDiagnosticCode::LayoutPersistFailed,
			"layout memento save raised an unexpected failure",
		});
	});
}

bool CWorkbenchRuntime::ApplyBootstrapWorkspace()
{
	const auto& desired = m_bootstrap.Workspace();
	switch (desired.Kind()) {
	case EWorkspaceKind::Empty:
		break;
	case EWorkspaceKind::Folder:
		if (desired.Folders().size() != 1) return false;
		if (!IsWorkspaceMutationSuccess(m_workspaceContext.SetFolder({
			.operation = { .operationId = "bootstrap.folder", .expectedRevision = 0 },
			.folderUri = desired.Folders().front().uri,
			.displayName = desired.Folders().front().displayName,
		}).outcome)) return false;
		break;
	case EWorkspaceKind::Workspace:
		if (!IsWorkspaceMutationSuccess(m_workspaceContext.SetWorkspace({
			.operation = { .operationId = "bootstrap.workspace", .expectedRevision = 0 },
			.workspaceConfigUri = desired.WorkspaceConfigUri(),
			.folders = desired.Folders(),
		}).outcome)) return false;
		break;
	default:
		return false;
	}
	const auto actual = m_workspaceContext.Snapshot();
	return actual.Kind() == desired.Kind() && actual.IdentityKey() == desired.IdentityKey();
}

void CWorkbenchRuntime::ReloadProfileSettings()
{
	if (IsStopRequested()) return;
	const ConfigurationTarget target{ m_bootstrap.UserDataProfile().SelectedProfileId() };
	const ConfigurationSource source {
		EConfigurationScope::Profile,
		target,
		"profile.settings",
		0,
	};
	const auto result = m_fileSources->Reload(
		kProfileDocumentKey, source, m_bootstrap.UserDataProfile().Resources().Settings());
	if (IsStopRequested()) return;
	RecordFileSourceResult("profile.settings", EWorkbenchRuntimeDiagnosticSource::ProfileSettings, result);
}

void CWorkbenchRuntime::StartFileWatching()
{
	if (IsStopRequested() || !m_fileWatches) return;
	const auto request = SettingsWatchRequest(
		m_bootstrap.UserDataProfile().Resources().Settings(), m_workspaceContext.Snapshot());
	const auto started = m_fileWatches->Start(request, [this](config::EConfigurationFileWatchChange change) {
		OnConfigurationFileWatchChange(change);
	});
	if (!started.Succeeded()) {
		SetDiagnostic("settings.watch", WorkbenchRuntimeDiagnostic {
			EWorkbenchRuntimeDiagnosticSource::WorkspaceSettings,
			EWorkbenchRuntimeDiagnosticCode::InternalFailure,
			"external settings watch did not reach a started terminal state",
		});
	}
}

void CWorkbenchRuntime::RefreshFileWatching()
{
	if (IsStopRequested() || !m_fileWatches) return;
	const auto request = SettingsWatchRequest(
		m_bootstrap.UserDataProfile().Resources().Settings(), m_workspaceContext.Snapshot());
	const auto updated = m_fileWatches->Update(request);
	if (!updated.Succeeded()) {
		SetDiagnostic("settings.watch", WorkbenchRuntimeDiagnostic {
			EWorkbenchRuntimeDiagnosticSource::WorkspaceSettings,
			EWorkbenchRuntimeDiagnosticCode::InternalFailure,
			"external settings watch topology did not reach an updated terminal state",
		});
	}
}

void CWorkbenchRuntime::OnConfigurationFileWatchChange(config::EConfigurationFileWatchChange change) noexcept
{
	// Advisory refresh failures leave subsequent watch events eligible to retry.
	(void)CompleteOrDiagnose([&] {
		{
			const auto lock = m_listenerGate->LockState();
			if (IsStopRequested()
				|| (m_state != EWorkbenchRuntimeState::Ready && m_state != EWorkbenchRuntimeState::ReadyWithDiagnostics)) return;
		}
		// #397: the controller lost every watch because its workers could not
		// start, and retries under its rebuild backoff. Its next FullRescan means
		// the topology is watched again.
		if (change == config::EConfigurationFileWatchChange::WatchUnavailable) {
			SetDiagnostic("settings.watch.workers", WorkbenchRuntimeDiagnostic {
				EWorkbenchRuntimeDiagnosticSource::WorkspaceSettings,
				EWorkbenchRuntimeDiagnosticCode::InternalFailure,
				"external settings watch workers could not start; external edits are not detected until a retry succeeds",
			});
			return;
		}
		if (change == config::EConfigurationFileWatchChange::FullRescan) SetDiagnostic("settings.watch.workers", std::nullopt);
		if (change == config::EConfigurationFileWatchChange::ProfileSettings
			|| change == config::EConfigurationFileWatchChange::FullRescan) {
			ReloadProfileSettings();
		}
		if (change == config::EConfigurationFileWatchChange::WorkspaceFolderSettings
			|| change == config::EConfigurationFileWatchChange::WorkspaceConfiguration
			|| change == config::EConfigurationFileWatchChange::FullRescan) {
			ReloadWorkspaceSettings(m_workspaceContext.Snapshot());
			RefreshFileWatching();
		}
	}, [this] {
		SetDiagnostic("settings.watch", WorkbenchRuntimeDiagnostic {
			EWorkbenchRuntimeDiagnosticSource::WorkspaceSettings,
			EWorkbenchRuntimeDiagnosticCode::InternalFailure,
			"external settings refresh failed unexpectedly",
		});
	});
}

void CWorkbenchRuntime::ReloadWorkspaceSettings(const config::WorkspaceContextSnapshot& snapshot)
{
	if (IsStopRequested()) return;
	{
		std::lock_guard sourceLock(m_sourceMutex);
		if (m_loadedWorkspaceRevision && snapshot.Revision() < *m_loadedWorkspaceRevision) return;
		if (m_pendingWorkspaceSnapshot && snapshot.Revision() < m_pendingWorkspaceSnapshot->Revision()) return;
		m_pendingWorkspaceSnapshot = snapshot;
		if (m_workspaceReloadActive) return;
		m_workspaceReloadActive = true;
	}

	WorkspaceReloadClaim claim(m_sourceMutex, m_workspaceReloadActive);
	for (;;) {
		if (IsStopRequested() || HasTerminalState()) {
			std::lock_guard sourceLock(m_sourceMutex);
			m_pendingWorkspaceSnapshot.reset();
			claim.ReleaseLocked();
			return;
		}
		config::WorkspaceContextSnapshot pending;
		{
			std::lock_guard sourceLock(m_sourceMutex);
			if (!m_pendingWorkspaceSnapshot) {
				claim.ReleaseLocked();
				return;
			}
			pending = std::move(*m_pendingWorkspaceSnapshot);
			m_pendingWorkspaceSnapshot.reset();
		}
		ReloadWorkspaceSettingsNow(pending);
		if (IsStopRequested() || HasTerminalState()) continue;
		{
			std::lock_guard sourceLock(m_sourceMutex);
			// A successful .code-workspace parse can itself advance the semantic
			// context from the bootstrap's zero-folder snapshot. Keep the returned
			// context revision, so that transition is finalized once rather than
			// recursively reloading the same document after subscription.
			m_loadedWorkspaceRevision = m_workspaceContext.Snapshot().Revision();
		}
	}
}

void CWorkbenchRuntime::ReloadWorkspaceSettingsNow(const config::WorkspaceContextSnapshot& snapshot,
	const std::string* exactWorkspaceDocument)
{
	if (IsStopRequested()) return;
	class DesiredDocument final {
	public:
		DesiredDocument(std::wstring identity, std::string key, ConfigurationSource source, Uri resource)
			: m_identity(std::move(identity)), m_key(std::move(key)),
			m_source(std::move(source)), m_resource(std::move(resource)) {}
		[[nodiscard]] const std::wstring& Identity() const noexcept { return m_identity; }
		[[nodiscard]] const std::string& Key() const noexcept { return m_key; }
		[[nodiscard]] const ConfigurationSource& Source() const noexcept { return m_source; }
		[[nodiscard]] const Uri& Resource() const noexcept { return m_resource; }
	private:
		std::wstring m_identity;
		std::string m_key;
		ConfigurationSource m_source;
		Uri m_resource;
	};
	std::set<std::wstring, std::less<>> desiredIdentities;
	std::set<std::string, std::less<>> desiredDiagnosticKeys;
	std::vector<DesiredDocument> desiredDocuments;
	config::WorkspaceContextSnapshot effectiveSnapshot = snapshot;
	bool resourceIdentityFailed = false;

	if (snapshot.Kind() == EWorkspaceKind::Workspace) {
		const bool workspaceFolderOwnerChanged = m_workspaceFolderOwnerIdentity
			&& *m_workspaceFolderOwnerIdentity != snapshot.IdentityKey();
		if (workspaceFolderOwnerChanged) {
			// Clean the old sources before reading the replacement document. If the
			// replacement cannot be read or parsed, it must not leave old workspace
			// folder settings or controller revisions applied to the new context.
			ClearWorkspaceFolderSettings();
			if (IsStopRequested()) return;
			m_workspaceFolderOwnerIdentity = snapshot.IdentityKey();
		}
		const auto restoreAcceptedWorkspaceModel = [this](const config::WorkspaceContextSnapshot& current) {
			const auto accepted = WorkspaceConfiguration();
			if (!current.WorkspaceConfigUri() || !accepted.resource || !accepted.document
				|| !UriIdentityService::IsEqual(*current.WorkspaceConfigUri(), *accepted.resource)
				|| HasSameFolders(current, accepted.document->folders)) return;
			auto operationId = NextWorkspaceOperationId();
			if (!operationId) {
				RecordWorkspaceDocumentDiagnostic("workspace.context", EWorkbenchRuntimeDiagnosticCode::WorkspaceTransitionFailed,
					"workspace context operation identifier space is exhausted");
				return;
			}
			std::vector<config::WorkspaceFolderDescriptor> folders;
			folders.reserve(accepted.document->folders.size());
			for (const auto& folder : accepted.document->folders) folders.push_back({ folder.uri, folder.displayName });
			const auto restored = m_workspaceContext.SetWorkspace({
				.operation = { .operationId = std::move(*operationId), .expectedRevision = current.Revision() },
				.workspaceConfigUri = current.WorkspaceConfigUri(),
				.folders = std::move(folders),
			});
			if (!IsWorkspaceMutationSuccess(restored.outcome)) {
				RecordWorkspaceDocumentDiagnostic("workspace.context", EWorkbenchRuntimeDiagnosticCode::WorkspaceTransitionFailed,
					"last accepted workspace folders could not be restored");
			}
		};
		if (!snapshot.WorkspaceConfigUri()) {
			RecordWorkspaceDocumentDiagnostic("workspace.configuration", EWorkbenchRuntimeDiagnosticCode::ReadFailed,
				"workspace configuration resource is unavailable");
			return;
		}
		// A different workspace identity must never retain the prior workspace
		// source while the replacement resource is unavailable or malformed. A
		// failed reload of the same resource, however, keeps its accepted model.
		if (m_workspaceSettingsActive && m_workspaceSettingsResource
			&& !UriIdentityService::IsEqual(*m_workspaceSettingsResource, *snapshot.WorkspaceConfigUri())) {
			ClearWorkspaceSettings();
			if (IsStopRequested() || m_workspaceSettingsActive) return;
			SetWorkspaceConfigurationSnapshot(std::nullopt, nullptr, {});
		}
		std::string utf8;
		if (exactWorkspaceDocument != nullptr) {
			utf8 = *exactWorkspaceDocument;
		} else {
			const auto read = m_fileService->Read(*snapshot.WorkspaceConfigUri(),
				{ .maximumBytes = config::CJsoncConfigurationSource::kMaximumInputBytes });
			if (!read.Succeeded() || !read.Value()) {
				if (IsStopRequested()) return;
				restoreAcceptedWorkspaceModel(snapshot);
				RecordWorkspaceDocumentDiagnostic("workspace.configuration", EWorkbenchRuntimeDiagnosticCode::ReadFailed,
					"workspace configuration document could not be read");
				return;
			}
			utf8.assign(read.Value()->begin(), read.Value()->end());
		}
		auto parsed = workspace::CWorkspaceConfigurationDocumentParser::Parse(utf8, *snapshot.WorkspaceConfigUri());
		if (IsStopRequested()) return;
		if (!parsed.Succeeded()) {
			restoreAcceptedWorkspaceModel(snapshot);
			RecordWorkspaceDocumentDiagnostic("workspace.configuration", EWorkbenchRuntimeDiagnosticCode::ParseFailed,
				"workspace configuration document could not be parsed");
			return;
		}
		for (const auto& diagnostic : parsed.diagnostics) {
			if (diagnostic.code == workspace::EWorkspaceConfigurationDiagnosticCode::DuplicateFolderUri) {
				RecordWorkspaceDocumentDiagnostic("workspace.folder.duplicate", EWorkbenchRuntimeDiagnosticCode::WorkspaceFolderDuplicate,
					diagnostic.message);
			}
		}
		if (std::none_of(parsed.diagnostics.begin(), parsed.diagnostics.end(), [](const auto& diagnostic) {
			return diagnostic.code == workspace::EWorkspaceConfigurationDiagnosticCode::DuplicateFolderUri;
		})) {
			SetDiagnostic("workspace.folder.duplicate", std::nullopt);
		}
		if (!HasSameFolders(snapshot, parsed.document->folders)) {
			auto operationId = NextWorkspaceOperationId();
			if (!operationId) {
				RecordWorkspaceDocumentDiagnostic("workspace.context", EWorkbenchRuntimeDiagnosticCode::WorkspaceTransitionFailed,
					"workspace context operation identifier space is exhausted");
				return;
			}
			std::vector<config::WorkspaceFolderDescriptor> folders;
			folders.reserve(parsed.document->folders.size());
			for (const auto& folder : parsed.document->folders) folders.push_back({ folder.uri, folder.displayName });
			const auto updated = m_workspaceContext.SetWorkspace({
				.operation = { .operationId = std::move(*operationId), .expectedRevision = snapshot.Revision() },
				.workspaceConfigUri = snapshot.WorkspaceConfigUri(),
				.folders = std::move(folders),
			});
			if (!IsWorkspaceMutationSuccess(updated.outcome)) {
				RecordWorkspaceDocumentDiagnostic("workspace.context", EWorkbenchRuntimeDiagnosticCode::WorkspaceTransitionFailed,
					"parsed workspace folders could not become the semantic workspace context");
				return;
			}
			if (IsStopRequested()) return;
			effectiveSnapshot = updated.snapshot;
			SetDiagnostic("workspace.context", std::nullopt);
		}
		if (!ApplyWorkspaceSettings(effectiveSnapshot, parsed.document->settings)) {
			restoreAcceptedWorkspaceModel(effectiveSnapshot);
			return;
		}
		if (IsStopRequested()) return;
		std::vector<workspace::WorkspaceFolderResourceSnapshot> folderResources;
		folderResources.reserve(parsed.document->folders.size());
		for (const auto& folder : parsed.document->folders) {
			auto resources = workspace::DescribeWorkspaceFolderResources(folder.uri);
			if (!resources) {
				resourceIdentityFailed = true;
				continue;
			}
			folderResources.emplace_back(folder, std::move(*resources));
		}
		SetWorkspaceConfigurationSnapshot(effectiveSnapshot.WorkspaceConfigUri(), parsed.document, std::move(folderResources));
		SetDiagnostic("workspace.configuration", std::nullopt);
	} else {
		ClearWorkspaceSettings();
		ClearWorkspaceFolderSettings();
		if (IsStopRequested()) return;
		SetWorkspaceConfigurationSnapshot(std::nullopt, nullptr, {});
		m_workspaceFolderOwnerIdentity.reset();
		SetDiagnostic("workspace.configuration", std::nullopt);
		SetDiagnostic("workspace.folder.duplicate", std::nullopt);
	}

	for (const auto& folder : effectiveSnapshot.Folders()) {
		if (IsStopRequested()) return;
		auto resources = workspace::DescribeWorkspaceFolderResources(folder.uri);
		if (!resources) {
			resourceIdentityFailed = true;
			continue;
		}
		const auto settings = std::find_if(resources->begin(), resources->end(), [](const auto& resource) {
			return resource.member == workspace::EWorkspaceFileMember::Settings;
		});
		if (settings == resources->end()) {
			resourceIdentityFailed = true;
			continue;
		}

		auto identity = WorkspaceDocumentIdentity(effectiveSnapshot, folder.uri);
		auto active = m_activeWorkspaceDocuments.find(identity);
		std::optional<std::string> key;
		if (active != m_activeWorkspaceDocuments.end()) {
			key = active->second;
		} else {
			key = NextWorkspaceDocumentKey();
		}
		if (!key) {
			resourceIdentityFailed = true;
			continue;
		}

		const ConfigurationTarget target{ m_bootstrap.UserDataProfile().SelectedProfileId(),
			effectiveSnapshot.Kind() == EWorkspaceKind::Workspace
				? effectiveSnapshot.WorkspaceConfigUri() : std::optional<Uri>(folder.uri), folder.uri };
		ConfigurationSource source {
			EConfigurationScope::Folder,
			target,
			"workspace.folder.settings",
			0,
		};
		desiredIdentities.insert(identity);
		desiredDiagnosticKeys.insert(*key);
		desiredDocuments.emplace_back(
			std::move(identity), std::move(*key), std::move(source), settings->resource);
	}
	if (resourceIdentityFailed) {
		SetDiagnostic("workspace.resource", WorkbenchRuntimeDiagnostic {
			EWorkbenchRuntimeDiagnosticSource::WorkspaceSettings,
			EWorkbenchRuntimeDiagnosticCode::ReadFailed,
			"workspace settings resource identity could not be derived",
		});
	} else {
		SetDiagnostic("workspace.resource", std::nullopt);
	}

	for (auto active = m_activeWorkspaceDocuments.begin(); active != m_activeWorkspaceDocuments.end();) {
		if (IsStopRequested() || HasTerminalState()) return;
		if (desiredIdentities.contains(active->first)) {
			++active;
			continue;
		}
		const auto key = active->second;
		const auto removed = m_fileSources->Remove(key);
		RecordFileSourceResult(key, EWorkbenchRuntimeDiagnosticSource::WorkspaceSettings, removed);
		if (removed.Succeeded()) {
			active = m_activeWorkspaceDocuments.erase(active);
		} else {
			++active;
		}
	}
	for (const auto& desired : desiredDocuments) {
		if (IsStopRequested() || HasTerminalState()) return;
		const bool wasActive = m_activeWorkspaceDocuments.contains(desired.Identity());
		const auto loaded = m_fileSources->Reload(desired.Key(), desired.Source(), desired.Resource());
		RecordFileSourceResult(desired.Key(), EWorkbenchRuntimeDiagnosticSource::WorkspaceSettings, loaded);
		if (IsStopRequested() || HasTerminalState()) return;
		if (!wasActive && loaded.Succeeded()) {
			m_activeWorkspaceDocuments.emplace(desired.Identity(), desired.Key());
		}
	}
	for (const auto& previousKey : m_workspaceDiagnosticKeys) {
		if (!desiredDiagnosticKeys.contains(previousKey)
			&& std::none_of(m_activeWorkspaceDocuments.begin(), m_activeWorkspaceDocuments.end(),
				[&previousKey](const auto& active) { return active.second == previousKey; })) {
			SetDiagnostic(previousKey, std::nullopt);
		}
	}
	m_workspaceDiagnosticKeys = std::move(desiredDiagnosticKeys);
	for (const auto& active : m_activeWorkspaceDocuments) {
		m_workspaceDiagnosticKeys.insert(active.second);
	}
	m_workspaceFolderOwnerIdentity = effectiveSnapshot.IdentityKey();
}

void CWorkbenchRuntime::RecordWorkspaceArtifactSourceResult(
	const workspace::WorkspaceArtifactDocumentSourceResult& result) noexcept
{
	// The document source already owns the typed operation result. This
	// advisory projection cannot take over service shutdown on allocation failure.
	(void)CallbackBoundary::Try([&] {
		const bool documentRejected = std::any_of(result.Documents().begin(), result.Documents().end(), [](const auto& document) {
			return !document.Succeeded();
		});
		if (result.Succeeded() && !documentRejected) {
			// Update only queues the next reload. Keep a prior reload diagnostic
			// until that reload has established a fresh aggregate outcome.
			if (result.status == EWorkspaceArtifactDocumentSourceStatus::Updated) return;
			SetDiagnostic("workspace.artifacts", std::nullopt);
			return;
		}
		SetDiagnostic("workspace.artifacts", WorkbenchRuntimeDiagnostic {
			EWorkbenchRuntimeDiagnosticSource::WorkspaceArtifacts,
			result.status == EWorkspaceArtifactDocumentSourceStatus::ReadFailed
				? EWorkbenchRuntimeDiagnosticCode::ReadFailed
				: (documentRejected ? EWorkbenchRuntimeDiagnosticCode::ParseFailed
					: EWorkbenchRuntimeDiagnosticCode::InternalFailure),
			"workspace artifact source did not reach an accepted terminal state",
		});
	});
}

void CWorkbenchRuntime::StartWorkspaceArtifacts(const config::WorkspaceContextSnapshot& snapshot)
{
	if (IsStopRequested() || !m_workspaceArtifactSources) return;
	if (snapshot.Revision() == std::numeric_limits<std::uint64_t>::max()) {
		SetDiagnostic("workspace.artifacts", WorkbenchRuntimeDiagnostic {
			EWorkbenchRuntimeDiagnosticSource::WorkspaceArtifacts,
			EWorkbenchRuntimeDiagnosticCode::InternalFailure,
			"workspace artifact generation cannot advance from the semantic revision",
		});
		return;
	}
	const auto gate = m_listenerGate;
	const auto started = m_workspaceArtifactSources->Start(ArtifactRequest(snapshot), [gate](const auto& result) {
		// The controller may retire its dispatcher after UI teardown begins. Copy
		// the aggregate result and pass ownership through the runtime listener gate
		// so no raw runtime pointer is retained by a retired worker.
		const auto copied = result;
		CWorkbenchRuntime::DispatchListener(gate, [copied](CWorkbenchRuntime& owner) {
			owner.RecordWorkspaceArtifactSourceResult(copied);
		});
	});
	if (started.Succeeded()) m_workspaceArtifactTopology = snapshot;
	RecordWorkspaceArtifactSourceResult(started);
}

void CWorkbenchRuntime::UpdateWorkspaceArtifacts(const config::WorkspaceContextSnapshot& snapshot)
{
	if (IsStopRequested() || !m_workspaceArtifactSources) return;
	if (!m_workspaceArtifactTopology) {
		StartWorkspaceArtifacts(snapshot);
		return;
	}
	if (HasSameArtifactTopology(*m_workspaceArtifactTopology, snapshot)) {
		m_workspaceArtifactTopology = snapshot;
		return;
	}
	if (snapshot.Revision() == std::numeric_limits<std::uint64_t>::max()) {
		SetDiagnostic("workspace.artifacts", WorkbenchRuntimeDiagnostic {
			EWorkbenchRuntimeDiagnosticSource::WorkspaceArtifacts,
			EWorkbenchRuntimeDiagnosticCode::InternalFailure,
			"workspace artifact generation cannot advance from the semantic revision",
		});
		return;
	}
	const auto updated = m_workspaceArtifactSources->Update(ArtifactRequest(snapshot));
	if (updated.Succeeded()) m_workspaceArtifactTopology = snapshot;
	RecordWorkspaceArtifactSourceResult(updated);
}

void CWorkbenchRuntime::ReconcileTaskCatalogs(const config::WorkspaceContextSnapshot& snapshot) noexcept
{
	if (IsStopRequested()) return;
	// An advisory failure leaves the registry responsible for the last good catalog.
	(void)CompleteOrDiagnose([&] {
		const auto reconciled = m_taskCatalogs.Reconcile(snapshot, *m_workspaceArtifacts);
		if (IsStopRequested()
			|| reconciled.status == tasks::EFolderTaskCatalogRegistryStatus::Stopped) return;

		// A typed catalog rejection is an expected terminal result: the
		// registry retains its last-good folder catalog while the artifact
		// source remains responsible for reporting JSON/schema diagnostics.
		// Promoting that result to a runtime diagnostic would expose
		// notification ordering (and could mask a later aggregate source
		// diagnostic) as workbench state.
		SetDiagnostic("workspace.tasks", std::nullopt);
	}, [this] {
		SetDiagnostic("workspace.tasks", WorkbenchRuntimeDiagnostic {
			EWorkbenchRuntimeDiagnosticSource::WorkspaceArtifacts,
			EWorkbenchRuntimeDiagnosticCode::InternalFailure,
			"folder task catalog reconciliation failed unexpectedly",
		});
	});
}

void CWorkbenchRuntime::OnWorkspaceArtifactsChanged(
	const workspace::WorkspaceArtifactDocumentServiceSnapshot& snapshot) noexcept
{
	if (snapshot.stopped || IsStopRequested()) return;
	// Snapshot construction can fail before the catalog owns the operation.
	// Leave the last catalog intact for the next artifact notification.
	(void)CompleteOrDiagnose([&] {
		ReconcileTaskCatalogs(m_workspaceContext.Snapshot());
	}, [this] {
		SetDiagnostic("workspace.tasks", WorkbenchRuntimeDiagnostic {
			EWorkbenchRuntimeDiagnosticSource::WorkspaceArtifacts,
			EWorkbenchRuntimeDiagnosticCode::InternalFailure,
			"workspace context could not be read for task catalog reconciliation",
		});
	});
}


void CWorkbenchRuntime::OnWorkspaceContextChanged(const config::WorkspaceContextChange& change) noexcept
{
	if (!CompleteOrDiagnose([&] {
		{
			const auto lock = m_listenerGate->LockState();
			if (IsStopRequested()
				|| (m_state != EWorkbenchRuntimeState::Ready && m_state != EWorkbenchRuntimeState::ReadyWithDiagnostics)) return;
		}
		{
			std::lock_guard sourceLock(m_sourceMutex);
			if (m_exactWorkspaceAcceptanceActive) return;
		}
		if (HasSameConfigurationShape(change.previous, change.current)) return;
		ReloadWorkspaceSettings(change.current);
		// The settings reload can reconcile workspace-file folders, so artifacts
		// must follow the fresh semantic snapshot rather than the notification.
		UpdateWorkspaceArtifacts(m_workspaceContext.Snapshot());
		RefreshFileWatching();
	}, [this] {
		SetDiagnostic("workspace.internal", WorkbenchRuntimeDiagnostic {
			EWorkbenchRuntimeDiagnosticSource::WorkspaceContext,
			EWorkbenchRuntimeDiagnosticCode::InternalFailure,
			"workspace configuration refresh failed unexpectedly",
		});
	})) {
		// A workspace transition must be observable even without diagnostic storage.
		const auto lock = m_listenerGate->LockState();
		m_state = EWorkbenchRuntimeState::Failed;
		if (m_revision != std::numeric_limits<std::uint64_t>::max()) ++m_revision;
	}
}

WorkbenchRuntimeResult CWorkbenchRuntime::Start()
{
	std::lock_guard lifecycleLock(m_lifecycleMutex);
	if (m_startActive) return CurrentResult(EWorkbenchRuntimeResultCode::Busy);
	if (IsStopRequested()) {
		const auto snapshot = Snapshot();
		return { snapshot.state == EWorkbenchRuntimeState::Stopped
			? EWorkbenchRuntimeResultCode::Stopped : EWorkbenchRuntimeResultCode::Busy, snapshot };
	}
	m_startActive = true;
	struct StartActivity final {
		bool& active;
		~StartActivity() { active = false; }
	} startActivity { m_startActive };
	std::optional<EWorkbenchRuntimeResultCode> earlyResult;
	{
		const auto lock = m_listenerGate->LockState();
		if (m_state == EWorkbenchRuntimeState::Ready || m_state == EWorkbenchRuntimeState::ReadyWithDiagnostics) {
			earlyResult = EWorkbenchRuntimeResultCode::AlreadyReady;
		}
		else if (m_state == EWorkbenchRuntimeState::Failed) {
			earlyResult = EWorkbenchRuntimeResultCode::Failed;
		}
		else if (m_state == EWorkbenchRuntimeState::Stopped) {
			earlyResult = EWorkbenchRuntimeResultCode::Stopped;
		}
	}
	if (earlyResult) return CurrentResult(*earlyResult);
	auto terminalResult = [this]() -> std::optional<WorkbenchRuntimeResult> {
		const auto snapshot = Snapshot();
		if (IsStopRequested()) {
			return WorkbenchRuntimeResult {
				snapshot.state == EWorkbenchRuntimeState::Stopped
					? EWorkbenchRuntimeResultCode::Stopped : EWorkbenchRuntimeResultCode::Busy,
				snapshot
			};
		}
		if (snapshot.state == EWorkbenchRuntimeState::Stopped) {
			return WorkbenchRuntimeResult { EWorkbenchRuntimeResultCode::Stopped, snapshot };
		}
		if (snapshot.state == EWorkbenchRuntimeState::Failed) {
			return WorkbenchRuntimeResult { EWorkbenchRuntimeResultCode::Failed, snapshot };
		}
		return std::nullopt;
	};

	CStartupTrace::Mark(CStartupTrace::Event::WorkbenchRuntimeStartBegin);
	if (!m_initializationFailure.empty() || !m_fileSources) {
		return FailStart(EWorkbenchRuntimeDiagnosticCode::InternalFailure,
			m_initializationFailure.empty()
				? "configuration filesystem is unavailable"
				: m_initializationFailure);
	}
	// Select and construct the sole Output authority before any startup path
	// can publish Ready or allow a producer to mutate it. An explicit Rust
	// selection is terminal on unavailable/failed initialization; no C++
	// fallback is attempted.
	if (!InitializeOutputProvider()) {
		return FailStart(EWorkbenchRuntimeDiagnosticCode::InternalFailure,
			m_outputProviderInitializationFailure.empty()
			? "Output provider initialization failed"
			: m_outputProviderInitializationFailure);
	}
	// Before any producer can append, so the first Git line reaches its file.
	StartSessionLogs();

	return CallbackBoundary::Invoke([&]() -> WorkbenchRuntimeResult {
		bool extensionManagementReady = false;
		if (m_senpManagement) {
			const auto extensionStart = m_senpManagement->Start();
			extensionManagementReady = extensionStart.Succeeded();
			if (!extensionManagementReady) {
				SetDiagnostic("extensions.start", WorkbenchRuntimeDiagnostic {
					EWorkbenchRuntimeDiagnosticSource::Extensions,
					EWorkbenchRuntimeDiagnosticCode::InternalFailure,
					"SENP extension management did not reach a ready state",
				});
			} else if (!RegisterExtensionWorkbenchContributions(extensionStart.Snapshot())) {
				return FailStart(EWorkbenchRuntimeDiagnosticCode::LayoutReconcileFailed,
					"validated SENP workbench contributions could not be registered atomically");
			}
		}

		CStartupTrace::Mark(CStartupTrace::Event::ExtensionManagementStarted);
		RestoreInitialLayoutMemento();
		RestoreStatusbarVisibilityMemento();
		if (auto terminal = terminalResult()) return std::move(*terminal);

		// Recent history is non-critical and is intentionally fail-closed: a
		// malformed or unavailable control record never blocks a window, never
		// rewrites storage, and remains unavailable to command context until a
		// later successful store operation.
		if (m_recentlyOpenedWorkspaces) (void)m_recentlyOpenedWorkspaces->Load();
		// Saved Projects are also non-critical. A corrupt or unavailable record
		// remains untouched and cannot prevent an editor window from becoming ready.
		if (m_projects) (void)m_projects->Load();

		if (m_senpManagement) {
			if (extensionManagementReady && m_senpRuntime && !m_senpRuntime->Start()) {
				SetDiagnostic("extensions.runtime", WorkbenchRuntimeDiagnostic {
					EWorkbenchRuntimeDiagnosticSource::Extensions,
					EWorkbenchRuntimeDiagnosticCode::InternalFailure,
					"SENP extension runtime did not start",
				});
			}
			if (extensionManagementReady && m_senpLanguage && !m_senpLanguage->Start()) {
				SetDiagnostic("extensions.languages", WorkbenchRuntimeDiagnostic {
					EWorkbenchRuntimeDiagnosticSource::Extensions,
					EWorkbenchRuntimeDiagnosticCode::InternalFailure,
					"SENP declarative language service did not reach a ready state",
				});
			}
		}

		CStartupTrace::Mark(CStartupTrace::Event::ExtensionLanguagesStarted);
		if (!ApplyBootstrapWorkspace()) {
			return FailStart(EWorkbenchRuntimeDiagnosticCode::WorkspaceTransitionFailed,
				"immutable bootstrap workspace did not match the semantic workspace service");
		}
		if (auto terminal = terminalResult()) return std::move(*terminal);

		ReloadProfileSettings();
		if (auto terminal = terminalResult()) return std::move(*terminal);
		const auto initiallyLoadedWorkspace = m_workspaceContext.Snapshot();
		ReloadWorkspaceSettings(initiallyLoadedWorkspace);
		if (auto terminal = terminalResult()) return std::move(*terminal);

		CStartupTrace::Mark(CStartupTrace::Event::WorkbenchRuntimeStartEnd);
		const auto gate = m_listenerGate;
		m_workspaceSubscription = m_workspaceContext.ObserveChanges([gate](const config::WorkspaceContextChange& change) {
			CWorkbenchRuntime::DispatchListener(gate, [&change](CWorkbenchRuntime& owner) {
				owner.OnWorkspaceContextChanged(change);
			});
		});
		if (!m_workspaceSubscription.IsActive()) {
			if (auto terminal = terminalResult()) return std::move(*terminal);
			return FailStart(EWorkbenchRuntimeDiagnosticCode::InternalFailure,
				"workspace context listener registration failed");
		}

		{
			const auto lock = m_listenerGate->LockState();
			if (m_revision == std::numeric_limits<std::uint64_t>::max()) {
				m_state = EWorkbenchRuntimeState::Failed;
			} else {
				m_state = m_diagnostics.empty()
					? EWorkbenchRuntimeState::Ready
					: EWorkbenchRuntimeState::ReadyWithDiagnostics;
				++m_revision;
			}
		}
		if (auto terminal = terminalResult()) {
			m_workspaceSubscription.Reset();
			return std::move(*terminal);
		}

		// A context may have changed between the initial load and subscription.
		// Once Ready is observable, callbacks handle any later revision; this
		// reconciliation closes the earlier gap without guessing from a document.
		const auto currentWorkspace = m_workspaceContext.Snapshot();
		bool workspaceNeedsReconciliation = false;
		{
			std::lock_guard sourceLock(m_sourceMutex);
			workspaceNeedsReconciliation = !m_loadedWorkspaceRevision
				|| *m_loadedWorkspaceRevision != currentWorkspace.Revision();
		}
		if (workspaceNeedsReconciliation) {
			ReloadWorkspaceSettings(currentWorkspace);
		}
		if (auto terminal = terminalResult()) return std::move(*terminal);
		// Reconciliation above is the final semantic workspace topology for this
		// bootstrap. Artifact reads must begin before the existing settings watches.
		const auto artifactWorkspace = m_workspaceContext.Snapshot();
		// Publish a known-empty slot for every explicit folder before filesystem
		// results arrive. Artifact notifications replace each slot atomically.
		ReconcileTaskCatalogs(artifactWorkspace);
		StartWorkspaceArtifacts(artifactWorkspace);
		if (auto terminal = terminalResult()) return std::move(*terminal);
		StartFileWatching();
		if (auto terminal = terminalResult()) return std::move(*terminal);

		const auto snapshot = Snapshot();
		return { snapshot.state == EWorkbenchRuntimeState::Ready
			? EWorkbenchRuntimeResultCode::Ready : EWorkbenchRuntimeResultCode::ReadyWithDiagnostics, snapshot };
	}, [&] {
		// A reentrant shutdown or an already published failure wins over
		// the exception which unwound the remaining startup work.
		if (auto terminal = terminalResult()) return std::move(*terminal);
		return FailStart(EWorkbenchRuntimeDiagnosticCode::InternalFailure,
			"workbench startup failed unexpectedly");
	});
}

WorkbenchRuntimeResult CWorkbenchRuntime::Stop() noexcept
{
	m_stopRequested->store(true, std::memory_order_release);
	if (!CallbackBoundary::Try([this] { m_listenerGate->CloseAdmission(); })) {
		// The stop request is latched. Only a later successful gate closure
		// can authorize the drain and terminal publication.
		return { EWorkbenchRuntimeResultCode::Busy, {} };
	}
	const auto code = CompleteStopAfterListeners()
		? EWorkbenchRuntimeResultCode::Stopped : EWorkbenchRuntimeResultCode::Busy;
	return CallbackBoundary::Invoke([&] { return CurrentResult(code); }, []() noexcept {
		// Snapshot copying can allocate. An external caller may retry Stop
		// without repeating an already completed drain or save.
		return WorkbenchRuntimeResult{ EWorkbenchRuntimeResultCode::Busy, {} };
	});
}

bool CWorkbenchRuntime::CompleteStopAfterListeners() noexcept
{
	if (!IsStopRequested() || IsExecutingListener()
		|| RuntimeCall::Active(m_listenerGate.get(), RuntimeCall::Kind::Finalization)) return false;
	// The lifecycle mutex is recursive. A provider or memento store may call
	// Stop synchronously, but only this outer owner can finish the drain.
	const RuntimeCall finalizer(m_listenerGate.get(), RuntimeCall::Kind::Finalization);
	return CallbackBoundary::Invoke([this] {
		if (m_settingsWriteback) (void)m_settingsWriteback->Stop();
		if (m_fileWatches) (void)m_fileWatches->Stop();
		m_listenerGate->WaitForDrain();
		std::lock_guard lifecycleLock(m_lifecycleMutex);
		{
			const auto lock = m_listenerGate->LockState();
			if (m_state == EWorkbenchRuntimeState::Stopped) return true;
		}
		// Start and topology updates are now excluded by both the listener gate
		// and lifecycle lock. First disconnect Task catalog updates, then quiesce
		// every running Task before stopping catalog and artifact ownership.
		m_workspaceArtifactSubscription.reset();
		const auto taskStop = m_taskExecution.Stop();
		if (taskStop.Status() == tasks::ETaskExecutionOperationStatus::Deferred
			|| !m_taskExecution.Snapshot().stopped) return false;
		(void)m_taskCatalogs.Stop();
		// Transfer the controller's workers before stopping its shared document
		// service. Retired workers retain shared ownership and are fenced against
		// post-stop Apply without making this UI path wait for completion.
		if (m_workspaceArtifactSources) (void)m_workspaceArtifactSources->Stop();
		m_workspaceSubscription.Reset();
		(void)m_workspaceArtifacts->Stop();
		if (!StopOwnedServices()) return false;
		PersistFinalLayoutMemento();
		{
			const auto lock = m_listenerGate->LockState();
			m_state = EWorkbenchRuntimeState::Stopped;
			if (m_revision != std::numeric_limits<std::uint64_t>::max()) ++m_revision;
		}
		m_listenerGate->Detach();
		return true;
	}, []() noexcept {
		// The gate stays closed. No caller publishes Stopped for a partial
		// drain; the next external Stop retains responsibility for retry.
		return false;
	});
}

bool CWorkbenchRuntime::StopOwnedServices() noexcept
{
	// Stop in reverse declaration/composition order. Keep all objects alive
	// until runtime destruction so a previously borrowed pointer observes the
	// service's typed Stopped result rather than becoming dangling mid-stop.
	if (m_senpLanguage) m_senpLanguage->Stop();
	if (m_senpRuntime) m_senpRuntime->Stop();
	if (m_senpManagement) m_senpManagement->Stop();
	bool outputStopped = true;
	if (m_outputProvider) {
		const auto outputStop = m_outputProvider->Stop();
		const bool outputStopAccepted = outputStop.status == output::EOutputOperationStatus::Succeeded
			|| outputStop.status == output::EOutputOperationStatus::Stopped;
		outputStopped = outputStopAccepted && !outputStop.callbackDrainDeferred;
		if (outputStopped && m_outputCandidate) m_outputCandidate->ShutdownAfterOutputServiceStop();
	}
	// The provider accepts no more appends. Quiesce waits for an append the
	// provider already accepted to reach the writer; Stop then writes what is
	// queued and joins.
	if (m_fileBackedOutput) m_fileBackedOutput->Quiesce();
	if (m_outputLogWriter) m_outputLogWriter->Stop();
	// Unsubscribe before the marker service stops; the last file stays.
	if (m_problemsSnapshotFile) m_problemsSnapshotFile->Stop();
	const auto markerStop = m_markers.Stop();
	const auto scmStop = m_scm.Stop();
	return outputStopped && !markerStop.callbackDrainDeferred &&
		(scmStop.status == scm::EScmOperationStatus::Succeeded || scmStop.status == scm::EScmOperationStatus::Stopped);
}

} // namespace workbench
