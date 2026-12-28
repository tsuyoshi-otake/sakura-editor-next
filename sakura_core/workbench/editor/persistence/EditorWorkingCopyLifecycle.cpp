/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>

#include "workbench/editor/persistence/EditorWorkingCopyLifecycle.h"

#include "workbench/editor/persistence/WorkingCopyPersistenceCodec.h"

#include <algorithm>
#include <limits>
#include <mutex>
#include <random>
#include <utility>
#include <vector>

namespace workbench::editor::persistence {
namespace {

using platform::foundation::CallbackBoundary;

EditorWorkingCopyLifecycleResult Result(EEditorWorkingCopyLifecycleStatus status,
	EEditorWorkingCopyLifecycleReason reason = EEditorWorkingCopyLifecycleReason::None, bool mutated = false) noexcept
{
	return { status, reason, mutated };
}

bool IsSaved(const WorkingCopyPersistenceWriteResult& value) noexcept
{
	return value.status == EWorkingCopyPersistenceWriteStatus::Persisted;
}

bool IsDeleted(const WorkingCopyPersistenceWriteResult& value) noexcept
{
	return value.status == EWorkingCopyPersistenceWriteStatus::Deleted;
}

EditorWorkingCopyLifecycleResult StoreFailure(
	const WorkingCopyPersistenceWriteResult& value, bool mutatedDurableState = false)
{
	return Result(value.status == EWorkingCopyPersistenceWriteStatus::Conflict
		? EEditorWorkingCopyLifecycleStatus::Conflict : EEditorWorkingCopyLifecycleStatus::Failed,
		value.status == EWorkingCopyPersistenceWriteStatus::Conflict
		? EEditorWorkingCopyLifecycleReason::StoreConflict : EEditorWorkingCopyLifecycleReason::StoreFailed,
		mutatedDurableState);
}

std::optional<std::uint64_t> NextGeneration(std::optional<std::uint64_t> current) noexcept
{
	if (current && *current >= kMaximumWorkingCopyPersistenceGeneration) return std::nullopt;
	return current.value_or(0) + 1;
}

class PreparedRecoveryAbortGuard final {
public:
	explicit PreparedRecoveryAbortGuard(IEditorWorkingCopyRecoveryApplier& applier) noexcept
		: m_applier(applier)
	{
	}

	PreparedRecoveryAbortGuard(const PreparedRecoveryAbortGuard&) = delete;
	PreparedRecoveryAbortGuard& operator=(const PreparedRecoveryAbortGuard&) = delete;

	~PreparedRecoveryAbortGuard()
	{
		if (m_prepared && !m_commitCalled) m_applier.AbortPrepared();
	}

	void MarkPrepared() noexcept { m_prepared = true; }
	void MarkCommitCalled() noexcept { m_commitCalled = true; }

private:
	IEditorWorkingCopyRecoveryApplier& m_applier;
	bool m_prepared = false;
	bool m_commitCalled = false;
};

} // namespace

bool EditorWorkingCopyPersistenceSnapshot::IsValid() const noexcept
{
	const bool validEncoding = encoding == EWorkingCopyTextEncoding::Utf8
		|| encoding == EWorkingCopyTextEncoding::Utf8WithBom
		|| encoding == EWorkingCopyTextEncoding::Utf16Le
		|| encoding == EWorkingCopyTextEncoding::Utf16Be
		|| encoding == EWorkingCopyTextEncoding::Windows1252
		|| encoding == EWorkingCopyTextEncoding::Unknown;
	const bool validEol = eol == EWorkingCopyEol::Lf || eol == EWorkingCopyEol::CrLf
		|| eol == EWorkingCopyEol::Cr || eol == EWorkingCopyEol::Unknown;
	return identity.IsValid() && IsValidWorkingCopyPersistenceId(inputId)
		&& inputTypeId == kWorkingCopyTextInputTypeId
		&& contentVersion != 0 && contentVersion <= kMaximumWorkingCopyPersistenceGeneration
		&& validEncoding && validEol
		&& IsValidWorkingCopyPersistenceUtf8(content, true, kMaximumWorkingCopyPersistenceContentBytes);
}

bool EditorWorkingCopyCleanEvent::IsValid() const noexcept
{
	return identity.IsValid() && contentVersion != 0
		&& contentVersion <= kMaximumWorkingCopyPersistenceGeneration;
}

// A reservation spans unlocked store, native and adoption callbacks. Stop
// prevents new work but leaves the current owner responsible for unwinding.
// Only that owner may release the slot, in the same critical section as its
// final publication bookkeeping or as a fallback during stack unwinding.
class EditorWorkingCopyLifecycle::OperationGate final {
public:
	class Reservation final {
	public:
		explicit Reservation(OperationGate& gate) noexcept : m_gate(gate) {}
		Reservation(const Reservation&) = delete;
		Reservation& operator=(const Reservation&) = delete;
		~Reservation()
		{
			if (m_acquired) {
				const auto lock = m_gate.Lock();
				ReleaseLocked();
			}
		}

		void AcquireLocked() noexcept
		{
			m_gate.m_owner = this;
			m_acquired = true;
		}
		void ReleaseLocked() noexcept
		{
			if (m_gate.m_owner == this) m_gate.m_owner = nullptr;
			m_acquired = false;
		}

	private:
		OperationGate& m_gate;
		bool m_acquired = false;
	};

