/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "platform/controlipc/EditorControlPlatformRuntime.h"
#include "platform/controlipc/ControlPlatformEndpointDiscoveryReader.h"
#include <sakura/foundation/CallbackBoundary.h>
#include <sakura/controlipc/ControlIpcSecurity.h>
#include <sakura/controlipc/ProfileAuthorityIdentity.h>

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <utility>

namespace platform::controlipc {

using foundation::CallbackBoundary;

namespace {

constexpr auto kMaximumStartupBudget = std::chrono::seconds(60);
constexpr auto kMaximumStorageCacheWait = std::chrono::seconds(60);

bool IsResolvedPath(const std::filesystem::path& path)
{
	if (path.empty() || !path.is_absolute()) return false;
	const auto& native = path.native();
	if (native.find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos) return false;
	return std::none_of(path.begin(), path.end(), [](const auto& part) {
		return part == std::filesystem::path(".") || part == std::filesystem::path("..");
	});
}

bool IsHardDiscoveryFailure(EControlPlatformEndpointDiscoveryDisposition disposition) noexcept
{
	switch (disposition) {
	case EControlPlatformEndpointDiscoveryDisposition::InvalidDescriptor:
	case EControlPlatformEndpointDiscoveryDisposition::Closed:
	case EControlPlatformEndpointDiscoveryDisposition::AccessDenied:
	case EControlPlatformEndpointDiscoveryDisposition::SecurityRejected:
	case EControlPlatformEndpointDiscoveryDisposition::UnsupportedOrMalformedAbi:
		return true;
	case EControlPlatformEndpointDiscoveryDisposition::Discovered:
	case EControlPlatformEndpointDiscoveryDisposition::NotPublished:
	case EControlPlatformEndpointDiscoveryDisposition::NotAccepting:
	case EControlPlatformEndpointDiscoveryDisposition::DeadOrStale:
	case EControlPlatformEndpointDiscoveryDisposition::Busy:
	case EControlPlatformEndpointDiscoveryDisposition::ResourceOrIoFailure:
		return false;
	}
	return true;
}

ControlPlatformClientResult ClientCallFailure(std::wstring diagnostic)
{
	return { EControlPlatformClientOutcome::Unavailable, EControlPlatformRetryClass::None,
		EControlIpcTerminalStatus::InternalError, EControlPlatformEndpointDiscoveryDisposition::ResourceOrIoFailure,
		EControlIpcTransportDisconnectReason::None, std::move(diagnostic) };
}

} // namespace

std::unique_ptr<IControlPlatformEndpointReader> EditorControlPlatformRuntimeDependencies::CreateReader(
	const std::filesystem::path& profile, const std::wstring& profileHash) const
{
	if (m_readerFactory) return m_readerFactory(profile, profileHash);
	return std::make_unique<CControlPlatformEndpointDiscoveryReader>(profile, profileHash);
}

// The retry worker and public operations borrow a reader or client under
// this lock. Shutdown can withdraw both once every borrower has returned.
// Cancellation callbacks retain only the wait state, never a runtime pointer.
class CEditorControlPlatformRuntime::Activity final {
	friend class CEditorControlPlatformRuntime;

	// Stop can reenter from discovery, an admitted operation or channel
	// withdrawal. A thread can also be nested in a different runtime.
	class Call final {
	public:
		explicit Call(Activity& activity) noexcept
			: m_activity(activity), m_previous(std::exchange(s_current, this)) {}
		Call(const Call&) = delete;
		Call& operator=(const Call&) = delete;
		~Call()
		{
			if (m_borrowed) {
				std::lock_guard lock(m_activity.mutex);
				EndLocked();
			}
			s_current = m_previous;
		}

		void BeginLocked() noexcept
		{
			++m_activity.borrowers;
			m_borrowed = true;
		}

		void EndLocked() noexcept
		{
			if (!std::exchange(m_borrowed, false)) return;
			--m_activity.borrowers;
			m_activity.condition.notify_all();
		}

		[[nodiscard]] static bool OnThisThread(const Activity& activity) noexcept
		{
			for (const auto* call = s_current; call; call = call->m_previous) {
				if (&call->m_activity == &activity) return true;
			}
			return false;
		}

	private:
		inline static thread_local const Call* s_current = nullptr;
		Activity& m_activity;
		const Call* const m_previous;
		bool m_borrowed = false;
	};

	void WakeCancelledWait() noexcept
	{
		// Serialize with the predicate check and entry into wait_until.
		std::lock_guard lock(mutex);
		condition.notify_all();
	}

