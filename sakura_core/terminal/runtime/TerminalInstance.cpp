/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>

#include "terminal/runtime/TerminalInstance.h"

#include "terminal/input/SakuraTerminalInputAdapter.h"
#include "terminal/model/TerminalModel.h"
#include "terminal/parser/TerminalParser.h"

#include <algorithm>
#include <exception>
#include <filesystem>
#include <limits>
#include <mutex>
#include <new>
#include <utility>

namespace terminal {
namespace {

constexpr wchar_t kDefaultProcessName[] = L"PowerShell";

std::wstring InitialProcessName(const TerminalLaunchOptions& options)
{
	try {
		const std::filesystem::path executable(options.ExecutablePath());
		const auto stem = executable.stem().wstring();
		return stem.empty() ? std::wstring(kDefaultProcessName) : stem;
	} catch (const std::exception&) {
		return kDefaultProcessName;
	}
}

bool CanTransition(const TerminalInstanceState from, const TerminalInstanceState to) noexcept
{
	if (from == to) return true;
	switch (from) {
	case TerminalInstanceState::Reserved:
		return to == TerminalInstanceState::Starting || to == TerminalInstanceState::Closing
			|| to == TerminalInstanceState::Terminalized;
	case TerminalInstanceState::Starting:
		return to == TerminalInstanceState::Running || to == TerminalInstanceState::Closing
			|| to == TerminalInstanceState::Terminalized;
	case TerminalInstanceState::Running:
		return to == TerminalInstanceState::Closing || to == TerminalInstanceState::Terminalized;
	case TerminalInstanceState::Closing:
		return to == TerminalInstanceState::Terminalized;
	case TerminalInstanceState::Terminalized:
		return to == TerminalInstanceState::Retired;
	case TerminalInstanceState::Retired:
		return false;
	}
	return false;
}

void AdvanceContentRevision(TerminalContentRevision& revision) noexcept
{
	if (revision.value != (std::numeric_limits<std::uint64_t>::max)()) ++revision.value;
}

TerminalInstanceOutcomeKind OutcomeForClose(
	const TerminalInstanceCloseReason reason,
	const TerminalSessionCompletionKind completion) noexcept
{
	if (completion == TerminalSessionCompletionKind::Failed) {
		return reason == TerminalInstanceCloseReason::HostLost
			? TerminalInstanceOutcomeKind::HostLost
			: TerminalInstanceOutcomeKind::Failed;
	}
	if (completion == TerminalSessionCompletionKind::Exited) return TerminalInstanceOutcomeKind::Exited;
	switch (reason) {
	case TerminalInstanceCloseReason::Cancel:
		return TerminalInstanceOutcomeKind::Cancelled;
	case TerminalInstanceCloseReason::HostLost:
		return TerminalInstanceOutcomeKind::HostLost;
	case TerminalInstanceCloseReason::Explicit:
	case TerminalInstanceCloseReason::Shutdown:
	case TerminalInstanceCloseReason::None:
		return TerminalInstanceOutcomeKind::Closed;
	}
	return TerminalInstanceOutcomeKind::Failed;
}

} // namespace

struct TerminalInstance::Impl {
	Impl(
		TerminalInstanceId instanceIdValue,
		TerminalRuntimeGeneration runtimeGenerationValue,
		const std::uint64_t instanceGenerationValue,
		TerminalCreateRequest requestValue,
		TerminalInstanceDependencies dependenciesValue,
		TerminalInstanceEventCallback eventCallbackValue)
		: coordinate(std::move(dependenciesValue.m_coordinateBase))
		, request(std::move(requestValue))
		, createSession(std::move(dependenciesValue.m_createSession))
		, eventCallback(std::move(eventCallbackValue))
		, input(std::make_unique<SakuraTerminalInputAdapter>())
		, model(std::make_unique<TerminalModel>(request.Launch().InitialSize().Columns(), request.Launch().InitialSize().Rows()))
	{
		coordinate.runtimeGeneration = runtimeGenerationValue;
		coordinate.instanceGeneration = instanceGenerationValue;
		coordinate.instanceId = instanceIdValue;
		coordinate.sessionId = request.SessionId();
		if (request.WindowId()) coordinate.windowId = *request.WindowId();
		coordinate.paneId = request.PaneId();
		// Reserve the string storage for the one durable event before any
		// worker is admitted. Publishing that event never copies a profile.
		completionCoordinate = coordinate;
		processName = InitialProcessName(request.Launch());
		profileLabel = processName;
		initialWorkingDirectory = request.Launch().WorkingDirectory();
	}

	TerminalInstanceId Id() const noexcept { return coordinate.instanceId; }
	TerminalRuntimeGeneration RuntimeGeneration() const noexcept { return coordinate.runtimeGeneration; }

	void Publish(
		const TerminalInstanceEventKind kind,
		std::optional<TerminalInstanceOutcome> eventOutcome = std::nullopt,
		const TerminalJobProcessEvent* jobProcess = nullptr) noexcept
	{
		if (!eventCallback) return;
		std::optional<TerminalInstanceEvent> event;
		try {
			const std::lock_guard lock(stateMutex);
			if (state == TerminalInstanceState::Retired || (jobProcess && outcome)) return;
			auto target = kind == TerminalInstanceEventKind::Completed
				? std::move(completionCoordinate) : coordinate;
			event.emplace(kind, std::move(target), state, sessionStateValue, errorCode, std::move(eventOutcome),
				jobProcess ? std::optional(*jobProcess) : std::nullopt);
		} catch (const std::bad_alloc&) {
			// Advisory events may lose a string copy. State and outcome remain
			// available to snapshots, and completion has its own storage.
			return;
		}
		// Invoke the one registered callback outside the lock. Copying its
		// target can throw even after the lifecycle outcome is committed.
		(void)platform::foundation::CallbackBoundary::Try([&] { eventCallback(*event); });
	}