	[[nodiscard]] std::unique_lock<std::mutex> Lock() { return std::unique_lock(m_mutex); }
	[[nodiscard]] bool BusyLocked() const noexcept { return m_owner != nullptr; }
	[[nodiscard]] EEditorWorkingCopyShutdownState ShutdownLocked() const noexcept { return m_shutdown; }
	void Advance(EEditorWorkingCopyShutdownState expected, EEditorWorkingCopyShutdownState next) noexcept
	{
		const auto lock = Lock();
		if (m_shutdown == expected) m_shutdown = next;
	}
	void StopLocked() noexcept { m_shutdown = EEditorWorkingCopyShutdownState::Stopped; }

private:
	std::mutex m_mutex;
	const Reservation* m_owner = nullptr;
	EEditorWorkingCopyShutdownState m_shutdown = EEditorWorkingCopyShutdownState::Running;
};

EditorWorkingCopyLifecycle::EditorWorkingCopyLifecycle(IWorkingCopyBackupStore& backups, IEditorSessionStore& sessions,
	IEditorWorkingCopySnapshotSource& snapshots, IEditorWorkingCopyRecoveryApplier& applier,
	IEditorWorkingCopyRecoveredInputAdopter& adopter, EditorWorkingCopyLifecycleOptions options)
	: m_backups(backups), m_sessions(sessions), m_snapshots(snapshots), m_applier(applier), m_adopter(adopter), m_options(options)
	, m_gate(std::make_unique<OperationGate>())
{
}

EditorWorkingCopyLifecycle::~EditorWorkingCopyLifecycle() = default;

EditorWorkingCopyLifecycleResult EditorWorkingCopyLifecycle::Restore(const EditorWorkingCopyRestoreRequest& request)
{
	if (!request.scope.IsValid()) return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidScope);
	if (request.explicitCommandLine) return Result(EEditorWorkingCopyLifecycleStatus::Suppressed, EEditorWorkingCopyLifecycleReason::ExplicitCommandLine);
	if (request.multipleFiles) return Result(EEditorWorkingCopyLifecycleStatus::Suppressed, EEditorWorkingCopyLifecycleReason::MultipleFiles);
	if (request.debugOrGrep) return Result(EEditorWorkingCopyLifecycleStatus::Suppressed, EEditorWorkingCopyLifecycleReason::DebugOrGrep);
	if (!request.layoutAndGroupReady) return Result(EEditorWorkingCopyLifecycleStatus::Deferred, EEditorWorkingCopyLifecycleReason::LayoutOrGroupNotReady);
	OperationGate::Reservation reservation(*m_gate);
	{
		const auto lock = m_gate->Lock();
		if (m_gate->ShutdownLocked() == EEditorWorkingCopyShutdownState::Stopped) return Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped);
		if (m_gate->ShutdownLocked() != EEditorWorkingCopyShutdownState::Running) {
			return Result(EEditorWorkingCopyLifecycleStatus::Suppressed, EEditorWorkingCopyLifecycleReason::ShutdownInProgress);
		}
		if (m_completionFence == kMaximumWorkingCopyPersistenceGeneration) {
			return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed);
		}
		if (m_gate->BusyLocked()) return Result(EEditorWorkingCopyLifecycleStatus::Deferred, EEditorWorkingCopyLifecycleReason::OperationInFlight);
		reservation.AcquireLocked();
	}

	// Keep admission closed until the prepared native stage has been either
	// committed or aborted. AbortPrepared itself may reenter the lifecycle.
	auto outcome = CallbackBoundary::Invoke([&]() -> EditorWorkingCopyLifecycleResult {
		const auto stopped = [this] { return ShutdownState() == EEditorWorkingCopyShutdownState::Stopped; };
		const auto sessionResult = m_sessions.Load(request.scope);
		if (stopped()) return Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped);
		if (sessionResult.status == EWorkingCopyPersistenceLoadStatus::NotFound) return Result(EEditorWorkingCopyLifecycleStatus::NotApplicable, EEditorWorkingCopyLifecycleReason::SessionNotFound);
		if (!sessionResult.Loaded() || !sessionResult.manifest || !sessionResult.manifest->IsValid()
			|| sessionResult.manifest->scope != request.scope) {
			return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidStoredRecord);
		}
		const auto& session = *sessionResult.manifest;
		if (session.inputs.empty()) return Result(EEditorWorkingCopyLifecycleStatus::NotApplicable);
		if (session.inputs.size() != 1) return Result(EEditorWorkingCopyLifecycleStatus::Unsupported, EEditorWorkingCopyLifecycleReason::TooManyInputs);
		const auto& input = session.inputs.front();
		// V1 records written by this lifecycle always name their active input. A
		// null value is retained only as an explicit migration path for an older,
		// singleton manifest; never infer an active input for a multi-input record.
		const bool legacySingleInput = !session.activeInputId;
		if ((!legacySingleInput && *session.activeInputId != input.inputId)) {
			return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidStoredRecord);
		}
		if (input.inputTypeId != kWorkingCopyTextInputTypeId || !input.backupGeneration) {
			return Result(EEditorWorkingCopyLifecycleStatus::Unsupported, EEditorWorkingCopyLifecycleReason::UnsupportedInput);
		}
		const auto backupResult = m_backups.Load(request.scope, input.workingCopyIdentity);
		if (stopped()) return Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped);
		if (backupResult.status == EWorkingCopyPersistenceLoadStatus::NotFound) return Result(EEditorWorkingCopyLifecycleStatus::NotApplicable, EEditorWorkingCopyLifecycleReason::BackupNotFound);
		if (!backupResult.Loaded() || !backupResult.backup
			|| !IsExactBackup(*backupResult.backup, session, input)) {
			return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidStoredRecord);
		}
		const EditorWorkingCopyRecoveryRequest recovery{ .input = input, .backup = backupResult.backup };
		PreparedRecoveryAbortGuard preparedGuard(m_applier);
		// Construct the result in place. No fallible copy may separate Prepare
		// from handing the stage to the abort guard.
		bool prepareFailed = false;
		const auto prepared = CallbackBoundary::Invoke([&] { return m_applier.Prepare(recovery); }, [&]() noexcept {
			prepareFailed = true;
			return EditorWorkingCopyRecoveryPrepareResult{};
		});
		if (prepareFailed) return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::ApplierFailed);
		if (prepared.status == EEditorWorkingCopyRecoveryStatus::Prepared) preparedGuard.MarkPrepared();
		if (stopped()) return Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped);
		if (prepared.status == EEditorWorkingCopyRecoveryStatus::Cancelled) return Result(EEditorWorkingCopyLifecycleStatus::Cancelled, EEditorWorkingCopyLifecycleReason::ApplierCancelled);
		if (prepared.status == EEditorWorkingCopyRecoveryStatus::Unsupported) return Result(EEditorWorkingCopyLifecycleStatus::Unsupported, EEditorWorkingCopyLifecycleReason::UnsupportedInput);
		if (prepared.status != EEditorWorkingCopyRecoveryStatus::Prepared || !prepared.CoreIdentity() || !prepared.CoreIdentity()->IsValid()) {
			return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::ChecksumOrEncodingInvalid);
		}

		// Allocate every potentially-throwing durable-state value before the native
		// transfer.  The post-Commit publication below uses only no-throw swaps and
		// scalar assignments, so a committed native document always has a terminal
		// lifecycle state.
		std::optional<WorkingCopyPersistenceIdentity> restoredBackupIdentity{ backupResult.backup->identity };
		std::optional<WorkingCopyPersistenceScope> restoredScope{ request.scope };
		std::optional<WorkingCopyPersistenceIdentity> restoredPersistedIdentity{ backupResult.backup->identity };
		std::optional<std::string> restoredInputId{ input.inputId };
		std::optional<std::string> effectiveActiveInputId{
			legacySingleInput ? input.inputId : *session.activeInputId };

		const auto adopted = CallbackBoundary::Invoke([&] {
			return m_adopter.AdoptInactive(input, *prepared.CoreIdentity(), recovery.backup->contentVersion);
		}, []() noexcept { return false; });
		if (!adopted) {
			return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::CoreAdoptionFailed);
		}
		// Once Core has accepted the inactive input, every exit that did not
		// commit owns the same exact compensation, including reentrant Stop.
		const bool cancelled = stopped();
		if (!cancelled) preparedGuard.MarkCommitCalled();
		if (cancelled || m_applier.Commit(recovery) != EEditorWorkingCopyRecoveryCommitStatus::Committed) {
			if (!m_adopter.RollbackInactive(input, *prepared.CoreIdentity(), recovery.backup->contentVersion)) {
				return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::CoreRollbackFailed);
			}
			return cancelled
				? Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped)
				: Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::ApplierFailed);
		}
		{
			const auto lock = m_gate->Lock();
			m_backupGeneration = backupResult.backup->generation;
			m_backupIdentity.swap(restoredBackupIdentity);
			m_sessionGeneration = session.generation;
			m_stateScope.swap(restoredScope);
			m_lastPersistedIdentity.swap(restoredPersistedIdentity);
			m_lastPersistedContentVersion = backupResult.backup->contentVersion;
			++m_completionFence;
		}
		return { EEditorWorkingCopyLifecycleStatus::Succeeded, EEditorWorkingCopyLifecycleReason::None, false,
			std::move(restoredInputId), std::move(effectiveActiveInputId) };
	}, []() noexcept {
		return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed);
	});
	const auto lock = m_gate->Lock();
	reservation.ReleaseLocked();
	// A failed compensation leaves a Core input behind. It must remain
	// observable even when the lifecycle itself has reached Stopped.
	if (m_gate->ShutdownLocked() == EEditorWorkingCopyShutdownState::Stopped
		&& outcome.reason != EEditorWorkingCopyLifecycleReason::CoreRollbackFailed) {
		return Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped);
	}
	return outcome;
}