	std::mutex mutex;
	std::condition_variable condition;
	std::size_t borrowers = 0;
	bool externalStopInProgress = false;
};

CEditorControlPlatformRuntime::CEditorControlPlatformRuntime(EditorControlPlatformRuntimeOptions options) :
	CEditorControlPlatformRuntime(std::move(options), {})
{
}

CEditorControlPlatformRuntime::CEditorControlPlatformRuntime(EditorControlPlatformRuntimeOptions options,
	EditorControlPlatformRuntimeDependencies dependencies) :
	m_options(std::move(options)),
	m_dependencies(std::move(dependencies)),
	m_activity(std::make_shared<Activity>())
{
}

CEditorControlPlatformRuntime::~CEditorControlPlatformRuntime()
{
	(void)CallbackBoundary::Try([this] { (void)Stop(); });
}

bool CEditorControlPlatformRuntime::HasValidOptions(std::wstring& diagnostic) const
{
	if (!IsResolvedPath(m_options.ProfileDirectory())) diagnostic = L"profileDirectory must be an absolute resolved path";
	else if (m_options.StartupBudget() <= std::chrono::milliseconds::zero() || m_options.StartupBudget() > kMaximumStartupBudget) {
		diagnostic = L"startupBudget is out of range";
	}
	else if (!m_options.Connection().IsValid()) {
		diagnostic = L"control-platform client retry limits are invalid";
	}
	else {
		return true;
	}
	return false;
}

EditorControlPlatformRuntimeResult CEditorControlPlatformRuntime::ResultLocked(
	EEditorControlPlatformRuntimeResultCode code, std::wstring diagnostic) const
{
	const bool hasIdentity = m_state == EEditorControlPlatformRuntimeState::Ready ||
		m_state == EEditorControlPlatformRuntimeState::DegradedUnavailable;
	return { code, m_state, hasIdentity ? m_identity : std::nullopt, m_lastClientResult, std::move(diagnostic) };
}

EditorControlPlatformRuntimeResult CEditorControlPlatformRuntime::StartupTerminalResultLocked() const
{
	switch (m_state) {
	case EEditorControlPlatformRuntimeState::Ready:
		return ResultLocked(EEditorControlPlatformRuntimeResultCode::Ready);
	case EEditorControlPlatformRuntimeState::DegradedUnavailable:
		return ResultLocked(EEditorControlPlatformRuntimeResultCode::DegradedUnavailable);
	case EEditorControlPlatformRuntimeState::Stopped:
		return ResultLocked(EEditorControlPlatformRuntimeResultCode::Stopped);
	case EEditorControlPlatformRuntimeState::Stopping:
		return ResultLocked(EEditorControlPlatformRuntimeResultCode::Stopped);
	case EEditorControlPlatformRuntimeState::Failed:
	case EEditorControlPlatformRuntimeState::Starting:
		return ResultLocked(EEditorControlPlatformRuntimeResultCode::HardFailure,
			m_state == EEditorControlPlatformRuntimeState::Starting ? L"control-platform startup budget expired" :
			L"control-platform startup failed");
	}
	return ResultLocked(EEditorControlPlatformRuntimeResultCode::HardFailure);
}

EditorControlStorageCacheCoordinateResult CEditorControlPlatformRuntime::StorageCacheCoordinatesLocked() const
{
	const auto unavailable = [this](EEditorControlStorageCacheCoordinateCode code, std::wstring diagnostic = {}) {
		return EditorControlStorageCacheCoordinateResult{ code, m_state, std::nullopt, std::move(diagnostic) };
	};

	switch (m_state) {
	case EEditorControlPlatformRuntimeState::Starting:
		return unavailable(EEditorControlStorageCacheCoordinateCode::Resynchronizing);
	case EEditorControlPlatformRuntimeState::DegradedUnavailable:
		return unavailable(EEditorControlStorageCacheCoordinateCode::DegradedUnavailable);
	case EEditorControlPlatformRuntimeState::Failed:
		return unavailable(EEditorControlStorageCacheCoordinateCode::Failed);
	case EEditorControlPlatformRuntimeState::Stopping:
		return unavailable(EEditorControlStorageCacheCoordinateCode::Stopping);
	case EEditorControlPlatformRuntimeState::Stopped:
		return unavailable(EEditorControlStorageCacheCoordinateCode::Stopped);
	case EEditorControlPlatformRuntimeState::Ready:
		break;
	}

	if (!m_identity || !m_client || !m_cache) {
		return unavailable(EEditorControlStorageCacheCoordinateCode::Failed,
			L"ready control-platform runtime has incomplete cache ownership");
	}

	const auto pinnedGeneration = m_client->GetPinnedGeneration();
	if (pinnedGeneration == 0) {
		return unavailable(EEditorControlStorageCacheCoordinateCode::Failed,
			L"ready control-platform runtime has no pinned generation");
	}

	// A concurrent Apply can advance only the global cache revision. Never return
	// a mixed generation/revision pair: retry the copied cache observation once,
	// otherwise let the persistence caller wait for the next stable publication.
	for (int attempt = 0; attempt != 2; ++attempt) {
		const auto cacheGeneration = m_cache->GetGeneration();
		const auto storageRevision = m_cache->GetRevision();
		if (cacheGeneration == pinnedGeneration && m_cache->Matches(cacheGeneration, storageRevision)) {
			return { EEditorControlStorageCacheCoordinateCode::Ready, m_state,
				EditorControlStorageCacheCoordinates{ m_identity->ProfileId(), cacheGeneration, storageRevision }, {} };
		}
	}
	return unavailable(EEditorControlStorageCacheCoordinateCode::Resynchronizing,
		L"control-platform cache changed during coordinate observation");
}

bool CEditorControlPlatformRuntime::FreezeFirstIdentity()
{
	Activity::Call call(*m_activity);
	IControlPlatformEndpointReader* reader = nullptr;
	{
		std::scoped_lock lock(m_activity->mutex);
		if ((m_state != EEditorControlPlatformRuntimeState::Starting &&
			m_state != EEditorControlPlatformRuntimeState::DegradedUnavailable) || !m_endpointReader) return false;
		call.BeginLocked();
		reader = m_endpointReader.get();
	}
	ControlPlatformEndpointDiscoveryResult discovery;
	if (!CallbackBoundary::Try([&] {
		discovery = reader->ReadDetailed({ .minimumGeneration = 0, .requireLiveControlProcess = true });
	})) {
		std::scoped_lock lock(m_activity->mutex);
		call.EndLocked();
		if (m_state == EEditorControlPlatformRuntimeState::Stopping) return false;
		m_state = EEditorControlPlatformRuntimeState::Failed;
		m_lastClientResult = ControlPlatformClientResult{ EControlPlatformClientOutcome::Unavailable,
			EControlPlatformRetryClass::None, EControlIpcTerminalStatus::InternalError,
			EControlPlatformEndpointDiscoveryDisposition::ResourceOrIoFailure,
			EControlIpcTransportDisconnectReason::None, L"endpoint discovery raised an exception" };
		m_activity->condition.notify_all();
		return false;
	}

	if (!discovery.IsDiscovered()) {
		std::scoped_lock lock(m_activity->mutex);
		call.EndLocked();
		if (m_state == EEditorControlPlatformRuntimeState::Stopping) return false;
		m_lastClientResult = ControlPlatformClientResult{ EControlPlatformClientOutcome::RetryScheduled,
			EControlPlatformRetryClass::ReadOnlyRetry, EControlIpcTerminalStatus::ServerStopping,
			discovery.Disposition(), EControlIpcTransportDisconnectReason::None, discovery.Diagnostic() };
		if (IsHardDiscoveryFailure(discovery.Disposition())) m_state = EEditorControlPlatformRuntimeState::Failed;
		m_activity->condition.notify_all();
		return false;
	}

	return CallbackBoundary::Invoke([&] {
		const auto& endpoint = *discovery.Snapshot();
		const auto profileHash = ComputeCanonicalProfileHash(m_options.ProfileDirectory());
		const auto disposition = CControlPlatformEndpoint::ClassifySnapshot(endpoint, profileHash,
			{ .minimumGeneration = 0, .requireLiveControlProcess = true });
		if (disposition != EControlPlatformEndpointDiscoveryDisposition::Discovered || endpoint.Generation() == 0 ||
			!profiles::IsCanonicalProfileAuthorityId(endpoint.ProfileId())) {
			std::scoped_lock lock(m_activity->mutex);
			call.EndLocked();
			if (m_state == EEditorControlPlatformRuntimeState::Stopping) return false;
			m_state = EEditorControlPlatformRuntimeState::Failed;
			m_lastClientResult = ControlPlatformClientResult{ EControlPlatformClientOutcome::Unavailable,
				EControlPlatformRetryClass::None, EControlIpcTerminalStatus::InvalidRequest, disposition,
				EControlIpcTransportDisconnectReason::None, L"first control endpoint identity was invalid" };
			m_activity->condition.notify_all();
			return false;
		}

		ControlPlatformClientOptions clientOptions{
			endpoint.ProfileId(), profileHash, endpoint.Generation(), m_options.Connection() };
		auto cache = std::make_unique<storage::CStorageSnapshotCache>();
		auto client = std::make_unique<CControlPlatformClient>(std::move(clientOptions), *reader, *cache);
		std::scoped_lock lock(m_activity->mutex);
		if (m_state != EEditorControlPlatformRuntimeState::Starting &&
			m_state != EEditorControlPlatformRuntimeState::DegradedUnavailable) {
			call.EndLocked();
			return false;
		}
		m_identity = EditorControlPlatformRuntimeIdentity{ endpoint.ProfileId(), profileHash, endpoint.Generation() };
		m_requestedResnapshotGeneration = endpoint.Generation();
		m_cache = std::move(cache);
		m_client = std::move(client);
		call.EndLocked();
		return true;
	}, [&] {
		std::scoped_lock lock(m_activity->mutex);
		call.EndLocked();
		if (m_state == EEditorControlPlatformRuntimeState::Stopping) return false;
		m_state = EEditorControlPlatformRuntimeState::Failed;
		m_lastClientResult = ControlPlatformClientResult{ EControlPlatformClientOutcome::Unavailable,
			EControlPlatformRetryClass::None, EControlIpcTerminalStatus::InternalError,
			EControlPlatformEndpointDiscoveryDisposition::ResourceOrIoFailure,
			EControlIpcTransportDisconnectReason::None, L"control-platform client creation failed" };
		m_activity->condition.notify_all();
		return false;
	});
}

EditorControlPlatformRuntimeResult CEditorControlPlatformRuntime::Start()
{
	std::unique_lock lock(m_activity->mutex);
	// The reader factory and the timed wait both release the activity lock.
	// Always observe the current startup state after reacquiring it.
	const auto startupFinishedLocked = [this]() noexcept {
		return m_state != EEditorControlPlatformRuntimeState::Starting;
	};
	if (m_state == EEditorControlPlatformRuntimeState::Ready) return ResultLocked(EEditorControlPlatformRuntimeResultCode::AlreadyReady);
	if (m_state == EEditorControlPlatformRuntimeState::DegradedUnavailable) return ResultLocked(EEditorControlPlatformRuntimeResultCode::DegradedUnavailable);
	if (m_state == EEditorControlPlatformRuntimeState::Failed) return ResultLocked(EEditorControlPlatformRuntimeResultCode::HardFailure);
	if (m_state == EEditorControlPlatformRuntimeState::Stopped) {
		std::wstring diagnostic;
		if (!HasValidOptions(diagnostic)) return ResultLocked(EEditorControlPlatformRuntimeResultCode::InvalidOptions, std::move(diagnostic));
		m_state = EEditorControlPlatformRuntimeState::Starting;
		m_lastClientResult.reset();
		m_startupDeadline = std::chrono::steady_clock::now() + m_options.StartupBudget();
		lock.unlock();

		std::unique_ptr<IControlPlatformEndpointReader> reader;
		const bool created = CallbackBoundary::Try([&] {
			const auto hash = ComputeCanonicalProfileHash(m_options.ProfileDirectory());
			reader = m_dependencies.CreateReader(m_options.ProfileDirectory(), hash);
		});
		lock.lock();
		if (startupFinishedLocked()) return StartupTerminalResultLocked();
		const auto fail = [&](const wchar_t* reason) {
			m_state = EEditorControlPlatformRuntimeState::Failed;
			m_activity->condition.notify_all();
			return ResultLocked(EEditorControlPlatformRuntimeResultCode::HardFailure, reason);
		};
		if (!created) return fail(L"control-platform startup initialization failed");
		if (!reader) return fail(L"control-platform endpoint reader creation failed");

		// The worker first takes the activity lock. Publish the reader before
		// releasing it, and let local ownership unwind a failed launch.
		if (!CallbackBoundary::Try([this] {
			m_worker = foundation::CNativeWorkerThread::Start<CEditorControlPlatformRuntime,
				&CEditorControlPlatformRuntime::RetryWorker>(this);
		})) {
			return fail(L"control-platform startup initialization failed");
		}
		m_endpointReader = std::move(reader);
	}

	const auto deadline = m_startupDeadline.value_or(std::chrono::steady_clock::now());
	if (!m_activity->condition.wait_until(lock, deadline, startupFinishedLocked)) {
		if (m_options.AllowsDegradedStartup()) m_state = EEditorControlPlatformRuntimeState::DegradedUnavailable;
		else m_state = EEditorControlPlatformRuntimeState::Failed;
		m_activity->condition.notify_all();
	}
	return StartupTerminalResultLocked();
}

void CEditorControlPlatformRuntime::RetryWorker() noexcept
{
	// The activity lock protects this predicate. A wake-up or a call into
	// the client can change the result, even within one worker iteration.
	const auto retryFinishedLocked = [this]() noexcept {
		return m_state == EEditorControlPlatformRuntimeState::Stopping ||
			m_state == EEditorControlPlatformRuntimeState::Stopped ||
			m_state == EEditorControlPlatformRuntimeState::Failed;
	};
	for (;;) {
		Activity::Call call(*m_activity);
		CControlPlatformClient* client = nullptr;
		{
			std::unique_lock lock(m_activity->mutex);
			if (retryFinishedLocked()) return;
			if (!m_client) {
				lock.unlock();
				if (FreezeFirstIdentity()) {
					std::scoped_lock resetLock(m_activity->mutex);
					m_initialDiscoveryAttempts = 0;
					continue;
				}
				lock.lock();
				if (retryFinishedLocked()) return;
				if (m_options.Connection().Retry().Exhausted(m_initialDiscoveryAttempts)) {
					m_state = EEditorControlPlatformRuntimeState::Failed;
					m_lastClientResult = { EControlPlatformClientOutcome::Unavailable, EControlPlatformRetryClass::None,
						EControlIpcTerminalStatus::ResourceExhausted,
						EControlPlatformEndpointDiscoveryDisposition::NotPublished,
						EControlIpcTransportDisconnectReason::None, L"control-platform endpoint discovery retry budget exhausted" };
					m_activity->condition.notify_all();
					return;
				}
				const auto retryAt = std::chrono::steady_clock::now() + m_options.Connection().Retry().DelayFor(++m_initialDiscoveryAttempts);
				m_activity->condition.notify_all();
				m_activity->condition.wait_until(lock, retryAt, retryFinishedLocked);
				continue;
			}
			call.BeginLocked();
			client = m_client.get();
		}

		const auto result = CallbackBoundary::Invoke([&] { return client->EnsureReady(); }, [] {
			return ClientCallFailure(L"control-platform retry worker caught an exception");
		});

		std::unique_lock lock(m_activity->mutex);
		call.EndLocked();
		if (retryFinishedLocked()) return;
		m_lastClientResult = result;
		if (result.IsReady()) {
			const auto generation = client->GetPinnedGeneration();
			const auto revision = m_cache->GetRevision();
			if (generation != 0 && m_cache->Matches(generation, revision)) {
				m_requestedResnapshotGeneration = std::max(m_requestedResnapshotGeneration, generation);
				m_state = EEditorControlPlatformRuntimeState::Ready;
				m_activity->condition.notify_all();
				m_activity->condition.wait(lock, [this] {
					return m_state != EEditorControlPlatformRuntimeState::Ready;
				});
				if (retryFinishedLocked()) return;
				continue;
			}
			m_state = EEditorControlPlatformRuntimeState::Failed;
			m_activity->condition.notify_all();
			return;
		}
		if (result.Outcome() == EControlPlatformClientOutcome::Unavailable ||
			IsHardDiscoveryFailure(result.DiscoveryDisposition()) ||
			result.TerminalStatus() == EControlIpcTerminalStatus::InternalError) {
			m_state = EEditorControlPlatformRuntimeState::Failed;
			m_activity->condition.notify_all();
			return;
		}
		if (result.Outcome() == EControlPlatformClientOutcome::Stopped) return;

		const auto nextRetry = client->GetNextRetryTime();
		const auto retryWakeRevision = m_retryWakeRevision;
		const auto retryInterruptedLocked = [this, retryWakeRevision, retryFinishedLocked]() noexcept {
			return retryFinishedLocked() || m_retryWakeRevision != retryWakeRevision;
		};
		m_activity->condition.notify_all();
		if (nextRetry) {
			m_activity->condition.wait_until(lock, *nextRetry, retryInterruptedLocked);
		}
		else {
			m_activity->condition.wait(lock, retryInterruptedLocked);
		}
		if (retryFinishedLocked()) return;
	}
}

EditorControlPlatformRuntimeResult CEditorControlPlatformRuntime::RequestResnapshot(std::uint64_t observedGeneration)
{
	Activity::Call call(*m_activity);
	CControlPlatformClient* client = nullptr;
	{
		std::scoped_lock lock(m_activity->mutex);
		if (m_state == EEditorControlPlatformRuntimeState::Stopped || m_state == EEditorControlPlatformRuntimeState::Stopping) {
			return ResultLocked(EEditorControlPlatformRuntimeResultCode::Stopped);
		}
		if (m_state == EEditorControlPlatformRuntimeState::Failed || !m_client || observedGeneration == 0) {
			return ResultLocked(EEditorControlPlatformRuntimeResultCode::HardFailure,
				L"control-platform client is not available for resynchronization");
		}
		if (observedGeneration <= m_requestedResnapshotGeneration) {
			return ResultLocked(m_state == EEditorControlPlatformRuntimeState::Ready ? EEditorControlPlatformRuntimeResultCode::Ready :
				EEditorControlPlatformRuntimeResultCode::ResnapshotScheduled);
		}
		m_requestedResnapshotGeneration = observedGeneration;
		++m_retryWakeRevision;
		call.BeginLocked();
		client = m_client.get();
	}

	// Cancellation is permitted while the client owns the active call.
	const auto result = CallbackBoundary::Invoke([&] { return client->RequireResnapshot(observedGeneration); }, [] {
		return ClientCallFailure(L"control-platform resnapshot raised an exception");
	});

	std::scoped_lock lock(m_activity->mutex);
	call.EndLocked();
	if (m_state == EEditorControlPlatformRuntimeState::Stopping || m_state == EEditorControlPlatformRuntimeState::Stopped) {
		return ResultLocked(EEditorControlPlatformRuntimeResultCode::Stopped);
	}
	m_lastClientResult = result;
	if (result.Outcome() == EControlPlatformClientOutcome::Unavailable) m_state = EEditorControlPlatformRuntimeState::Failed;
	else if (m_state == EEditorControlPlatformRuntimeState::Ready) {
		m_state = EEditorControlPlatformRuntimeState::Starting;
		m_startupDeadline = std::chrono::steady_clock::now() + m_options.StartupBudget();
	}
	m_activity->condition.notify_all();
	return m_state == EEditorControlPlatformRuntimeState::Failed
		? StartupTerminalResultLocked()
		: ResultLocked(EEditorControlPlatformRuntimeResultCode::ResnapshotScheduled);
}

ControlPlatformClientResult CEditorControlPlatformRuntime::ForceResnapshotAfterMutation(CControlPlatformClient& client)
{
	const auto generation = client.GetPinnedGeneration();
	if (generation == 0) {
		return { EControlPlatformClientOutcome::Unavailable, EControlPlatformRetryClass::None,
			EControlIpcTerminalStatus::GenerationMismatch,
			EControlPlatformEndpointDiscoveryDisposition::ResourceOrIoFailure,
			EControlIpcTransportDisconnectReason::None, L"control-platform mutation has no pinned generation" };
	}
	// Unlike RequestResnapshot(), a storage conflict/cache gap can occur at the
	// same control generation but a newer storage revision.  RequireResnapshot
	// performs the required cache fence and schedules the existing worker.
	return client.RequireResnapshot(generation);
}

void CEditorControlPlatformRuntime::DestroyStoppedResourcesLocked() noexcept
{
	m_client.reset();
	m_endpointReader.reset();
	m_cache.reset();
	m_identity.reset();
	m_lastClientResult.reset();
	m_requestedResnapshotGeneration = 0;
	m_retryWakeRevision = 0;
	m_initialDiscoveryAttempts = 0;
	m_startupDeadline.reset();
}

EditorControlPlatformRuntimeResult CEditorControlPlatformRuntime::Stop()
{
	CControlPlatformClient* client = nullptr;
	foundation::CNativeWorkerThread worker;
	{
		std::unique_lock lock(m_activity->mutex);
		if (m_state == EEditorControlPlatformRuntimeState::Stopped) return ResultLocked(EEditorControlPlatformRuntimeResultCode::Stopped);
		if (m_state != EEditorControlPlatformRuntimeState::Stopping) {
			m_state = EEditorControlPlatformRuntimeState::Stopping;
			++m_retryWakeRevision;
			m_activity->condition.notify_all();
		}
		// A reader/channel callback still owns an active call. Waiting here
		// would block both its own completion and the external owner's Join.
		if (Activity::Call::OnThisThread(*m_activity)) {
			return ResultLocked(EEditorControlPlatformRuntimeResultCode::StopRequested);
		}
		if (m_activity->externalStopInProgress) {
			m_activity->condition.wait(lock, [this] { return !m_activity->externalStopInProgress; });
			return ResultLocked(EEditorControlPlatformRuntimeResultCode::Stopped);
		}
		m_activity->externalStopInProgress = true;
		client = m_client.get();
	}
	// Close callbacks run without the owner mutex. A nested Stop must not
	// wait for the current withdrawal to finish.
	Activity::Call withdrawal(*m_activity);
	if (client) client->Stop();
	{
		std::scoped_lock lock(m_activity->mutex);
		worker = std::move(m_worker);
		m_activity->condition.notify_all();
	}
	bool workerCompleted = true;
	if (worker.Started()) {
		const auto joined = worker.Join();
		workerCompleted = joined.status == SakuraWorkerThreadStatus::Ok &&
			joined.outcome == SakuraWorkerBodyOutcome::Completed;
	}
	{
		std::unique_lock lock(m_activity->mutex);
		m_activity->condition.wait(lock, [this] { return m_activity->borrowers == 0; });
		auto* const reader = m_endpointReader.get();
		lock.unlock();
		if (reader) reader->Close();
		lock.lock();
		DestroyStoppedResourcesLocked();
		m_activity->externalStopInProgress = false;
		m_state = EEditorControlPlatformRuntimeState::Stopped;
		m_activity->condition.notify_all();
		if (!workerCompleted) {
			return ResultLocked(EEditorControlPlatformRuntimeResultCode::HardFailure, L"control-platform retry worker failed during shutdown");
		}
		return ResultLocked(EEditorControlPlatformRuntimeResultCode::Stopped);
	}
}

std::optional<EditorControlPlatformRuntimeIdentity> CEditorControlPlatformRuntime::Identity() const
{
	std::scoped_lock lock(m_activity->mutex);
	return m_state == EEditorControlPlatformRuntimeState::Ready || m_state == EEditorControlPlatformRuntimeState::DegradedUnavailable
		? m_identity : std::nullopt;
}

std::optional<storage::StorageEntry> CEditorControlPlatformRuntime::Find(const storage::StorageAddress& address) const
{
	std::scoped_lock lock(m_activity->mutex);
	if (m_state != EEditorControlPlatformRuntimeState::Ready || !m_cache) return std::nullopt;
	return m_cache->Find(address);
}

EditorControlStorageCacheCoordinateResult CEditorControlPlatformRuntime::StorageCacheCoordinates() const
{
	std::scoped_lock lock(m_activity->mutex);
	return StorageCacheCoordinatesLocked();
}

EditorControlStorageCacheWaitResult CEditorControlPlatformRuntime::WaitForStorageCacheReady(
	std::chrono::milliseconds timeout, std::stop_token cancellation) const
{
	const auto boundedTimeout = std::clamp(timeout, std::chrono::milliseconds::zero(),
		std::chrono::duration_cast<std::chrono::milliseconds>(kMaximumStorageCacheWait));
	const auto deadline = std::chrono::steady_clock::now() + boundedTimeout;
	// A stop request can arrive while the condition variable has no runtime state
	// transition to observe. The callback only wakes this read-only wait; it never
	// requests a resnapshot or touches the transport/client.
	std::stop_callback cancelled(cancellation, [activity = m_activity] { activity->WakeCancelledWait(); });

	std::unique_lock lock(m_activity->mutex);
	for (;;) {
		auto coordinates = StorageCacheCoordinatesLocked();
		switch (coordinates.Code()) {
		case EEditorControlStorageCacheCoordinateCode::Ready:
			return { EEditorControlStorageCacheWaitCode::Ready, coordinates.State(),
				std::move(coordinates).TakeCoordinates(), std::move(coordinates).TakeDiagnostic() };
		case EEditorControlStorageCacheCoordinateCode::DegradedUnavailable:
			return { EEditorControlStorageCacheWaitCode::DegradedUnavailable, coordinates.State(),
				std::nullopt, std::move(coordinates).TakeDiagnostic() };
		case EEditorControlStorageCacheCoordinateCode::Failed:
			return { EEditorControlStorageCacheWaitCode::Failed, coordinates.State(),
				std::nullopt, std::move(coordinates).TakeDiagnostic() };
		case EEditorControlStorageCacheCoordinateCode::Stopping:
		case EEditorControlStorageCacheCoordinateCode::Stopped:
			return { EEditorControlStorageCacheWaitCode::Stopped, coordinates.State(),
				std::nullopt, std::move(coordinates).TakeDiagnostic() };
		case EEditorControlStorageCacheCoordinateCode::Resynchronizing:
			break;
		}

		if (cancellation.stop_requested()) {
			return { EEditorControlStorageCacheWaitCode::Cancelled, m_state, std::nullopt,
				L"control-platform cache readiness wait was cancelled" };
		}
		if (std::chrono::steady_clock::now() >= deadline) {
			return { EEditorControlStorageCacheWaitCode::TimedOut, m_state, std::nullopt,
				L"control-platform cache readiness wait timed out" };
		}
		m_activity->condition.wait_until(lock, deadline, [&] {
			return cancellation.stop_requested() ||
				StorageCacheCoordinatesLocked().Code() != EEditorControlStorageCacheCoordinateCode::Resynchronizing;
		});
	}
}

EditorControlStorageApplyResult CEditorControlPlatformRuntime::Apply(const storage::StorageMutationRequest& request)
{
	Activity::Call call(*m_activity);
	CControlPlatformClient* client = nullptr;
	{
		std::scoped_lock lock(m_activity->mutex);
		if (m_state == EEditorControlPlatformRuntimeState::Stopped || m_state == EEditorControlPlatformRuntimeState::Stopping) {
			return { EEditorControlStorageApplyCode::Stopped, std::nullopt, L"control-platform runtime is stopped" };
		}
		if (m_state != EEditorControlPlatformRuntimeState::Ready || !m_client || !m_cache) {
			return { EEditorControlStorageApplyCode::NotReady, std::nullopt, L"control-platform runtime is not ready" };
		}
		call.BeginLocked();
		client = m_client.get();
	}

	auto mutation = CallbackBoundary::Invoke([&] { return client->Apply(request); }, [] {
		return ControlPlatformMutationResult{ EControlPlatformMutationOutcome::Failed, {}, EControlIpcTerminalStatus::InternalError,
			EControlPlatformEndpointDiscoveryDisposition::ResourceOrIoFailure,
			EControlIpcTransportDisconnectReason::None, L"control-platform storage mutation raised an exception" };
	});

	const bool requiresResnapshot = mutation.Outcome() == EControlPlatformMutationOutcome::Conflict ||
		mutation.Outcome() == EControlPlatformMutationOutcome::ResnapshotRequired;
	std::optional<ControlPlatformClientResult> resnapshot;
	if (requiresResnapshot && mutation.Outcome() != EControlPlatformMutationOutcome::Stopped) {
		resnapshot = CallbackBoundary::Invoke([&] { return ForceResnapshotAfterMutation(*client); }, [] {
			return ClientCallFailure(L"control-platform mutation resnapshot raised an exception");
		});
	}

	std::scoped_lock lock(m_activity->mutex);
	call.EndLocked();
	if (m_state == EEditorControlPlatformRuntimeState::Stopped || m_state == EEditorControlPlatformRuntimeState::Stopping) {
		return { EEditorControlStorageApplyCode::Stopped, std::nullopt, L"control-platform runtime stopped during mutation" };
	}
	if (resnapshot) {
		m_lastClientResult = *resnapshot;
		if (resnapshot->Outcome() == EControlPlatformClientOutcome::Unavailable ||
			resnapshot->Outcome() == EControlPlatformClientOutcome::Stopped) {
			// Stop() owns the Stopping -> Stopped transition. If the client reports
			// Stopped without a concurrent runtime Stop (handled above), publish a
			// terminal failure instead of stranding this owner in Stopping.
			m_state = EEditorControlPlatformRuntimeState::Failed;
			m_activity->condition.notify_all();
			return { resnapshot->Outcome() == EControlPlatformClientOutcome::Stopped
				? EEditorControlStorageApplyCode::Stopped : EEditorControlStorageApplyCode::Failed,
				mutation.Received().Status() == storage::EStorageMutationStatus::Failed ? std::nullopt :
					std::optional<storage::StorageMutationResult>(std::move(mutation).TakeReceipt()),
				resnapshot->Diagnostic() };
		}
		if (m_state == EEditorControlPlatformRuntimeState::Ready) {
			m_state = EEditorControlPlatformRuntimeState::Starting;
			m_startupDeadline = std::chrono::steady_clock::now() + m_options.StartupBudget();
		}
		++m_retryWakeRevision;
		m_activity->condition.notify_all();
		return { mutation.Outcome() == EControlPlatformMutationOutcome::Conflict
			? EEditorControlStorageApplyCode::ConflictResnapshotScheduled : EEditorControlStorageApplyCode::ResnapshotScheduled,
			mutation.Received().Status() == storage::EStorageMutationStatus::Failed ? std::nullopt :
				std::optional<storage::StorageMutationResult>(std::move(mutation).TakeReceipt()), std::move(mutation).TakeDiagnostic() };
	}

	switch (mutation.Outcome()) {
	case EControlPlatformMutationOutcome::Succeeded:
		return { EEditorControlStorageApplyCode::Succeeded, std::move(mutation).TakeReceipt(), std::move(mutation).TakeDiagnostic() };
	case EControlPlatformMutationOutcome::NotApplicable:
		return { EEditorControlStorageApplyCode::NotApplicable, std::move(mutation).TakeReceipt(), std::move(mutation).TakeDiagnostic() };
	case EControlPlatformMutationOutcome::RetryWithSameOperationId:
		return { EEditorControlStorageApplyCode::RetryWithSameOperationId, std::nullopt, std::move(mutation).TakeDiagnostic() };
	case EControlPlatformMutationOutcome::NotReady:
		return { EEditorControlStorageApplyCode::NotReady, std::nullopt, std::move(mutation).TakeDiagnostic() };
	case EControlPlatformMutationOutcome::OperationInFlight:
		return { EEditorControlStorageApplyCode::OperationInFlight, std::nullopt, std::move(mutation).TakeDiagnostic() };
	case EControlPlatformMutationOutcome::Stopped:
		return { EEditorControlStorageApplyCode::Stopped, std::nullopt, std::move(mutation).TakeDiagnostic() };
	case EControlPlatformMutationOutcome::Conflict:
	case EControlPlatformMutationOutcome::ResnapshotRequired:
	case EControlPlatformMutationOutcome::Failed:
		return { EEditorControlStorageApplyCode::Failed, std::nullopt, std::move(mutation).TakeDiagnostic() };
	}
	return { EEditorControlStorageApplyCode::Failed, std::nullopt, L"unknown control-platform mutation outcome" };
}

std::optional<ProjectLaunchResponse> CEditorControlPlatformRuntime::ExecuteProjectLaunch(
	const ProjectLaunchRequest& request, ProjectLaunchPublication* publication)
{
	Activity::Call call(*m_activity);
	CControlPlatformClient* client = nullptr;
	std::uint64_t revision = 0;
	{
		std::scoped_lock lock(m_activity->mutex);
		if (m_state != EEditorControlPlatformRuntimeState::Ready || !m_client || !m_cache || !m_identity) {
			return std::nullopt;
		}
		call.BeginLocked();
		client = m_client.get();
		revision = m_retryWakeRevision;
	}

	// A launch consumes no storage revision and is never queued on the retry
	// worker. A lost Take response cannot safely be requested a second time.
	auto response = CallbackBoundary::Invoke([&] { return client->ExecuteProjectLaunch(request, publication); },
		[] { return std::optional<ProjectLaunchResponse>{}; });
	{
		std::scoped_lock lock(m_activity->mutex);
		if (m_state == EEditorControlPlatformRuntimeState::Ready && revision == m_retryWakeRevision) return response;
	}
	// A reentrant Stop callback can fence the runtime before external Stop
	// drains the client. Drop only this call's newly accepted reservation.
	// Activity::Call keeps the borrow alive across the unlocked Close.
	if (publication && response && response->Status() == EControlIpcTerminalStatus::Succeeded) publication->Release();
	return std::nullopt;
}

EditorControlProfileExecuteResult CEditorControlPlatformRuntime::ExecuteProfile(const ControlProfileRpcRequest& request)
{
	Activity::Call call(*m_activity);
	CControlPlatformClient* client = nullptr;
	{
		std::scoped_lock lock(m_activity->mutex);
		if (m_state == EEditorControlPlatformRuntimeState::Stopped || m_state == EEditorControlPlatformRuntimeState::Stopping) {
			return { EEditorControlProfileExecuteCode::Stopped, std::nullopt, EControlIpcTerminalStatus::Cancelled,
				EControlPlatformEndpointDiscoveryDisposition::Discovered, EControlIpcTransportDisconnectReason::Stopped,
				L"control-platform runtime is stopped" };
		}
		if (m_state != EEditorControlPlatformRuntimeState::Ready || !m_client || !m_cache) {
			return { EEditorControlProfileExecuteCode::NotReady, std::nullopt, EControlIpcTerminalStatus::ServerStopping,
				EControlPlatformEndpointDiscoveryDisposition::ResourceOrIoFailure, EControlIpcTransportDisconnectReason::None,
				L"control-platform runtime is not ready" };
		}
		call.BeginLocked();
		client = m_client.get();
	}

	auto profile = CallbackBoundary::Invoke([&] { return client->ExecuteProfile(request); }, [] {
		return ControlPlatformProfileResult{ EControlPlatformProfileOutcome::Failed, std::nullopt, EControlIpcTerminalStatus::InternalError,
			EControlPlatformEndpointDiscoveryDisposition::ResourceOrIoFailure,
			EControlIpcTransportDisconnectReason::None, L"control-platform profile operation raised an exception" };
	});

	// Profile mutations are control-owned storage mutations too. The profile
	// response remains the operation result; cache resynchronization is a separate
	// lifecycle effect which cannot overwrite its decoded response or operation ID.
	const bool mutation = request.Operation() >= EControlProfileRpcOperation::CreateNamed &&
		request.Operation() <= EControlProfileRpcOperation::Import;
	const bool requiresResnapshot = profile.Outcome() == EControlPlatformProfileOutcome::Conflict ||
		profile.Outcome() == EControlPlatformProfileOutcome::ResnapshotRequired ||
		(mutation && profile.Outcome() == EControlPlatformProfileOutcome::Succeeded && profile.Received() &&
			(profile.Received()->Result().Status() == profiles::ControlUserDataProfileRegistryStatus::Applied ||
				profile.Received()->Result().Status() == profiles::ControlUserDataProfileRegistryStatus::Imported));
	std::optional<ControlPlatformClientResult> resnapshot;
	if (requiresResnapshot && profile.Outcome() != EControlPlatformProfileOutcome::Stopped) {
		resnapshot = CallbackBoundary::Invoke([&] { return ForceResnapshotAfterMutation(*client); }, [] {
			return ClientCallFailure(L"control-platform profile resnapshot raised an exception");
		});
	}

	std::scoped_lock lock(m_activity->mutex);
	call.EndLocked();
	if (m_state == EEditorControlPlatformRuntimeState::Stopped || m_state == EEditorControlPlatformRuntimeState::Stopping) {
		return { EEditorControlProfileExecuteCode::Stopped, std::nullopt, EControlIpcTerminalStatus::Cancelled,
			EControlPlatformEndpointDiscoveryDisposition::Discovered, EControlIpcTransportDisconnectReason::Stopped,
			L"control-platform runtime stopped during profile operation" };
	}
	if (resnapshot) {
		m_lastClientResult = *resnapshot;
		if (resnapshot->Outcome() == EControlPlatformClientOutcome::Unavailable ||
			resnapshot->Outcome() == EControlPlatformClientOutcome::Stopped) {
			m_state = EEditorControlPlatformRuntimeState::Failed;
			m_activity->condition.notify_all();
			return { resnapshot->Outcome() == EControlPlatformClientOutcome::Stopped
				? EEditorControlProfileExecuteCode::Stopped : EEditorControlProfileExecuteCode::Failed,
				std::move(profile).TakeReceipt(), profile.TerminalStatus(), profile.DiscoveryDisposition(),
				profile.TransportReason(), resnapshot->Diagnostic() };
		}
		if (m_state == EEditorControlPlatformRuntimeState::Ready) {
			m_state = EEditorControlPlatformRuntimeState::Starting;
			m_startupDeadline = std::chrono::steady_clock::now() + m_options.StartupBudget();
		}
		++m_retryWakeRevision;
		m_activity->condition.notify_all();
		return { profile.Outcome() == EControlPlatformProfileOutcome::Conflict
			? EEditorControlProfileExecuteCode::ConflictResnapshotScheduled : EEditorControlProfileExecuteCode::ResnapshotScheduled,
			std::move(profile).TakeReceipt(), profile.TerminalStatus(), profile.DiscoveryDisposition(),
			profile.TransportReason(), std::move(profile).TakeDiagnostic() };
	}

	switch (profile.Outcome()) {
	case EControlPlatformProfileOutcome::Succeeded:
		return { EEditorControlProfileExecuteCode::Succeeded, std::move(profile).TakeReceipt(), profile.TerminalStatus(),
			profile.DiscoveryDisposition(), profile.TransportReason(), std::move(profile).TakeDiagnostic() };
	case EControlPlatformProfileOutcome::RetryWithSameOperationId:
		return { EEditorControlProfileExecuteCode::RetryWithSameOperationId, std::nullopt, profile.TerminalStatus(),
			profile.DiscoveryDisposition(), profile.TransportReason(), std::move(profile).TakeDiagnostic() };
	case EControlPlatformProfileOutcome::NotReady:
		return { EEditorControlProfileExecuteCode::NotReady, std::nullopt, profile.TerminalStatus(),
			profile.DiscoveryDisposition(), profile.TransportReason(), std::move(profile).TakeDiagnostic() };
	case EControlPlatformProfileOutcome::OperationInFlight:
		return { EEditorControlProfileExecuteCode::OperationInFlight, std::nullopt, profile.TerminalStatus(),
			profile.DiscoveryDisposition(), profile.TransportReason(), std::move(profile).TakeDiagnostic() };
	case EControlPlatformProfileOutcome::Stopped:
		return { EEditorControlProfileExecuteCode::Stopped, std::nullopt, profile.TerminalStatus(),
			profile.DiscoveryDisposition(), profile.TransportReason(), std::move(profile).TakeDiagnostic() };
	case EControlPlatformProfileOutcome::Conflict:
	case EControlPlatformProfileOutcome::ResnapshotRequired:
	case EControlPlatformProfileOutcome::Failed:
		return { EEditorControlProfileExecuteCode::Failed, std::move(profile).TakeReceipt(), profile.TerminalStatus(),
			profile.DiscoveryDisposition(), profile.TransportReason(), std::move(profile).TakeDiagnostic() };
	}
	return { EEditorControlProfileExecuteCode::Failed, std::nullopt, EControlIpcTerminalStatus::InternalError,
		EControlPlatformEndpointDiscoveryDisposition::ResourceOrIoFailure, EControlIpcTransportDisconnectReason::None,
		L"unknown control-platform profile outcome" };
}

} // namespace platform::controlipc