	void PublishOutcome(TerminalInstanceOutcome value) noexcept
	{
		{
			const std::lock_guard lock(stateMutex);
			if (outcome || !CanTransition(state, TerminalInstanceState::Terminalized)) return;
			state = TerminalInstanceState::Terminalized;
			outcome = value;
		}
		Publish(TerminalInstanceEventKind::StateChanged);
		Publish(TerminalInstanceEventKind::Completed, std::move(value));
	}

	void OnJobProcess(const TerminalJobProcessEvent& value) noexcept
	{
		Publish(TerminalInstanceEventKind::JobProcess, std::nullopt, &value);
	}

	void OnOutputAvailable() noexcept
	{
		{
			const std::lock_guard lock(stateMutex);
			if (outcome || state == TerminalInstanceState::Retired) return;
		}
		if (request.Origin() == TerminalInstanceOrigin::Task) {
			bool publishOutput = false;
			if (!platform::foundation::CallbackBoundary::Try([&] {
				const std::lock_guard lock(taskProjectionMutex);
				if (!taskProjected) {
					// A task can start before the tab exists, or keep running
					// while its workspace is detached. No renderer borrows the
					// model until the acquiring UI has crossed this barrier.
					(void)DrainOutput(CTerminalSession::DrainMode::DetachedTask);
					return;
				}
				publishOutput = true;
			})) {
				RequestClose(TerminalInstanceCloseReason::HostLost);
				return;
			}
			if (!publishOutput) return;
		}
		Publish(TerminalInstanceEventKind::OutputAvailable);
	}

	void OnSessionStateChanged(const TerminalSessionState next, const std::uint32_t nextError) noexcept
	{
		bool changed = false;
		{
			const std::lock_guard lock(stateMutex);
			if (outcome || state == TerminalInstanceState::Retired) return;
			if (sessionStateValue != next || errorCode != nextError) changed = true;
			sessionStateValue = next;
			errorCode = nextError;
			switch (next) {
			case TerminalSessionState::Starting:
				if (state == TerminalInstanceState::Reserved) {
					state = TerminalInstanceState::Starting;
					changed = true;
				}
				break;
			case TerminalSessionState::Running:
				if (state == TerminalInstanceState::Starting && !closeRequested) {
					state = TerminalInstanceState::Running;
					changed = true;
				} else if (closeRequested && state == TerminalInstanceState::Starting) {
					state = TerminalInstanceState::Closing;
					changed = true;
				}
				break;
			case TerminalSessionState::Closing:
				if (state == TerminalInstanceState::Starting || state == TerminalInstanceState::Running) {
					state = TerminalInstanceState::Closing;
					changed = true;
				}
				break;
			case TerminalSessionState::Exited:
			case TerminalSessionState::Failed:
				// CTerminalSession delivers completion only after workers quiesce. Keep
				// the instance in Closing until that durable callback arrives.
				if (state == TerminalInstanceState::Starting || state == TerminalInstanceState::Running) {
					state = TerminalInstanceState::Closing;
					changed = true;
				}
				break;
			case TerminalSessionState::Idle:
				break;
			}
		}
		if (changed) Publish(TerminalInstanceEventKind::StateChanged);
	}

	void OnSessionCompleted(const TerminalSessionCompletionResult completion) noexcept
	{
		TerminalInstanceOutcome value;
		{
			const std::lock_guard lock(stateMutex);
			if (outcome || state == TerminalInstanceState::Retired) return;
			sessionStateValue = completion.kind == TerminalSessionCompletionKind::Failed
				? TerminalSessionState::Failed : TerminalSessionState::Exited;
			const auto exitCode = completion.kind == TerminalSessionCompletionKind::Failed
				? std::nullopt : std::optional(completion.exitCode);
			value = TerminalInstanceOutcome::AfterQuiescence(
				OutcomeForClose(closeReason, completion.kind), contentRevision, exitCode, completion.errorCode);
			errorCode = value.PlatformErrorCode().value_or(0);
		}
		PublishOutcome(std::move(value));
	}

	void PublishStartCancelled() noexcept
	{
		TerminalContentRevision revision;
		{
			const std::lock_guard lock(stateMutex);
			revision = contentRevision;
		}
		PublishOutcome(TerminalInstanceOutcome::AfterQuiescence(
			TerminalInstanceOutcomeKind::StartCancelled, revision, {}, 0));
	}

	void RequestClose(const TerminalInstanceCloseReason reason) noexcept
	{
		CTerminalSession* sessionToClose = nullptr;
		bool publishState = false;
		bool publishStartCancelled = false;
		{
			const std::lock_guard lock(stateMutex);
			if (outcome || state == TerminalInstanceState::Retired) return;
			closeRequested = true;
			if (closeReason == TerminalInstanceCloseReason::None || reason == TerminalInstanceCloseReason::HostLost
				|| reason == TerminalInstanceCloseReason::Shutdown) {
				closeReason = reason;
			}
			if (state == TerminalInstanceState::Reserved && !startInProgress && !startAttempted) {
				publishStartCancelled = true;
			} else if ((state == TerminalInstanceState::Starting || state == TerminalInstanceState::Running)
				&& CanTransition(state, TerminalInstanceState::Closing)) {
				state = TerminalInstanceState::Closing;
				publishState = true;
			}
			sessionToClose = session.get();
		}
		if (publishStartCancelled) {
			PublishStartCancelled();
			return;
		}
		if (publishState) Publish(TerminalInstanceEventKind::StateChanged);
		if (sessionToClose != nullptr) sessionToClose->BeginClose();
	}