EditorWorkingCopyLifecycleResult EditorWorkingCopyLifecycle::NotifyChanged(
	const WorkingCopyPersistenceScope& scope, const WorkingCopyPersistenceIdentity& identity,
	std::uint64_t contentVersion, std::uint64_t nowTicks)
{
	if (!scope.IsValid()) return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidScope);
	if (!identity.IsValid()) return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidSnapshot);
	if (contentVersion == 0) return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidSnapshot);
	const auto lock = m_gate->Lock();
	if (m_gate->ShutdownLocked() == EEditorWorkingCopyShutdownState::Stopped) {
		return Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped);
	}
	if (m_gate->ShutdownLocked() != EEditorWorkingCopyShutdownState::Running) {
		return Result(EEditorWorkingCopyLifecycleStatus::Deferred, EEditorWorkingCopyLifecycleReason::ShutdownInProgress);
	}
	if ((m_pendingScope && *m_pendingScope != scope) || (m_pendingIdentity && *m_pendingIdentity != identity)) {
		return Result(EEditorWorkingCopyLifecycleStatus::Conflict, EEditorWorkingCopyLifecycleReason::StaleSnapshot);
	}
	const bool samePersistedWorkingCopy = m_stateScope && *m_stateScope == scope
		&& m_lastPersistedIdentity && *m_lastPersistedIdentity == identity;
	if (samePersistedWorkingCopy && m_lastPersistedContentVersion
		&& contentVersion < *m_lastPersistedContentVersion) {
		return Result(EEditorWorkingCopyLifecycleStatus::Conflict, EEditorWorkingCopyLifecycleReason::StaleSnapshot);
	}
	if (!m_pendingContentVersion && samePersistedWorkingCopy && m_lastPersistedContentVersion
		&& contentVersion == *m_lastPersistedContentVersion) {
		return Result(EEditorWorkingCopyLifecycleStatus::NotApplicable);
	}
	if (m_pendingContentVersion && contentVersion < *m_pendingContentVersion) {
		return Result(EEditorWorkingCopyLifecycleStatus::Conflict, EEditorWorkingCopyLifecycleReason::StaleSnapshot);
	}
	if (!m_pendingContentVersion || (m_pendingFailure && contentVersion > *m_pendingContentVersion)) {
		// Prepare both potentially allocating values before retiring a prior
		// failure or publishing any part of a new edit.
		std::optional<WorkingCopyPersistenceScope> pendingScope{ scope };
		std::optional<WorkingCopyPersistenceIdentity> pendingIdentity{ identity };
		m_pendingFailure.reset();
		m_pendingScope.swap(pendingScope);
		m_pendingIdentity.swap(pendingIdentity);
		m_pendingContentVersion = contentVersion;
		m_firstPendingTick = nowTicks;
		m_lastPendingTick = nowTicks;
	} else if (contentVersion > *m_pendingContentVersion) {
		m_pendingContentVersion = contentVersion;
		m_lastPendingTick = nowTicks;
	}
	// Reentrant notifications during a store call are intentionally coalesced;
	// they must not disappear merely because one older generation is in flight.
	return Result(EEditorWorkingCopyLifecycleStatus::Deferred,
		m_gate->BusyLocked() ? EEditorWorkingCopyLifecycleReason::OperationInFlight : EEditorWorkingCopyLifecycleReason::None);
}

