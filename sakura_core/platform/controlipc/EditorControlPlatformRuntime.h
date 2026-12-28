/*! @file
	@brief Long-lived editor-process composition owner for the control platform client.
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "platform/controlipc/ControlPlatformClient.h"
#include "platform/foundation/NativeWorkerThread.h"
#include <sakura/storage/StorageSnapshotCache.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

namespace platform::controlipc {

//! Transitional states are private to the retry worker; public calls return a terminal result.
enum class EEditorControlPlatformRuntimeState : std::uint8_t {
	Stopped,
	Starting,
	Ready,
	DegradedUnavailable,
	Failed,
	Stopping,
};

enum class EEditorControlPlatformRuntimeResultCode : std::uint8_t {
	Ready,
	AlreadyReady,
	DegradedUnavailable,
	ResnapshotScheduled,
	Stopped,
	InvalidOptions,
	HardFailure,
	//! A retry callback signalled cancellation. The external owner must still join.
	StopRequested,
};

//! The immutable descriptor identity frozen before the client is constructed.
class EditorControlPlatformRuntimeIdentity final {
public:
	EditorControlPlatformRuntimeIdentity(std::string profileId, std::wstring profileHash,
		std::uint64_t minimumGeneration)
		: m_profileId(std::move(profileId)), m_profileHash(std::move(profileHash)),
		  m_minimumGeneration(minimumGeneration) {}

	[[nodiscard]] const std::string& ProfileId() const noexcept { return m_profileId; }
	[[nodiscard]] const std::wstring& ProfileHash() const noexcept { return m_profileHash; }
	[[nodiscard]] std::uint64_t MinimumGeneration() const noexcept { return m_minimumGeneration; }
	friend bool operator==(const EditorControlPlatformRuntimeIdentity&, const EditorControlPlatformRuntimeIdentity&) = default;

private:
	std::string m_profileId;
	std::wstring m_profileHash;
	std::uint64_t m_minimumGeneration;
};

//! Process composition selects the paths and explicitly opts in if a
//! transient startup timeout may be exposed as degraded availability.
class EditorControlPlatformRuntimeOptions final {
public:
	EditorControlPlatformRuntimeOptions(std::filesystem::path profileDirectory,
		ControlPlatformConnectionPolicy clientOptions,
		std::chrono::milliseconds startupBudget = std::chrono::seconds(5), bool allowDegradedUnavailable = false)
		: m_profileDirectory(std::move(profileDirectory)), m_clientOptions(std::move(clientOptions)),
		  m_startupBudget(startupBudget), m_allowDegradedUnavailable(allowDegradedUnavailable) {}

	[[nodiscard]] const std::filesystem::path& ProfileDirectory() const noexcept { return m_profileDirectory; }
	[[nodiscard]] const ControlPlatformConnectionPolicy& Connection() const noexcept { return m_clientOptions; }
	[[nodiscard]] std::chrono::milliseconds StartupBudget() const noexcept { return m_startupBudget; }
	[[nodiscard]] bool AllowsDegradedStartup() const noexcept { return m_allowDegradedUnavailable; }

private:
	std::filesystem::path m_profileDirectory;
	ControlPlatformConnectionPolicy m_clientOptions;
	std::chrono::milliseconds m_startupBudget;
	bool m_allowDegradedUnavailable;
};

//! Tests normally inject a reader plus the client channel factory in clientOptions.
//! Production uses CControlPlatformEndpointDiscoveryReader when this factory is absent.
class EditorControlPlatformRuntimeDependencies final {
public:
	using ReaderFactory = std::function<std::unique_ptr<IControlPlatformEndpointReader>(
		const std::filesystem::path&, const std::wstring&)>;
	EditorControlPlatformRuntimeDependencies() = default;
	explicit EditorControlPlatformRuntimeDependencies(ReaderFactory factory) noexcept :
		m_readerFactory(std::move(factory)) {}
	[[nodiscard]] std::unique_ptr<IControlPlatformEndpointReader> CreateReader(
		const std::filesystem::path& profile, const std::wstring& profileHash) const;

private:
	ReaderFactory m_readerFactory;
};

class EditorControlPlatformRuntimeResult final {
public:
	EditorControlPlatformRuntimeResult() : EditorControlPlatformRuntimeResult(EEditorControlPlatformRuntimeResultCode::HardFailure) {}
	explicit EditorControlPlatformRuntimeResult(EEditorControlPlatformRuntimeResultCode code)
		: EditorControlPlatformRuntimeResult(code, EEditorControlPlatformRuntimeState::Stopped) {}
	EditorControlPlatformRuntimeResult(EEditorControlPlatformRuntimeResultCode code,
		EEditorControlPlatformRuntimeState state,
		std::optional<EditorControlPlatformRuntimeIdentity> identity = {},
		std::optional<ControlPlatformClientResult> clientResult = {}, std::wstring diagnostic = {})
		: m_code(code), m_state(state), m_identity(std::move(identity)), m_clientResult(std::move(clientResult)),
		  m_diagnostic(std::move(diagnostic)) {}

	[[nodiscard]] EEditorControlPlatformRuntimeResultCode Code() const noexcept { return m_code; }
	[[nodiscard]] EEditorControlPlatformRuntimeState State() const noexcept { return m_state; }
	[[nodiscard]] const std::optional<EditorControlPlatformRuntimeIdentity>& Identity() const noexcept { return m_identity; }
	[[nodiscard]] const std::optional<ControlPlatformClientResult>& ClientResult() const noexcept { return m_clientResult; }
	[[nodiscard]] const std::wstring& Diagnostic() const noexcept { return m_diagnostic; }

	[[nodiscard]] bool IsReady() const noexcept
	{
		return m_code == EEditorControlPlatformRuntimeResultCode::Ready ||
			m_code == EEditorControlPlatformRuntimeResultCode::AlreadyReady;
	}

private:
	EEditorControlPlatformRuntimeResultCode m_code;
	EEditorControlPlatformRuntimeState m_state;
	std::optional<EditorControlPlatformRuntimeIdentity> m_identity;
	std::optional<ControlPlatformClientResult> m_clientResult;
	std::wstring m_diagnostic;
};

//! Editor-facing terminal outcome for one control-owned storage mutation.
enum class EEditorControlStorageApplyCode : std::uint8_t {
	Succeeded,
	NotApplicable,
	ConflictResnapshotScheduled,
	RetryWithSameOperationId,
	ResnapshotScheduled,
	NotReady,
	OperationInFlight,
	Stopped,
	Failed,
};

class EditorControlStorageApplyResult final {
public:
	EditorControlStorageApplyResult() : EditorControlStorageApplyResult(EEditorControlStorageApplyCode::Failed) {}
	explicit EditorControlStorageApplyResult(EEditorControlStorageApplyCode code)
		: EditorControlStorageApplyResult(code, {}) {}
	EditorControlStorageApplyResult(EEditorControlStorageApplyCode code,
		std::optional<storage::StorageMutationResult> storageResult, std::wstring diagnostic = {})
		: m_code(code), m_storageResult(std::move(storageResult)), m_diagnostic(std::move(diagnostic)) {}

	[[nodiscard]] EEditorControlStorageApplyCode Code() const noexcept { return m_code; }
	[[nodiscard]] const std::optional<storage::StorageMutationResult>& StorageResult() const noexcept { return m_storageResult; }
	[[nodiscard]] const std::wstring& Diagnostic() const noexcept { return m_diagnostic; }

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return m_code == EEditorControlStorageApplyCode::Succeeded || m_code == EEditorControlStorageApplyCode::NotApplicable;
	}

private:
	EEditorControlStorageApplyCode m_code;
	std::optional<storage::StorageMutationResult> m_storageResult;
	std::wstring m_diagnostic;
};

//! Editor-facing terminal outcome for one control-owned profile operation.
//! A scheduled storage-cache resnapshot never replaces the independently
//! decoded profile response.
enum class EEditorControlProfileExecuteCode : std::uint8_t {
	Succeeded,
	ConflictResnapshotScheduled,
	ResnapshotScheduled,
	RetryWithSameOperationId,
	NotReady,
	OperationInFlight,
	Stopped,
	Failed,
};

class EditorControlProfileExecuteResult final {
public:
	EditorControlProfileExecuteResult() : EditorControlProfileExecuteResult(EEditorControlProfileExecuteCode::Failed) {}
	explicit EditorControlProfileExecuteResult(EEditorControlProfileExecuteCode code)
		: EditorControlProfileExecuteResult(code, {}) {}
	EditorControlProfileExecuteResult(EEditorControlProfileExecuteCode code,
		std::optional<ControlProfileRpcResponse> response,
		EControlIpcTerminalStatus terminalStatus = EControlIpcTerminalStatus::InternalError,
		EControlPlatformEndpointDiscoveryDisposition discoveryDisposition = EControlPlatformEndpointDiscoveryDisposition::ResourceOrIoFailure,
		EControlIpcTransportDisconnectReason transportReason = EControlIpcTransportDisconnectReason::None,
		std::wstring diagnostic = {})
		: m_code(code), m_response(std::move(response)), m_terminalStatus(terminalStatus),
		  m_discoveryDisposition(discoveryDisposition), m_transportReason(transportReason),
		  m_diagnostic(std::move(diagnostic)) {}

	[[nodiscard]] EEditorControlProfileExecuteCode Code() const noexcept { return m_code; }
	[[nodiscard]] const std::optional<ControlProfileRpcResponse>& Response() const noexcept { return m_response; }
	[[nodiscard]] EControlIpcTerminalStatus TerminalStatus() const noexcept { return m_terminalStatus; }
	[[nodiscard]] EControlPlatformEndpointDiscoveryDisposition DiscoveryDisposition() const noexcept { return m_discoveryDisposition; }
	[[nodiscard]] EControlIpcTransportDisconnectReason TransportReason() const noexcept { return m_transportReason; }
	[[nodiscard]] const std::wstring& Diagnostic() const noexcept { return m_diagnostic; }

private:
	EEditorControlProfileExecuteCode m_code;
	std::optional<ControlProfileRpcResponse> m_response;
	EControlIpcTerminalStatus m_terminalStatus;
	EControlPlatformEndpointDiscoveryDisposition m_discoveryDisposition;
	EControlIpcTransportDisconnectReason m_transportReason;
	std::wstring m_diagnostic;
};

//! A CAS-safe coordinate copied from the synchronized, control-owned storage cache.
//! `storageRevision` is the global snapshot revision, never an individual entry revision.
class EditorControlStorageCacheCoordinates final {
public:
	EditorControlStorageCacheCoordinates(std::string profileId, std::uint64_t generation,
		std::uint64_t storageRevision)
		: m_profileId(std::move(profileId)), m_generation(generation), m_storageRevision(storageRevision) {}

	[[nodiscard]] const std::string& ProfileId() const noexcept { return m_profileId; }
	[[nodiscard]] std::uint64_t Generation() const noexcept { return m_generation; }
	[[nodiscard]] std::uint64_t StorageRevision() const noexcept { return m_storageRevision; }

	[[nodiscard]] bool IsForProfile(std::string_view profileId) const noexcept
	{
		return !profileId.empty() && m_generation != 0 && m_profileId == profileId;
	}

	//! Move the CAS floor forward after a commit. A replayed receipt for an
	//! earlier revision cannot roll back the writer or rebind its generation.
	void AdvanceAfterCommit(std::uint64_t revision) noexcept
	{
		if (revision > m_storageRevision) m_storageRevision = revision;
	}
	void Observe(const EditorControlStorageApplyResult& result) noexcept
	{
		if (result.Succeeded() && result.StorageResult()) AdvanceAfterCommit(result.StorageResult()->Revision());
	}

	friend bool operator==(const EditorControlStorageCacheCoordinates&, const EditorControlStorageCacheCoordinates&) = default;

private:
	std::string m_profileId;
	std::uint64_t m_generation;
	std::uint64_t m_storageRevision;
};

//! Read-only state of the synchronized cache. Only Ready carries coordinates.
enum class EEditorControlStorageCacheCoordinateCode : std::uint8_t {
	Ready,
	Resynchronizing,
	DegradedUnavailable,
	Failed,
	Stopping,
	Stopped,
};

template<class ObservationCode>
class EditorControlStorageCacheObservation final {
public:
	EditorControlStorageCacheObservation() : EditorControlStorageCacheObservation(ObservationCode::Failed) {}
	explicit EditorControlStorageCacheObservation(ObservationCode code)
		: EditorControlStorageCacheObservation(code, EEditorControlPlatformRuntimeState::Stopped) {}
	EditorControlStorageCacheObservation(ObservationCode code,
		EEditorControlPlatformRuntimeState state,
		std::optional<EditorControlStorageCacheCoordinates> coordinates = {}, std::wstring diagnostic = {})
		: m_code(code), m_state(state), m_coordinates(std::move(coordinates)), m_diagnostic(std::move(diagnostic)) {}

	[[nodiscard]] ObservationCode Code() const noexcept { return m_code; }
	[[nodiscard]] EEditorControlPlatformRuntimeState State() const noexcept { return m_state; }
	[[nodiscard]] bool IsReady() const noexcept { return m_code == ObservationCode::Ready && m_coordinates.has_value(); }
	[[nodiscard]] const auto& Coordinates() const noexcept { return m_coordinates; }
	[[nodiscard]] const std::wstring& Diagnostic() const noexcept { return m_diagnostic; }
	[[nodiscard]] auto TakeCoordinates() && noexcept { return std::exchange(m_coordinates, std::nullopt); }
	[[nodiscard]] std::wstring TakeDiagnostic() && noexcept { return std::move(m_diagnostic); }

private:
	ObservationCode m_code;
	EEditorControlPlatformRuntimeState m_state;
	std::optional<EditorControlStorageCacheCoordinates> m_coordinates;
	std::wstring m_diagnostic;
};

using EditorControlStorageCacheCoordinateResult =
	EditorControlStorageCacheObservation<EEditorControlStorageCacheCoordinateCode>;

//! Terminal result of waiting for work already scheduled by another runtime API.
enum class EEditorControlStorageCacheWaitCode : std::uint8_t {
	Ready,
	TimedOut,
	Cancelled,
	DegradedUnavailable,
	Failed,
	Stopped,
};

using EditorControlStorageCacheWaitResult = EditorControlStorageCacheObservation<EEditorControlStorageCacheWaitCode>;

/*! 
	@brief Editor-side owner of endpoint discovery, a synchronized snapshot cache, one
	client, and exactly one retry worker.

	The first acceptable endpoint descriptor freezes the opaque profile authority ID
	and anti-rollback generation.  The worker is the only caller of EnsureReady().
	Readers see value copies through Find(), never the cache or client itself.
*/
class CEditorControlPlatformRuntime final {
public:
	explicit CEditorControlPlatformRuntime(EditorControlPlatformRuntimeOptions options);
	CEditorControlPlatformRuntime(EditorControlPlatformRuntimeOptions options,
		EditorControlPlatformRuntimeDependencies dependencies);
	~CEditorControlPlatformRuntime();
	CEditorControlPlatformRuntime(const CEditorControlPlatformRuntime&) = delete;
	CEditorControlPlatformRuntime& operator=(const CEditorControlPlatformRuntime&) = delete;