	TerminalInstanceStartResult Start(std::optional<TerminalLaunchOptions> overrideOptions)
	{
		// Both the owned launch and the injected factory outlive this attempt.
		// Never copy a user callable under stateMutex after entering Starting.
		const auto& options = overrideOptions ? *overrideOptions : request.Launch();
		bool cancelBeforeFactory = false;
		{
			const std::lock_guard lock(stateMutex);
			if (state == TerminalInstanceState::Terminalized && outcome && outcome->Kind() == TerminalInstanceOutcomeKind::StartCancelled) {
				return { TerminalInstanceStartStatus::StartCancelled, ERROR_CANCELLED, L"Terminal instance start was cancelled." };
			}
			if (state != TerminalInstanceState::Reserved || startAttempted || startInProgress) {
				return { TerminalInstanceStartStatus::AlreadyStarted, ERROR_INVALID_STATE, L"Terminal instance has already started or closed." };
			}
			startAttempted = true;
			if (closeRequested) {
				startInProgress = false;
				cancelBeforeFactory = true;
			} else {
				startInProgress = true;
				state = TerminalInstanceState::Starting;
			}
		}
		if (cancelBeforeFactory) {
			PublishStartCancelled();
			return { TerminalInstanceStartStatus::StartCancelled, ERROR_CANCELLED, L"Terminal instance start was cancelled." };
		}

		Publish(TerminalInstanceEventKind::StateChanged);
		bool cancelAfterStateNotification = false;
		{
			const std::lock_guard lock(stateMutex);
			if (closeRequested) {
				startInProgress = false;
				cancelAfterStateNotification = true;
			}
		}
		if (cancelAfterStateNotification) {
			return FinishStartFailure(ERROR_CANCELLED, L"Terminal instance start was cancelled.", true);
		}
		if (!createSession) return FinishStartFailure(ERROR_INVALID_FUNCTION, L"No terminal session factory is available.", false);

		std::unique_ptr<CTerminalSession> created;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			created = createSession(MakeSessionCallbacks());
		})) {
			return FinishStartFailure(ERROR_UNHANDLED_EXCEPTION, L"Terminal session factory raised an exception.", false);
		}
		if (!created) return FinishStartFailure(ERROR_NOT_ENOUGH_MEMORY, L"Terminal session factory returned no session.", false);

		CTerminalSession* sessionToStart = nullptr;
		bool cancelBeforeStart = false;
		bool alreadyOwned = false;
		{
			const std::lock_guard lock(stateMutex);
			if (session) {
				alreadyOwned = true;
			} else {
				session = std::move(created);
				sessionToStart = session.get();
				cancelBeforeStart = closeRequested;
			}
		}
		if (alreadyOwned) {
			return FinishStartFailure(ERROR_INVALID_STATE, L"Terminal instance already owns a session.", false);
		}
		if (cancelBeforeStart) {
			sessionToStart->BeginClose();
			return FinishStartFailure(ERROR_CANCELLED, L"Terminal instance start was cancelled.", true);
		}

		auto startResult = platform::foundation::CallbackBoundary::Invoke([&] {
			return sessionToStart->Start(options);
		}, [] {
			return TerminalStartResult::Failure(ERROR_UNHANDLED_EXCEPTION, L"Terminal session start raised an exception.");
		});
		TerminalSessionState sessionState;
		bool closeAfterStart = false;
		{
			const std::lock_guard lock(stateMutex);
			startInProgress = false;
			sessionState = sessionToStart->GetState();
			sessionStateValue = sessionState;
			closeAfterStart = closeRequested;
		}

		// A short task may reach EOF while Start is still constructing the
		// writer. A successful backend launch still has a real instance and
		// output to project. Only the completion callback owns its outcome.
		if (request.Origin() == TerminalInstanceOrigin::Task && startResult.succeeded && !closeAfterStart
			&& sessionState != TerminalSessionState::Running) {
			return { TerminalInstanceStartStatus::Started, 0, {} };
		}

		if (startResult.succeeded && !closeAfterStart && sessionState == TerminalSessionState::Running) {
			{
				const std::lock_guard lock(stateMutex);
				if (!outcome && state == TerminalInstanceState::Starting) state = TerminalInstanceState::Running;
			}
			Publish(TerminalInstanceEventKind::StateChanged);
			return { TerminalInstanceStartStatus::Started, 0, {} };
		}

		if (closeAfterStart || startResult.errorCode == ERROR_CANCELLED
			|| sessionState == TerminalSessionState::Closing || sessionState == TerminalSessionState::Exited) {
			sessionToStart->BeginClose();
			if (sessionState == TerminalSessionState::Exited) {
				return FinishStartFailure(ERROR_CANCELLED, L"Terminal instance start was cancelled.", true);
			}
			return { TerminalInstanceStartStatus::StartCancelled,
				startResult.errorCode == 0 ? ERROR_CANCELLED : startResult.errorCode,
				startResult.Diagnostic().empty() ? L"Terminal instance start was cancelled." : std::move(startResult).TakeDiagnostic() };
		}

		sessionToStart->BeginClose();
		return FinishStartFailure(
			startResult.errorCode == 0 ? ERROR_GEN_FAILURE : startResult.errorCode,
			startResult.Diagnostic().empty() ? L"Terminal session start failed." : std::move(startResult).TakeDiagnostic(),
			false);
	}

	TerminalSessionCallbacks MakeSessionCallbacks()
	{
		const std::weak_ptr<Impl> weak = weakSelf;
		TerminalSessionCallbacks callbacks;
		if (request.Origin() == TerminalInstanceOrigin::Task) callbacks.outputRead = std::move(request.m_taskOutput);
		callbacks.outputAvailable = [weak] {
			if (const auto current = weak.lock()) current->OnOutputAvailable();
		};
		callbacks.stateChanged = [weak](const TerminalSessionState stateValue, const std::uint32_t error) {
			if (const auto current = weak.lock()) current->OnSessionStateChanged(stateValue, error);
		};
		callbacks.completed = [weak](const TerminalSessionCompletionResult completion) {
			if (const auto current = weak.lock()) current->OnSessionCompleted(completion);
		};
		// Job-membership hints exist only for interactive terminals, whose panel
		// projects agent presence (#402). Task runs keep the backend worker-free.
		if (request.Origin() == TerminalInstanceOrigin::Interactive) {
			callbacks.jobProcess = [weak](const TerminalJobProcessEvent& value) {
				if (const auto current = weak.lock()) current->OnJobProcess(value);
			};
		}
		return callbacks;
	}

	TerminalInstanceStartResult FinishStartFailure(
		const std::uint32_t failureCode,
		std::wstring diagnostic,
		const bool cancelled)
	{
		TerminalInstanceOutcome outcomeValue;
		{
			const std::lock_guard lock(stateMutex);
			startInProgress = false;
			// A fast exit can already have committed the terminal result.
			// Do not rewrite its session state or diagnostic on the way out.
			if (!outcome) {
				if (!cancelled) sessionStateValue = TerminalSessionState::Failed;
				errorCode = failureCode;
			}
			outcomeValue = TerminalInstanceOutcome::AfterQuiescence(
				cancelled ? TerminalInstanceOutcomeKind::StartCancelled : TerminalInstanceOutcomeKind::StartFailed,
				contentRevision, {}, failureCode);
		}
		PublishOutcome(std::move(outcomeValue));
		return { cancelled ? TerminalInstanceStartStatus::StartCancelled : TerminalInstanceStartStatus::StartFailed,
			failureCode, std::move(diagnostic) };
	}

	TerminalQueueInputResult QueueProtocolInput(std::span<const std::uint8_t> bytes) noexcept
	{
		if (bytes.empty()) return TerminalQueueInputResult::Accepted;
		const std::lock_guard lock(stateMutex);
		if (!session || outcome || sessionStateValue != TerminalSessionState::Running) {
			return TerminalQueueInputResult::NotRunning;
		}
		try {
			if (pendingProtocolInput.empty()) {
				const auto result = session->QueueInput(bytes, TerminalInputSource::Protocol);
				if (result != TerminalQueueInputResult::QueueFull) return result;
			}
			if (bytes.size() <= CTerminalSession::kInputLimitBytes - pendingProtocolInput.size()) {
				pendingProtocolInput.insert(pendingProtocolInput.end(), bytes.begin(), bytes.end());
				return TerminalQueueInputResult::QueueFull;
			}
			errorCode = ERROR_BUFFER_OVERFLOW;
		} catch (const std::bad_alloc&) {
			// The session queue and the pending buffer both allocate. Either
			// failure rejects this reply without changing prior accepted bytes.
			errorCode = ERROR_NOT_ENOUGH_MEMORY;
		}
		protocolInputRejected = true;
		// Parser replies run under modelMutex. Defer the event until DrainOutput
		// releases it so an observer may safely request a snapshot.
		protocolRejectionPending = true;
		return TerminalQueueInputResult::QueueFull;
	}

	TerminalQueueInputResult FlushPendingProtocolInput() noexcept
	{
		bool publishState = false;
		TerminalQueueInputResult result = TerminalQueueInputResult::Accepted;
		{
			const std::lock_guard lock(stateMutex);
			if (pendingProtocolInput.empty()) return result;
			if (!session || outcome) {
				pendingProtocolInput.clear();
				protocolInputRejected = true;
				errorCode = ERROR_OPERATION_ABORTED;
				return TerminalQueueInputResult::NotRunning;
			}
			try {
				result = session->QueueInput(pendingProtocolInput, TerminalInputSource::Protocol);
			} catch (const std::bad_alloc&) {
				// The pending bytes still belong to this instance. A subsequent
				// flush can offer the same bytes without duplication.
				result = TerminalQueueInputResult::QueueFull;
				publishState = errorCode != ERROR_NOT_ENOUGH_MEMORY;
				errorCode = ERROR_NOT_ENOUGH_MEMORY;
			}
			if (result == TerminalQueueInputResult::Accepted) {
				pendingProtocolInput.clear();
				if (protocolInputRejected || errorCode == ERROR_BUFFER_OVERFLOW || errorCode == ERROR_NOT_ENOUGH_MEMORY) {
					publishState = true;
				}
				protocolInputRejected = false;
				if (errorCode == ERROR_BUFFER_OVERFLOW || errorCode == ERROR_NOT_ENOUGH_MEMORY) errorCode = 0;
			} else if (result == TerminalQueueInputResult::NotRunning) {
				pendingProtocolInput.clear();
				protocolInputRejected = true;
				errorCode = ERROR_OPERATION_ABORTED;
				publishState = true;
			}
		}
		if (publishState) Publish(TerminalInstanceEventKind::StateChanged);
		return result;
	}

	bool HasUndrainedOutput() noexcept
	{
		const std::lock_guard lock(stateMutex);
		return session && (!outcome || request.Origin() == TerminalInstanceOrigin::Task)
			&& session->GetQueuedOutputBytes() > 0;
	}

	TerminalInstanceDrainResult DrainOutput(CTerminalSession::DrainMode mode = CTerminalSession::DrainMode::Frame)
	{
		TerminalInstanceDrainResult result;
		CTerminalSession* sessionValue = nullptr;
		{
			const std::lock_guard lock(stateMutex);
			// Task completion can reach the UI before the last coalesced wake.
			if (!session || (outcome && request.Origin() != TerminalInstanceOrigin::Task)) return result;
			sessionValue = session.get();
			result.m_sessionRunning = sessionStateValue == TerminalSessionState::Running;
		}
		result.m_found = true;
		static_cast<void>(FlushPendingProtocolInput());
		const auto bytes = sessionValue->DrainOutput(mode);
		result.m_bytesDrained = bytes.size();
		bool parserFailed = false;
		std::wstring beforeTitle;
		std::uint64_t beforeSynchronizedCommit = 0;
		{
			const std::lock_guard lock(modelMutex);
			beforeTitle = model->Title();
			beforeSynchronizedCommit = model->SynchronizedOutputCommitGeneration();
			if (!bytes.empty()) {
				// The vendored state machine and its response callbacks can fail.
				// Commit any model changes before requesting close outside the lock.
				parserFailed = !platform::foundation::CallbackBoundary::Try([&] {
					parser->Feed(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
				});
			}
			result.m_synchronizedOutputCommitted =
				model->SynchronizedOutputCommitGeneration() != beforeSynchronizedCommit;
			const auto currentTitle = model->Title();
			if (currentTitle != beforeTitle) {
				result.m_sequenceChanged = true;
				beforeTitle = currentTitle;
			}
			result.m_scrollbackChange = model->ConsumeScrollbackChange();
			result.m_dirtyRows = model->ConsumeDirtyRows();
			result.m_clipboardWrite = model->ConsumeClipboardWrite();
			result.m_historyAppendedTotal = model->HistoryAppendedTotal();
			result.m_historyEvictedTotal = model->HistoryEvictedTotal();
			result.m_layoutGeneration = model->LayoutGeneration();
		}
		// Commit the new title and claim any notification under the same
		// lock, then publish to the observer without retaining that lock.
		const bool notifyRejection = [&] {
			const std::lock_guard lock(stateMutex);
			if (result.SequenceChanged()) sequenceTitle = std::move(beforeTitle);
			return std::exchange(protocolRejectionPending, false);
		}();
		if (notifyRejection) Publish(TerminalInstanceEventKind::StateChanged);
		static_cast<void>(FlushPendingProtocolInput());
		{
			const std::lock_guard lock(stateMutex);
			result.m_protocolInputPending = !pendingProtocolInput.empty();
			result.m_protocolInputRejected = protocolInputRejected;
			if (!result.m_dirtyRows.empty() || result.m_scrollbackChange.Changed() || result.m_synchronizedOutputCommitted) {
				AdvanceContentRevision(contentRevision);
			}
			result.m_contentRevision = contentRevision;
			if (!pendingResizeRecords.empty()) {
				result.m_resizeRecords = std::move(pendingResizeRecords);
				pendingResizeRecords.clear();
			}
		}
		if (parserFailed) {
			RequestClose(TerminalInstanceCloseReason::HostLost);
		}
		const auto snapshot = Snapshot();
		sessionValue->RecordModelDiagnostic({
			.bytesDrained = result.BytesDrained(),
			.scrollbackAppended = result.ScrollbackChange().Appended(),
			.scrollbackEvicted = result.ScrollbackChange().Evicted(),
			.scrollbackRows = snapshot.grid.scrollbackSize,
			.scrollbackLimit = snapshot.grid.scrollbackLimit,
			.dirtyRows = result.DirtyRows().size(),
			.columns = snapshot.grid.columns,
			.rows = snapshot.grid.rows,
			.scrollbackCleared = result.ScrollbackChange().Cleared(),
			.protocolInputPending = result.ProtocolInputPending(),
			.protocolInputRejected = result.ProtocolInputRejected(),
			.synchronizedOutputCommitted = result.SynchronizedOutputCommitted(),
			.alternateScreen = snapshot.grid.alternateScreen,
		});
		return result;
	}

	TerminalInstanceResizeResult Resize(const TerminalSize size)
	{
		if (size.Empty()) return { false, ERROR_INVALID_PARAMETER };
		CTerminalSession* sessionValue = nullptr;
		{
			const std::lock_guard lock(stateMutex);
			if (!session || outcome || sessionStateValue != TerminalSessionState::Running) {
				return { false, ERROR_INVALID_STATE };
			}
			sessionValue = session.get();
		}
		TerminalPendingResizeRecord resizeRecord;
		bool resizeChangedScrollback = false;
		{
			const std::lock_guard lock(modelMutex);
			model->Resize(size.Columns(), size.Rows());
			// Do NOT consume the resize's scrollback change here: the pane's
			// resize sink and the next drain both apply it (the drain then
			// carries the ordered steps).  The capture index only needs the
			// slim record below, replayed at the resize's own revision.
			resizeChangedScrollback = model->HasPendingScrollbackChange();
			resizeRecord.historyAppendedTotal = model->HistoryAppendedTotal();
			resizeRecord.historyEvictedTotal = model->HistoryEvictedTotal();
			resizeRecord.layoutGeneration = model->LayoutGeneration();
		}
		const bool resizeAccepted = sessionValue->RequestResize(size);
		{
			const std::lock_guard lock(stateMutex);
			AdvanceContentRevision(contentRevision);
			if (resizeChangedScrollback) {
				resizeRecord.revision = contentRevision;
				// Bounded: resize records only live until the next drain.
				// Past the cap the oldest is dropped and the survivor asks
				// the index for a full resync rather than guessing across
				// layouts it never saw.
				while (pendingResizeRecords.size() >= kMaxPendingResizeRecords) {
					pendingResizeRecords.erase(pendingResizeRecords.begin());
					pendingResizeRecords.front().droppedPriorRecords = true;
				}
				pendingResizeRecords.push_back(std::move(resizeRecord));
			}
		}
		if (!resizeAccepted) return { false, ERROR_INVALID_STATE };
		return { true, 0 };
	}

	TerminalInstanceSnapshot Snapshot()
	{
		// Copy a single observation. Parser callbacks can acquire stateMutex
		// from the model path, so use the deadlock-avoiding two-lock operation.
		const std::scoped_lock lock(modelMutex, stateMutex);
		return { coordinate, request.TaskRunId(), processName, profileLabel, sequenceTitle, initialWorkingDirectory,
			{ request.Origin(), request.EnvironmentPolicy(), state, sessionStateValue, errorCode, outcome,
				interactiveInputAccepted },
			{ contentRevision, model->Columns(), model->RowCount(), model->ScrollbackSize(), model->ScrollbackLimit(),
				model->IsAlternateScreen(), model->HistoryAppendedTotal(), model->HistoryEvictedTotal(),
				model->LayoutGeneration() } };
	}

	TerminalInstanceCloseWaitResult WaitForClose(const std::chrono::steady_clock::time_point deadline) noexcept
	{
		RequestClose(TerminalInstanceCloseReason::Explicit);
		CTerminalSession* sessionValue = nullptr;
		{
			const std::lock_guard lock(stateMutex);
			if (outcome) return { TerminalInstanceCloseWaitStatus::Closed, outcome };
			if (startInProgress) return { TerminalInstanceCloseWaitStatus::InProgress, outcome };
			if (!session) return { TerminalInstanceCloseWaitStatus::InProgress, outcome };
			sessionValue = session.get();
		}
		const auto waited = sessionValue->WaitForClose(deadline);
		if (waited.status == TerminalSessionCloseWaitStatus::InProgress) {
			return { TerminalInstanceCloseWaitStatus::InProgress, Outcome() };
		}
		if (!HasOutcome()) {
			TerminalInstanceOutcome value;
			const auto sessionState = sessionValue->GetState();
			{
				const std::lock_guard lock(stateMutex);
				const auto kind = waited.status == TerminalSessionCloseWaitStatus::DeadlineExceeded
					&& closeReason == TerminalInstanceCloseReason::Shutdown
					? TerminalInstanceOutcomeKind::ShutdownDeadlineExceeded
					: sessionState == TerminalSessionState::Failed
					? TerminalInstanceOutcomeKind::Failed
					: closeReason == TerminalInstanceCloseReason::Cancel
					? TerminalInstanceOutcomeKind::Cancelled
					: closeReason == TerminalInstanceCloseReason::HostLost
					? TerminalInstanceOutcomeKind::HostLost
					: TerminalInstanceOutcomeKind::Closed;
				value = TerminalInstanceOutcome::AfterQuiescence(kind, contentRevision, {}, 0);
			}
			PublishOutcome(std::move(value));
		}
		const auto status = waited.status == TerminalSessionCloseWaitStatus::DeadlineExceeded
			? TerminalInstanceCloseWaitStatus::DeadlineExceeded : TerminalInstanceCloseWaitStatus::Closed;
		return { status, Outcome() };
	}

	struct Status final {
		const TerminalInstanceState instance{ TerminalInstanceState::Reserved };
		const TerminalSessionState session{ TerminalSessionState::Idle };
		const std::uint32_t error{};
	};

	// The shared implementation owns synchronization. Read-only handles
	// obtain a value, without taking ownership of the implementation's locks.
	Status ReadStatus() noexcept
	{
		const std::lock_guard lock(stateMutex);
		return { state, sessionStateValue, errorCode };
	}

	bool HasOutcome() noexcept
	{
		const std::lock_guard lock(stateMutex);
		return outcome.has_value();
	}

	std::optional<TerminalInstanceOutcome> Outcome()
	{
		const std::lock_guard lock(stateMutex);
		return outcome;
	}

	// The session is assigned once and remains owned until the implementation
	// dies. A backend may only be consulted while the instance is still live.
	const CTerminalSession* ObservableSession() noexcept
	{
		const std::lock_guard lock(stateMutex);
		if (outcome || sessionStateValue == TerminalSessionState::Idle
			|| sessionStateValue == TerminalSessionState::Exited
			|| sessionStateValue == TerminalSessionState::Failed) return nullptr;
		return session.get();
	}

private:
	friend class TerminalInstance;
	std::weak_ptr<Impl> weakSelf;
	std::mutex stateMutex;
	std::mutex modelMutex;
	std::mutex taskProjectionMutex;
	bool taskProjected{};
	TerminalTargetCoordinate coordinate;
	TerminalTargetCoordinate completionCoordinate;
	//! Assigned once at construction and never reassigned. Origin, environment
	//! policy, and task run id are read from here rather than mirrored into
	//! members of their own.
	TerminalCreateRequest request;
	const TerminalRuntimeSessionFactory createSession;
	const TerminalInstanceEventCallback eventCallback;
	TerminalInstanceState state{ TerminalInstanceState::Reserved };
	TerminalSessionState sessionStateValue{ TerminalSessionState::Idle };
	TerminalInstanceCloseReason closeReason{ TerminalInstanceCloseReason::None };
	std::uint32_t errorCode{};
	TerminalContentRevision contentRevision;
	std::wstring processName{ kDefaultProcessName };
	std::wstring profileLabel{ kDefaultProcessName };
	std::wstring sequenceTitle;
	std::wstring initialWorkingDirectory;
	std::unique_ptr<SakuraTerminalInputAdapter> input;
	std::unique_ptr<TerminalModel> model;
	std::unique_ptr<TerminalParser> parser;
	std::unique_ptr<CTerminalSession> session;
	std::vector<std::uint8_t> pendingProtocolInput;
	//! Slim capture-index records of resizes since the last drain, replayed
	//! through the next drain in content-revision order.  Records live only
	//! between a resize and a drain, so a small bound suffices; past it the
	//! oldest is dropped and the survivor requests a full resync.
	static constexpr std::size_t kMaxPendingResizeRecords = 8;
	std::vector<TerminalPendingResizeRecord> pendingResizeRecords;
	std::optional<TerminalInstanceOutcome> outcome;
	bool protocolInputRejected{};
	bool protocolRejectionPending{};
	bool startAttempted{};
	bool startInProgress{};
	bool closeRequested{};
	//! Set once an Interactive write was accepted (keys, paste, send-keys,
	//! sendText). Protocol replies never set it (#415).
	bool interactiveInputAccepted{};
};