EditorWorkingCopyLifecycleResult EditorWorkingCopyLifecycle::Flush(
	const WorkingCopyPersistenceScope& scope, std::uint64_t nowTicks, bool force)
{
	if (!scope.IsValid()) return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidScope);
	std::uint64_t scheduledVersion = 0;
	WorkingCopyPersistenceIdentity scheduledIdentity;
	OperationGate::Reservation reservation(*m_gate);
	{
		const auto lock = m_gate->Lock();
		if (m_gate->ShutdownLocked() == EEditorWorkingCopyShutdownState::Stopped) {
			return Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped);
		}
		if (!m_pendingScope || !m_pendingIdentity || !m_pendingContentVersion) return Result(EEditorWorkingCopyLifecycleStatus::NotApplicable);
		if (*m_pendingScope != scope) return Result(EEditorWorkingCopyLifecycleStatus::Conflict, EEditorWorkingCopyLifecycleReason::InvalidScope);
		if (m_pendingFailure && !force) return *m_pendingFailure;
		const auto elapsed = [nowTicks](std::uint64_t then) {
			return nowTicks >= then ? nowTicks - then : std::uint64_t{ 0 };
		};
		const bool due = force || elapsed(m_lastPendingTick) >= m_options.debounceTicks
			|| elapsed(m_firstPendingTick) >= m_options.maximumAgeTicks;
		if (!due) return Result(EEditorWorkingCopyLifecycleStatus::Deferred);
		if (m_gate->BusyLocked()) return Result(EEditorWorkingCopyLifecycleStatus::Deferred, EEditorWorkingCopyLifecycleReason::OperationInFlight);
		// An allocation failure before capture belongs to this version. Do
		// not claim the in-flight slot until all scheduling metadata is ready.
		if (!CallbackBoundary::Try([&] { scheduledIdentity = *m_pendingIdentity; })) {
			m_pendingFailure.emplace(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidSnapshot);
			return *m_pendingFailure;
		}
		scheduledVersion = *m_pendingContentVersion;
		reservation.AcquireLocked();
	}

	const auto finish = [this, &scope, &reservation, scheduledVersion](EditorWorkingCopyLifecycleResult result,
		std::optional<std::uint64_t> completedVersion = std::nullopt, bool clearPending = false) {
		const auto lock = m_gate->Lock();
		const bool stopped = m_gate->ShutdownLocked() == EEditorWorkingCopyShutdownState::Stopped;
		reservation.ReleaseLocked();
		if (!stopped && !clearPending && m_pendingContentVersion == scheduledVersion) {
			// An idle replay performs no write, even if this attempt persisted
			// the backup before failing to publish the manifest.
			m_pendingFailure.emplace(result.status, result.reason);
		}
		if (!stopped && clearPending && m_pendingScope && *m_pendingScope == scope
			&& m_pendingContentVersion && *m_pendingContentVersion <= completedVersion.value_or(scheduledVersion)) {
			m_pendingScope.reset();
			m_pendingIdentity.reset();
			m_pendingContentVersion.reset();
			m_pendingFailure.reset();
		}
		return stopped
			? Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped,
				result.mutatedDurableState)
			: result;
	};

	std::optional<EditorWorkingCopySnapshotResult> sample;
	if (!CallbackBoundary::Try([&] { sample.emplace(m_snapshots.Capture()); })) {
		return finish(Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidSnapshot));
	}
	const auto& captured = *sample;
	if (ShutdownState() == EEditorWorkingCopyShutdownState::Stopped) {
		return finish(Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped));
	}
	if (captured.status == EEditorWorkingCopySnapshotStatus::NoInput) {
		return finish(Result(EEditorWorkingCopyLifecycleStatus::Conflict, EEditorWorkingCopyLifecycleReason::StaleSnapshot));
	}
	if (captured.status == EEditorWorkingCopySnapshotStatus::Unsupported) {
		return finish(Result(EEditorWorkingCopyLifecycleStatus::Unsupported, EEditorWorkingCopyLifecycleReason::UnsupportedInput));
	}
	if (captured.status != EEditorWorkingCopySnapshotStatus::Captured || !captured.snapshot
		|| !captured.snapshot->IsValid()) {
		return finish(Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidSnapshot));
	}
	if (captured.snapshot->identity != scheduledIdentity || captured.snapshot->contentVersion < scheduledVersion) {
		return finish(Result(EEditorWorkingCopyLifecycleStatus::Conflict, EEditorWorkingCopyLifecycleReason::StaleSnapshot));
	}
	const auto result = CallbackBoundary::Invoke([&] {
		if (captured.snapshot->dirty) return PersistDirty(scope, *captured.snapshot);
		return PersistClean(scope, { captured.snapshot->identity, captured.snapshot->contentVersion }, false);
	}, []() noexcept {
		return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed);
	});
	return finish(result, captured.snapshot->contentVersion,
		result.status == EEditorWorkingCopyLifecycleStatus::Succeeded);
}