	[[nodiscard]] EditorControlPlatformRuntimeResult Start();
	//! The owner calls Stop outside its callbacks to drain the worker before
	//! destruction. A retry callback may request cancellation but cannot join.
	[[nodiscard]] EditorControlPlatformRuntimeResult Stop();
	//! Raises the resynchronization floor monotonically and wakes the existing worker.
	[[nodiscard]] EditorControlPlatformRuntimeResult RequestResnapshot(std::uint64_t observedGeneration);
	[[nodiscard]] std::optional<EditorControlPlatformRuntimeIdentity> Identity() const;
	[[nodiscard]] std::optional<storage::StorageEntry> Find(const storage::StorageAddress& address) const;
	/*! 
		@brief Returns a CAS-safe coordinate only while the existing cache is Ready.

		This is strictly observational: it never reads an endpoint, creates a
		channel, starts the runtime, schedules a retry, or changes runtime state.
	*/
	[[nodiscard]] EditorControlStorageCacheCoordinateResult StorageCacheCoordinates() const;
	/*! 
		@brief Waits for already-scheduled bootstrap/resynchronization work.

		The wait uses a bounded monotonic deadline and caller cancellation. It
		never starts the runtime or schedules I/O/retry work; callers must invoke
		Start() or RequestResnapshot() separately when that is desired.
	*/
	//! Memento readers have only the timeout and runtime shutdown as stop conditions.
	[[nodiscard]] EditorControlStorageCacheWaitResult WaitForStorageCacheReady(std::chrono::milliseconds timeout) const
	{
		return WaitForStorageCacheReady(timeout, std::stop_token{});
	}
	//! A caller that owns a cancellable operation can also abandon its own wait.
	[[nodiscard]] EditorControlStorageCacheWaitResult WaitForStorageCacheReady(
		std::chrono::milliseconds timeout, std::stop_token cancellation) const;
	//! Ready-only facade for editor consumers such as the workbench Memento.
	//! It never exposes the authoritative storage service or creates a local writer.
	[[nodiscard]] EditorControlStorageApplyResult Apply(const storage::StorageMutationRequest& request);
	//! Ready-only profile façade. It borrows one active client call so Stop()
	//! closes the channel and drains before tearing down the reader/cache owner.
	[[nodiscard]] EditorControlProfileExecuteResult ExecuteProfile(const ControlProfileRpcRequest& request);
	//! Borrows the active client once. Stop and resnapshot fence a late handoff.
	//! Publish requires an empty caller-owned publication. Other operations take no handle.
	[[nodiscard]] std::optional<ProjectLaunchResponse> ExecuteProjectLaunch(
		const ProjectLaunchRequest& request, ProjectLaunchPublication* publication = nullptr);

private:
	[[nodiscard]] bool HasValidOptions(std::wstring& diagnostic) const;
	[[nodiscard]] EditorControlPlatformRuntimeResult ResultLocked(
		EEditorControlPlatformRuntimeResultCode code, std::wstring diagnostic = {}) const;
	[[nodiscard]] EditorControlPlatformRuntimeResult StartupTerminalResultLocked() const;
	[[nodiscard]] EditorControlStorageCacheCoordinateResult StorageCacheCoordinatesLocked() const;
	[[nodiscard]] bool FreezeFirstIdentity();
	void RetryWorker() noexcept;
	//! Forces one same-generation full snapshot after a mutation conflict or cache
	//! gap.  Caller must not hold the activity lock and must already own one active client call.
	[[nodiscard]] static ControlPlatformClientResult ForceResnapshotAfterMutation(CControlPlatformClient& client);
	void DestroyStoppedResourcesLocked() noexcept;

	const EditorControlPlatformRuntimeOptions m_options;
	const EditorControlPlatformRuntimeDependencies m_dependencies;
	class Activity;
	const std::shared_ptr<Activity> m_activity;
	EEditorControlPlatformRuntimeState m_state = EEditorControlPlatformRuntimeState::Stopped;
	std::optional<EditorControlPlatformRuntimeIdentity> m_identity;
	std::optional<std::chrono::steady_clock::time_point> m_startupDeadline;
	std::uint64_t m_requestedResnapshotGeneration = 0;
	//! Changes only when an external resnapshot/stop request must interrupt a
	//! retry wait.  Condition-variable notifications alone are not retry work.
	std::uint64_t m_retryWakeRevision = 0;
	std::uint32_t m_initialDiscoveryAttempts = 0;
	std::optional<ControlPlatformClientResult> m_lastClientResult;
	std::unique_ptr<IControlPlatformEndpointReader> m_endpointReader;
	std::unique_ptr<storage::CStorageSnapshotCache> m_cache;
	std::unique_ptr<CControlPlatformClient> m_client;
	// Join before destroying the reader, cache or client borrowed by RetryWorker.
	foundation::CNativeWorkerThread m_worker;
};

} // namespace platform::controlipc