TerminalInstance::TerminalInstance(
	TerminalInstanceId instanceId,
	TerminalRuntimeGeneration runtimeGeneration,
	const std::uint64_t instanceGeneration,
	TerminalCreateRequest request,
	TerminalInstanceDependencies dependencies,
	TerminalInstanceEventCallback eventCallback)
	: m_impl(std::make_shared<Impl>(instanceId, runtimeGeneration, instanceGeneration,
		std::move(request), std::move(dependencies), std::move(eventCallback)))
{
	std::weak_ptr<Impl> weak = m_impl;
	m_impl->weakSelf = weak;
	m_impl->parser = std::make_unique<TerminalParser>(*m_impl->model, m_impl->input.get(),
		[weak](const std::string_view response) {
			if (const auto current = weak.lock()) {
				static_cast<void>(current->QueueProtocolInput(std::span<const std::uint8_t>(
					reinterpret_cast<const std::uint8_t*>(response.data()), response.size())));
			}
		});
}

TerminalInstance::~TerminalInstance()
{
	if (m_impl) m_impl->RequestClose(TerminalInstanceCloseReason::Explicit);
}

TerminalInstanceStartResult TerminalInstance::Start()
{
	const auto impl = m_impl;
	return impl ? impl->Start(std::nullopt)
		: TerminalInstanceStartResult{ TerminalInstanceStartStatus::Unavailable, ERROR_OPERATION_ABORTED, L"Terminal instance is unavailable." };
}