EditorWorkingCopyLifecycleResult EditorWorkingCopyLifecycle::PersistDirty(const WorkingCopyPersistenceScope& scope,
	const EditorWorkingCopyPersistenceSnapshot& snapshot)
{
	std::optional<std::uint64_t> expectedBackup;
	std::optional<std::uint64_t> expectedSession;
	{
		const auto lock = m_gate->Lock();
		if (m_completionFence == kMaximumWorkingCopyPersistenceGeneration) {
			return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed);
		}
		if (m_stateScope && *m_stateScope == scope) {
			if (m_backupIdentity && *m_backupIdentity == snapshot.identity) expectedBackup = m_backupGeneration;
			expectedSession = m_sessionGeneration;
		}
	}
	if (!expectedBackup) {
		const auto loaded = m_backups.Load(scope, snapshot.identity);
		if (loaded.status == EWorkingCopyPersistenceLoadStatus::InvalidStoredRecord) return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidStoredRecord);
		if (loaded.status == EWorkingCopyPersistenceLoadStatus::Loaded) {
			if (!loaded.Loaded() || !loaded.backup->IsValid()
				|| loaded.backup->scope != scope || loaded.backup->identity != snapshot.identity) {
				return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidStoredRecord);
			}
			expectedBackup = loaded.backup->generation;
		} else if (loaded.status != EWorkingCopyPersistenceLoadStatus::NotFound) {
			return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed);
		}
	}
	if (ShutdownState() == EEditorWorkingCopyShutdownState::Stopped) {
		return Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped);
	}
	if (!expectedSession) {
		const auto loaded = m_sessions.Load(scope);
		if (loaded.status == EWorkingCopyPersistenceLoadStatus::InvalidStoredRecord) return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidStoredRecord);
		if (loaded.status == EWorkingCopyPersistenceLoadStatus::Loaded) {
			if (!loaded.Loaded() || !loaded.manifest->IsValid() || loaded.manifest->scope != scope) {
				return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidStoredRecord);
			}
			if (loaded.manifest->inputs.size() > 1) {
				return Result(EEditorWorkingCopyLifecycleStatus::Unsupported, EEditorWorkingCopyLifecycleReason::TooManyInputs);
			}
			expectedSession = loaded.manifest->generation;
		} else if (loaded.status != EWorkingCopyPersistenceLoadStatus::NotFound) {
			return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed);
		}
	}
	if (ShutdownState() == EEditorWorkingCopyShutdownState::Stopped) {
		return Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped);
	}
	const auto backupGeneration = NextGeneration(expectedBackup);
	const auto sessionGeneration = NextGeneration(expectedSession);
	const auto backupOperation = NextOperationId("backup");
	const auto sessionOperation = NextOperationId("session");
	if (!backupGeneration || !sessionGeneration || !backupOperation || !sessionOperation) {
		return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed);
	}
	const WorkingCopyBackup backup{ .scope = scope, .identity = snapshot.identity,
		.generation = *backupGeneration, .contentVersion = snapshot.contentVersion,
		.checksum = CWorkingCopyPersistenceCodec::ComputeContentChecksum(snapshot.content),
		.encoding = snapshot.encoding, .eol = snapshot.eol, .dirty = true, .content = snapshot.content };
	if (backup.checksum.empty()) return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed);
	// Allocate the manifest and publication metadata before the first write.
	// After that point, no failed copy can hide an acknowledged generation.
	EditorSessionManifest session{ .scope = scope, .generation = *sessionGeneration,
		.logicalGroupId = "workbench.editorGroup.primary",
		.activeInputId = snapshot.inputId,
		.inputs = { { snapshot.inputId, snapshot.inputTypeId, snapshot.identity, 1, {}, backup.generation } } };
	std::optional<WorkingCopyPersistenceScope> publishedScope{ scope };
	std::optional<WorkingCopyPersistenceIdentity> backupIdentity{ snapshot.identity };
	std::optional<WorkingCopyPersistenceIdentity> persistedIdentity{ snapshot.identity };
	const auto savedBackup = m_backups.Save(backup, expectedBackup, *backupOperation);
	if (!IsSaved(savedBackup)) return StoreFailure(savedBackup);
	if (savedBackup.generation != backup.generation) {
		return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed, true);
	}
	{
		const auto lock = m_gate->Lock();
		m_stateScope.swap(publishedScope);
		m_backupGeneration = savedBackup.generation;
		m_backupIdentity.swap(backupIdentity);
	}
	if (ShutdownState() == EEditorWorkingCopyShutdownState::Stopped) {
		return Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped, true);
	}
	const auto savedSession = CallbackBoundary::Invoke([&] {
		return m_sessions.Save(session, expectedSession, *sessionOperation);
	}, []() noexcept { return WorkingCopyPersistenceWriteResult{}; });
	if (!IsSaved(savedSession)) return StoreFailure(savedSession, true);
	if (savedSession.generation != session.generation) {
		return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed, true);
	}
	if (ShutdownState() == EEditorWorkingCopyShutdownState::Stopped) {
		return Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped, true);
	}
	const auto lock = m_gate->Lock();
	m_sessionGeneration = savedSession.generation;
	m_lastPersistedIdentity.swap(persistedIdentity);
	m_lastPersistedContentVersion = snapshot.contentVersion;
	++m_completionFence;
	return Result(EEditorWorkingCopyLifecycleStatus::Succeeded, EEditorWorkingCopyLifecycleReason::None, true);
}

std::optional<std::uint64_t> EditorWorkingCopyLifecycle::CaptureCompletionFence(
	const WorkingCopyPersistenceScope& scope) const noexcept
{
	if (!scope.IsValid()) return std::nullopt;
	const auto lock = m_gate->Lock();
	if (m_gate->ShutdownLocked() == EEditorWorkingCopyShutdownState::Stopped
		|| (m_stateScope && *m_stateScope != scope)) {
		return std::nullopt;
	}
	return m_completionFence;
}

EditorWorkingCopyLifecycleResult EditorWorkingCopyLifecycle::OnSavedOrClosed(const WorkingCopyPersistenceScope& scope,
	const EditorWorkingCopyCleanEvent& cleanEvent, std::uint64_t completionFence,
	bool allowIdentityReplacement, const ConfirmWorkingCopyCleanupRetry& confirmRetry)
{
	std::optional<WorkingCopyPersistenceIdentity> pendingSource;
	std::unique_ptr<const CompletedCleanup> completion;
	OperationGate::Reservation reservation(*m_gate);
	if (!scope.IsValid() || !cleanEvent.IsValid() || completionFence == 0
		|| completionFence > kMaximumWorkingCopyPersistenceGeneration) {
		return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidSnapshot);
	}
	{
		const auto lock = m_gate->Lock();
		if (m_gate->ShutdownLocked() == EEditorWorkingCopyShutdownState::Stopped) return Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped);
		const bool exactReplay = m_completedCleanup && m_completedCleanup->fence == completionFence
			&& m_completedCleanup->scope == scope && m_completedCleanup->event.identity == cleanEvent.identity
			&& m_completedCleanup->event.contentVersion == cleanEvent.contentVersion;
		if (exactReplay) return Result(EEditorWorkingCopyLifecycleStatus::Succeeded);
		if (completionFence != m_completionFence) {
			return Result(EEditorWorkingCopyLifecycleStatus::Conflict,
				EEditorWorkingCopyLifecycleReason::StaleSnapshot);
		}
		if (m_completionFence == kMaximumWorkingCopyPersistenceGeneration) {
			return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed);
		}
		if (m_gate->BusyLocked()) return Result(EEditorWorkingCopyLifecycleStatus::Deferred, EEditorWorkingCopyLifecycleReason::OperationInFlight);
		// Prepare the exact replay record before any destructive operation.
		if (!CallbackBoundary::Try([&] {
			if (allowIdentityReplacement) pendingSource = m_pendingIdentity;
			completion = std::make_unique<const CompletedCleanup>(completionFence, scope, cleanEvent);
		})) {
			return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed);
		}
		reservation.AcquireLocked();
	}
	bool unpublished = false;
	const auto result = CallbackBoundary::Invoke([&]() -> EditorWorkingCopyLifecycleResult {
		auto first = PersistClean(scope, cleanEvent, allowIdentityReplacement);
		// Keep ownership over the decision, without holding the mutex over
		// callbacks. A reentrant change may schedule a newer version meanwhile.
		if (!confirmRetry || first.status != EEditorWorkingCopyLifecycleStatus::Failed
			|| first.reason != EEditorWorkingCopyLifecycleReason::StoreFailed) return first;
		unpublished = first.mutatedDurableState;
		const auto stillCurrent = [&] {
			const auto lock = m_gate->Lock();
			return m_gate->ShutdownLocked() == EEditorWorkingCopyShutdownState::Running
				&& m_stateScope == scope && m_completionFence == completionFence
				&& HasPublishedBackupLocked() && CoversPublishedVersionLocked(scope, cleanEvent.contentVersion);
		};
		if (!stillCurrent() || !confirmRetry()) return first;
		// Revalidate both records, including any session already unpublished
		// on the first attempt. Never recapture or save the document.
		const auto retry = stillCurrent() ? PersistClean(scope, cleanEvent, allowIdentityReplacement)
			: Result(EEditorWorkingCopyLifecycleStatus::Conflict, EEditorWorkingCopyLifecycleReason::StaleSnapshot);
		return Result(retry.status, retry.reason, unpublished || retry.mutatedDurableState);
	}, [&]() noexcept {
		// A callback may throw after the first session unpublish was acknowledged.
		return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed, unpublished);
	});
	const auto lock = m_gate->Lock();
	const bool stopped = m_gate->ShutdownLocked() == EEditorWorkingCopyShutdownState::Stopped;
	reservation.ReleaseLocked();
	if (result.status == EEditorWorkingCopyLifecycleStatus::Succeeded) {
		m_completedCleanup.swap(completion);
		++m_completionFence;
	}
	// The document operation has committed even if cleanup was declined or
	// failed. Do not let a queued timer silently make another cleanup attempt.
	// A reentrant edit with a different identity or newer version remains queued.
	if (m_pendingScope == scope && m_pendingContentVersion == cleanEvent.contentVersion
		&& (m_pendingIdentity == cleanEvent.identity || (allowIdentityReplacement && m_pendingIdentity == pendingSource))) {
		m_pendingScope.reset();
		m_pendingIdentity.reset();
		m_pendingContentVersion.reset();
		m_pendingFailure.reset();
	}
	return stopped
		? Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped,
			result.mutatedDurableState)
		: result;
}