TerminalInstanceStartResult TerminalInstance::Start(const TerminalLaunchOptions& options)
{
	const auto impl = m_impl;
	return impl ? impl->Start(options)
		: TerminalInstanceStartResult{ TerminalInstanceStartStatus::Unavailable, ERROR_OPERATION_ABORTED, L"Terminal instance is unavailable." };
}

void TerminalInstance::BeginClose(const TerminalInstanceCloseReason reason) noexcept
{
	const auto impl = m_impl;
	if (impl) impl->RequestClose(reason);
}

void TerminalInstance::RequestCancel() noexcept
{
	BeginClose(TerminalInstanceCloseReason::Cancel);
}

void TerminalInstance::NotifyHostLost() noexcept
{
	BeginClose(TerminalInstanceCloseReason::HostLost);
}

TerminalInstanceCloseWaitResult TerminalInstance::WaitForClose(
	const std::chrono::steady_clock::time_point absoluteDeadline) noexcept
{
	const auto impl = m_impl;
	return impl ? impl->WaitForClose(absoluteDeadline)
		: TerminalInstanceCloseWaitResult{ TerminalInstanceCloseWaitStatus::Unavailable, std::nullopt };
}

void TerminalInstance::Close() noexcept
{
	// WaitForClose initiates the close and pins the implementation even if a
	// synchronous state notification releases the public instance.
	static_cast<void>(WaitForClose(std::chrono::steady_clock::time_point::max()));
}