bool EditorWorkingCopyLifecycle::HasPublishedBackupLocked() const noexcept
{
	return m_backupGeneration && m_backupIdentity && m_sessionGeneration
		&& m_lastPersistedIdentity && m_lastPersistedContentVersion
		&& *m_backupIdentity == *m_lastPersistedIdentity;
}

bool EditorWorkingCopyLifecycle::CoversPublishedVersionLocked(
	const WorkingCopyPersistenceScope& scope, std::uint64_t version) const noexcept
{
	// A save (or clean undo) may supersede the published text before the next
	// debounce. Only the exact queued successor of that same copy may do so.
	// The durable generation and bytes are still checked against the publication.
	if (m_pendingContentVersion) {
		return m_pendingScope == scope && m_pendingIdentity == m_backupIdentity
			&& *m_pendingContentVersion == version && *m_lastPersistedContentVersion <= version;
	}
	return m_lastPersistedContentVersion == version;
}

EditorWorkingCopyLifecycleResult EditorWorkingCopyLifecycle::PersistClean(const WorkingCopyPersistenceScope& scope,
	const EditorWorkingCopyCleanEvent& event, bool allowIdentityReplacement)
{
	// Freeze the exact generation under the lifecycle lock. The durable
	// reads below may validate this target but cannot retarget the deletion.
	struct BackupDeleteTarget final {
		BackupDeleteTarget(const WorkingCopyPersistenceIdentity& owner, std::uint64_t backupGeneration,
			std::uint64_t publishedVersion)
			: identity(owner), generation(backupGeneration), contentVersion(publishedVersion) {}

		const WorkingCopyPersistenceIdentity identity;
		const std::uint64_t generation;
		const std::uint64_t contentVersion;
	};
	std::optional<BackupDeleteTarget> retiringBackup;
	std::optional<std::uint64_t> publishedSession;
	{
		const auto lock = m_gate->Lock();
		if (m_stateScope && *m_stateScope == scope) {
			if (m_backupGeneration.has_value() != m_backupIdentity.has_value()) {
				return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidStoredRecord);
			}
			if (HasPublishedBackupLocked()) {
				if (!CoversPublishedVersionLocked(scope, event.contentVersion)) {
					return Result(EEditorWorkingCopyLifecycleStatus::Conflict,
						EEditorWorkingCopyLifecycleReason::StaleSnapshot);
				}
				retiringBackup.emplace(*m_backupIdentity, *m_backupGeneration, *m_lastPersistedContentVersion);
				publishedSession = m_sessionGeneration;
			}
		}
	}
	if (retiringBackup && !allowIdentityReplacement && event.identity != retiringBackup->identity) {
		return Result(EEditorWorkingCopyLifecycleStatus::Conflict,
			EEditorWorkingCopyLifecycleReason::StaleSnapshot);
	}
	const auto loadedSession = m_sessions.Load(scope);
	if (loadedSession.status == EWorkingCopyPersistenceLoadStatus::InvalidStoredRecord) {
		return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidStoredRecord);
	}
	std::optional<std::uint64_t> sessionGeneration;
	bool sessionNeedsClearing = false;
	if (loadedSession.status == EWorkingCopyPersistenceLoadStatus::Loaded) {
		if (!loadedSession.Loaded() || !loadedSession.manifest->IsValid() || loadedSession.manifest->scope != scope) {
			return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidStoredRecord);
		}
		if (loadedSession.manifest->inputs.size() > 1) {
			return Result(EEditorWorkingCopyLifecycleStatus::Unsupported, EEditorWorkingCopyLifecycleReason::TooManyInputs);
		}
		sessionGeneration = loadedSession.manifest->generation;
		sessionNeedsClearing = !loadedSession.manifest->inputs.empty();
		if (sessionNeedsClearing && loadedSession.manifest->inputs.front().backupGeneration) {
			const auto& input = loadedSession.manifest->inputs.front();
			if (publishedSession) {
				if (loadedSession.manifest->generation != *publishedSession
					|| input.workingCopyIdentity != retiringBackup->identity
					|| *input.backupGeneration != retiringBackup->generation) {
					return Result(EEditorWorkingCopyLifecycleStatus::Conflict,
						EEditorWorkingCopyLifecycleReason::StaleSnapshot);
				}
			} else {
				if (input.workingCopyIdentity != event.identity) {
					return Result(EEditorWorkingCopyLifecycleStatus::Conflict,
						EEditorWorkingCopyLifecycleReason::StaleSnapshot);
				}
				retiringBackup.emplace(input.workingCopyIdentity, *input.backupGeneration, event.contentVersion);
			}
		} else if (sessionNeedsClearing) {
			return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::BackupMismatch);
		} else if (publishedSession) {
			if (loadedSession.manifest->generation != *publishedSession) {
				return Result(EEditorWorkingCopyLifecycleStatus::Conflict,
					EEditorWorkingCopyLifecycleReason::StaleSnapshot);
			}
		}
	} else if (loadedSession.status == EWorkingCopyPersistenceLoadStatus::NotFound) {
		if (publishedSession) {
			return Result(EEditorWorkingCopyLifecycleStatus::Conflict,
				EEditorWorkingCopyLifecycleReason::StaleSnapshot);
		}
	} else {
		return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed);
	}
	if (retiringBackup) {
		const auto loadedBackup = m_backups.Load(scope, retiringBackup->identity);
		if (loadedBackup.status == EWorkingCopyPersistenceLoadStatus::InvalidStoredRecord) {
			return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::InvalidStoredRecord);
		}
		if (!loadedBackup.Loaded() || !loadedBackup.backup || !loadedBackup.backup->IsValid()
			|| loadedBackup.backup->scope != scope || loadedBackup.backup->identity != retiringBackup->identity
			|| loadedBackup.backup->generation != retiringBackup->generation
			|| loadedBackup.backup->contentVersion != retiringBackup->contentVersion) {
			return Result(EEditorWorkingCopyLifecycleStatus::Conflict,
				EEditorWorkingCopyLifecycleReason::StaleSnapshot);
		}
	}
	std::optional<std::string> emptySessionOperation;
	if (sessionNeedsClearing) {
		emptySessionOperation = NextOperationId("empty-session");
		if (!emptySessionOperation || !NextGeneration(sessionGeneration)) {
			return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed);
		}
	}
	std::optional<std::string> removalOperation;
	if (retiringBackup) {
		removalOperation = NextOperationId("delete-backup");
		if (!removalOperation) return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed);
	}
	if (ShutdownState() == EEditorWorkingCopyShutdownState::Stopped) {
		return Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped);
	}
	std::optional<WorkingCopyPersistenceScope> cleanScope{ scope };
	std::optional<WorkingCopyPersistenceIdentity> cleanIdentity{ event.identity };
	bool mutated = false;
	if (sessionNeedsClearing) {
		const auto nextSessionGeneration = NextGeneration(sessionGeneration);
		if (!nextSessionGeneration) return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed);
		EditorSessionManifest empty{ .scope = scope, .generation = *nextSessionGeneration,
			.logicalGroupId = "workbench.editorGroup.primary" };
		const auto savedSession = m_sessions.Save(empty, sessionGeneration, *emptySessionOperation);
		if (!IsSaved(savedSession)) return StoreFailure(savedSession);
		mutated = true;
		if (savedSession.generation != empty.generation) {
			return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed, true);
		}
		sessionGeneration = savedSession.generation;
		{
			const auto lock = m_gate->Lock();
			m_stateScope.swap(cleanScope);
			m_sessionGeneration = savedSession.generation;
		}
		if (ShutdownState() == EEditorWorkingCopyShutdownState::Stopped) {
			return Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped, true);
		}
	}
	if (retiringBackup) {
		const auto removal = CallbackBoundary::Invoke([&] {
			return m_backups.Delete(scope, retiringBackup->identity, retiringBackup->generation, *removalOperation);
		}, []() noexcept { return WorkingCopyPersistenceWriteResult{}; });
		if (!IsDeleted(removal)) return StoreFailure(removal, mutated);
		mutated = true;
		if (removal.generation != retiringBackup->generation) {
			return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed, true);
		}
		if (ShutdownState() == EEditorWorkingCopyShutdownState::Stopped) {
			return Result(EEditorWorkingCopyLifecycleStatus::Stopped, EEditorWorkingCopyLifecycleReason::Stopped, true);
		}
	}
	const auto lock = m_gate->Lock();
	if (!sessionNeedsClearing) m_stateScope.swap(cleanScope);
	m_backupGeneration.reset();
	m_backupIdentity.reset();
	m_sessionGeneration = sessionGeneration;
	m_lastPersistedIdentity.swap(cleanIdentity);
	m_lastPersistedContentVersion = event.contentVersion;
	return Result(EEditorWorkingCopyLifecycleStatus::Succeeded, EEditorWorkingCopyLifecycleReason::None, mutated);
}

void EditorWorkingCopyLifecycle::BeginShutdown() noexcept
{
	m_gate->Advance(EEditorWorkingCopyShutdownState::Running, EEditorWorkingCopyShutdownState::BeforeShutdown);
}

void EditorWorkingCopyLifecycle::WillShutdown() noexcept
{
	m_gate->Advance(EEditorWorkingCopyShutdownState::BeforeShutdown, EEditorWorkingCopyShutdownState::WillShutdown);
}

void EditorWorkingCopyLifecycle::Stop() noexcept
{
	const auto lock = m_gate->Lock();
	m_gate->StopLocked();
	m_pendingFailure.reset();
	m_pendingScope.reset();
	m_pendingIdentity.reset();
	m_pendingContentVersion.reset();
}

EEditorWorkingCopyShutdownState EditorWorkingCopyLifecycle::ShutdownState() const noexcept
{
	const auto lock = m_gate->Lock();
	return m_gate->ShutdownLocked();
}

bool EditorWorkingCopyLifecycle::IsExactBackup(const WorkingCopyBackup& backup, const EditorSessionManifest& session,
	const EditorSessionInputDescriptor& input) noexcept
{
	return backup.scope == session.scope && backup.identity == input.workingCopyIdentity && input.backupGeneration
		&& backup.generation == *input.backupGeneration && backup.IsValid();
}

std::optional<std::string> EditorWorkingCopyLifecycle::NextOperationId(const char* prefix)
{
	const auto lock = m_gate->Lock();
	if (m_nextOperation == std::numeric_limits<std::uint64_t>::max()) return std::nullopt;
	// Control retains immutable operation IDs on disk. A process-local counter
	// alone aliases the very first backup after a restart or in another window.
	if (m_operationNamespace.empty()) {
		std::random_device random;
		std::string id = "workbench.lifecycle.";
		for (int i = 0; i < 4; ++i) id += std::to_string(random()) + ".";
		m_operationNamespace = std::move(id);
	}
	return m_operationNamespace + prefix + "." + std::to_string(m_nextOperation++);
}

} // namespace workbench::editor::persistence