TerminalInstanceId TerminalInstance::Id() const noexcept
{
	return m_impl ? m_impl->Id() : TerminalInstanceId{};
}

TerminalRuntimeGeneration TerminalInstance::RuntimeGeneration() const noexcept
{
	return m_impl ? m_impl->RuntimeGeneration() : TerminalRuntimeGeneration{};
}

bool TerminalInstance::MatchesTopology(const TerminalTargetCoordinate& target) const noexcept
{
	if (!m_impl) return false;
	const auto& coordinate = m_impl->coordinate;
	return (!target.sessionId.IsValid() || target.sessionId == coordinate.sessionId)
		&& (!target.windowId.IsValid() || target.windowId == coordinate.windowId)
		&& (!target.paneId.IsValid() || target.paneId == coordinate.paneId);
}

std::uint64_t TerminalInstance::InstanceGeneration() const noexcept
{
	return m_impl ? m_impl->coordinate.instanceGeneration : 0;
}

TerminalInstanceOrigin TerminalInstance::Origin() const noexcept
{
	if (!m_impl) return TerminalInstanceOrigin::Interactive;
	return m_impl->request.Origin();
}

TerminalChildEnvironmentPolicy TerminalInstance::EnvironmentPolicy() const noexcept
{
	if (!m_impl) return TerminalChildEnvironmentPolicy::InteractiveWithHarnessShim;
	return m_impl->request.EnvironmentPolicy();
}

TerminalInstanceState TerminalInstance::State() const noexcept
{
	return m_impl ? m_impl->ReadStatus().instance : TerminalInstanceState::Retired;
}

TerminalSessionState TerminalInstance::SessionState() const noexcept
{
	return m_impl ? m_impl->ReadStatus().session : TerminalSessionState::Failed;
}

std::uint32_t TerminalInstance::LastError() const noexcept
{
	return m_impl ? m_impl->ReadStatus().error : ERROR_OPERATION_ABORTED;
}

std::optional<TerminalInstanceOutcome> TerminalInstance::Outcome() const
{
	return m_impl ? m_impl->Outcome() : std::nullopt;
}

TerminalInstanceSnapshot TerminalInstance::Snapshot() const
{
	return m_impl ? m_impl->Snapshot() : TerminalInstanceSnapshot{};
}

std::optional<TerminalBackendProcessIdentity> TerminalInstance::GetProcessIdentity() const noexcept
{
	const auto impl = m_impl;
	const auto* session = impl ? impl->ObservableSession() : nullptr;
	return session ? session->GetProcessIdentity() : std::nullopt;
}

bool TerminalInstance::OwnsProcess(
	const std::uint32_t processId, const std::uint64_t creationTime) const noexcept
{
	if (processId == 0 || creationTime == 0) return false;
	const auto impl = m_impl;
	const auto* session = impl ? impl->ObservableSession() : nullptr;
	return session && session->OwnsProcess(processId, creationTime);
}

std::optional<TerminalBackendJobProcesses> TerminalInstance::ObserveJobProcesses() const noexcept
{
	const auto impl = m_impl;
	const auto* session = impl ? impl->ObservableSession() : nullptr;
	return session ? session->ObserveJobProcesses() : std::nullopt;
}

const TerminalModel* TerminalInstance::Model() const noexcept
{
	return m_impl ? m_impl->model.get() : nullptr;
}

TerminalModel* TerminalInstance::Model() noexcept
{
	return const_cast<TerminalModel*>(std::as_const(*this).Model());
}

const SakuraTerminalInputAdapter* TerminalInstance::InputAdapter() const noexcept
{
	return m_impl ? m_impl->input.get() : nullptr;
}

SakuraTerminalInputAdapter* TerminalInstance::InputAdapter() noexcept
{
	return const_cast<SakuraTerminalInputAdapter*>(std::as_const(*this).InputAdapter());
}

TerminalInstanceDrainResult TerminalInstance::DrainOutput()
{
	const auto impl = m_impl;
	return impl ? impl->DrainOutput() : TerminalInstanceDrainResult{};
}

bool TerminalInstance::AttachTaskProjection() noexcept
{
	if (!m_impl || Origin() != TerminalInstanceOrigin::Task) return false;
	const std::lock_guard lock(m_impl->taskProjectionMutex);
	if (m_impl->taskProjected) return false;
	m_impl->taskProjected = true;
	return true;
}

void TerminalInstance::DetachTaskProjection() noexcept
{
	const auto impl = m_impl;
	if (!impl || impl->request.Origin() != TerminalInstanceOrigin::Task) return;
	if (!platform::foundation::CallbackBoundary::Try([&] {
		const std::lock_guard lock(impl->taskProjectionMutex);
		if (!impl->taskProjected) return;
		impl->taskProjected = false;
		if (impl->HasUndrainedOutput()) {
			(void)impl->DrainOutput(CTerminalSession::DrainMode::DetachedTask);
		}
	})) {
		impl->RequestClose(TerminalInstanceCloseReason::HostLost);
	}
}

bool TerminalInstance::HasUndrainedOutput() const noexcept
{
	return m_impl && m_impl->HasUndrainedOutput();
}

TerminalQueueInputResult TerminalInstance::QueueInput(
	const std::span<const std::uint8_t> bytes,
	const TerminalInputSource source)
{
	if (!m_impl) return TerminalQueueInputResult::NotRunning;
	CTerminalSession* session = nullptr;
	{
		const std::lock_guard lock(m_impl->stateMutex);
		if (!m_impl->session || m_impl->outcome) return TerminalQueueInputResult::NotRunning;
		session = m_impl->session.get();
	}
	const auto result = session->QueueInput(bytes, source);
	if (result == TerminalQueueInputResult::Accepted && !bytes.empty()
		&& source == TerminalInputSource::Interactive) {
		const std::lock_guard lock(m_impl->stateMutex);
		m_impl->interactiveInputAccepted = true;
	}
	return result;
}

TerminalQueueInputResult TerminalInstance::FlushPendingProtocolInput()
{
	const auto impl = m_impl;
	return impl ? impl->FlushPendingProtocolInput() : TerminalQueueInputResult::NotRunning;
}

bool TerminalInstance::HasPendingProtocolInput() const noexcept
{
	if (!m_impl) return false;
	const std::lock_guard lock(m_impl->stateMutex);
	return !m_impl->pendingProtocolInput.empty();
}

bool TerminalInstance::HasQueuedInput() const noexcept
{
	if (!m_impl) return false;
	const CTerminalSession* session = nullptr;
	{
		const std::lock_guard lock(m_impl->stateMutex);
		if (!m_impl->pendingProtocolInput.empty()) return true;
		session = m_impl->session.get();
	}
	return session && session->GetQueuedInputBytes() != 0;
}

bool TerminalInstance::ProtocolInputRejected() const noexcept
{
	if (!m_impl) return false;
	const std::lock_guard lock(m_impl->stateMutex);
	return m_impl->protocolInputRejected;
}

TerminalInstanceResizeResult TerminalInstance::Resize(const TerminalSize size)
{
	return m_impl ? m_impl->Resize(size) : TerminalInstanceResizeResult{ false, ERROR_OPERATION_ABORTED };
}

void TerminalInstance::RecordViewportDiagnostic(const TerminalViewportDiagnosticSnapshot& snapshot) noexcept
{
	if (!m_impl) return;
	CTerminalSession* session = nullptr;
	{
		const std::lock_guard lock(m_impl->stateMutex);
		if (m_impl->session) session = m_impl->session.get();
	}
	if (session) session->RecordViewportDiagnostic(snapshot);
}

} // namespace terminal
