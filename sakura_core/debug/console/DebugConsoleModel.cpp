/*! @file @brief Bounded, transport-free state model for a Debug Console. */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"

#include "debug/console/DebugConsoleModel.h"

#include <algorithm>
#include <exception>
#include <limits>
#include <string_view>
#include <utility>

namespace debug::console {

namespace {

template <typename TValue>
constexpr TValue NonZeroLimit(const TValue value) noexcept
{
	return value == 0 ? TValue{ 1 } : value;
}

void SaturatingIncrement(std::size_t& value) noexcept
{
	if (value != (std::numeric_limits<std::size_t>::max)()) ++value;
}

bool IsValidUtf8(const std::string_view value, const bool permitControls) noexcept
{
	for (std::size_t index = 0; index < value.size();) {
		const auto first = static_cast<unsigned char>(value[index]);
		if (first < 0x80U) {
			if (first == 0 || (!permitControls && (first < 0x20U || first == 0x7fU))) return false;
			++index;
			continue;
		}
		std::size_t continuationCount{};
		std::uint32_t codePoint{};
		if (first >= 0xc2U && first <= 0xdfU) { continuationCount = 1; codePoint = first & 0x1fU; }
		else if (first >= 0xe0U && first <= 0xefU) { continuationCount = 2; codePoint = first & 0x0fU; }
		else if (first >= 0xf0U && first <= 0xf4U) { continuationCount = 3; codePoint = first & 0x07U; }
		else return false;
		if (continuationCount >= value.size() - index) return false;
		for (std::size_t offset = 1; offset <= continuationCount; ++offset) {
			const auto continuation = static_cast<unsigned char>(value[index + offset]);
			if ((continuation & 0xc0U) != 0x80U) return false;
			codePoint = (codePoint << 6U) | (continuation & 0x3fU);
		}
		const auto minimum = continuationCount == 1 ? 0x80U : continuationCount == 2 ? 0x800U : 0x10000U;
		if (codePoint < minimum || codePoint > 0x10ffffU || (codePoint >= 0xd800U && codePoint <= 0xdfffU)
			|| (!permitControls && codePoint >= 0x80U && codePoint <= 0x9fU)) return false;
		index += continuationCount + 1;
	}
	return true;
}

bool IsValidBoundedText(const std::string_view value, const std::size_t maximumBytes, const bool permitControls) noexcept
{
	return value.size() <= maximumBytes && IsValidUtf8(value, permitControls);
}

bool IsValidOutputCategory(const EDebugConsoleOutputCategory category) noexcept
{
	switch (category) {
	case EDebugConsoleOutputCategory::Console:
	case EDebugConsoleOutputCategory::Stdout:
	case EDebugConsoleOutputCategory::Stderr:
	case EDebugConsoleOutputCategory::Telemetry:
	case EDebugConsoleOutputCategory::Important:
		return true;
	}
	return false;
}

bool IsValidEvaluationTerminal(const EDebugConsoleEvaluationTerminal terminal) noexcept
{
	switch (terminal) {
	case EDebugConsoleEvaluationTerminal::Completed:
	case EDebugConsoleEvaluationTerminal::Failed:
	case EDebugConsoleEvaluationTerminal::Cancelled:
	case EDebugConsoleEvaluationTerminal::Expired:
		return true;
	}
	return false;
}

bool IsValidNotificationKind(const EDebugConsoleNotificationKind kind) noexcept
{
	switch (kind) {
	case EDebugConsoleNotificationKind::SessionStarted:
	case EDebugConsoleNotificationKind::OutputAppended:
	case EDebugConsoleNotificationKind::ReplSubmitted:
	case EDebugConsoleNotificationKind::EvaluationCompleted:
	case EDebugConsoleNotificationKind::EvaluationFailed:
	case EDebugConsoleNotificationKind::EvaluationCancelled:
	case EDebugConsoleNotificationKind::EvaluationExpired:
	case EDebugConsoleNotificationKind::SessionDisposed:
	case EDebugConsoleNotificationKind::Stopped:
		return true;
	}
	return false;
}

bool IsSequenceAvailable(const std::uint64_t next, const std::uint64_t maximum) noexcept
{
	return next != 0 && next <= maximum;
}

void ConsumeSequence(std::uint64_t& next, const std::uint64_t maximum) noexcept
{
	next = next == maximum ? 0 : next + 1;
}

EDebugConsoleNotificationKind NotificationFor(const EDebugConsoleEvaluationTerminal terminal) noexcept
{
	switch (terminal) {
	case EDebugConsoleEvaluationTerminal::Completed: return EDebugConsoleNotificationKind::EvaluationCompleted;
	case EDebugConsoleEvaluationTerminal::Failed: return EDebugConsoleNotificationKind::EvaluationFailed;
	case EDebugConsoleEvaluationTerminal::Cancelled: return EDebugConsoleNotificationKind::EvaluationCancelled;
	case EDebugConsoleEvaluationTerminal::Expired: return EDebugConsoleNotificationKind::EvaluationExpired;
	}
	return EDebugConsoleNotificationKind::EvaluationCancelled;
}

} // namespace

DebugConsoleLimits DebugConsoleLimits::Normalized() const noexcept
{
	return {
		.maximumTranscriptEntries = NonZeroLimit(maximumTranscriptEntries),
		.maximumHistoryEntries = NonZeroLimit(maximumHistoryEntries),
		.maximumPendingEvaluations = NonZeroLimit(maximumPendingEvaluations),
		.maximumCompletedEvaluations = NonZeroLimit(maximumCompletedEvaluations),
		.maximumPendingNotifications = NonZeroLimit(maximumPendingNotifications),
		.maximumSubscriptions = NonZeroLimit(maximumSubscriptions),
		.maximumOperationIdLength = NonZeroLimit(maximumOperationIdLength),
		.maximumExpressionLength = NonZeroLimit(maximumExpressionLength),
		.maximumOutputTextLength = NonZeroLimit(maximumOutputTextLength),
		.maximumCompletionDetailLength = NonZeroLimit(maximumCompletionDetailLength),
		.maximumEvaluationRequestId = NonZeroLimit(maximumEvaluationRequestId),
		.maximumTranscriptSequence = NonZeroLimit(maximumTranscriptSequence),
		.maximumHistorySequence = NonZeroLimit(maximumHistorySequence),
	};
}

CDebugConsoleModel::CDebugConsoleModel(DebugConsoleLimits limits)
	: m_limits(limits.Normalized())
{
}

CDebugConsoleModel::~CDebugConsoleModel()
{
	// Destruction is a finalization fallback, not a lifecycle notification. An
	// explicit Stop owns terminal listener delivery while its callback targets
	// are still alive; a destructor must never resurrect borrowed callbacks.
	// No public call can race destruction. Disallow re-registration from a
	// captured object's destructor and release those objects outside the lock.
	m_delivery.AbandonListeners();
	try {
		(void)Stop();
	} catch (const std::exception&) {
		// Destruction cannot propagate a synchronization or finalization failure.
	}
}

DebugConsoleModelResult CDebugConsoleModel::SessionStatusLocked(const DebugConsoleSessionGeneration generation) const noexcept
{
	if (generation == 0) return { EDebugConsoleModelStatus::InvalidArgument };
	if (m_stopped) return { EDebugConsoleModelStatus::Stopped };
	if (!m_activeSessionGeneration) return { generation <= m_newestSessionGeneration ? EDebugConsoleModelStatus::SessionDisposed : EDebugConsoleModelStatus::NoActiveSession };
	return generation == *m_activeSessionGeneration ? DebugConsoleModelResult{ EDebugConsoleModelStatus::Accepted }
		: DebugConsoleModelResult{ EDebugConsoleModelStatus::StaleGeneration };
}

bool CDebugConsoleModel::IsValidOperationLocked(const std::string_view operationId, const std::string_view expression) const noexcept
{
	return !operationId.empty() && IsValidBoundedText(operationId, m_limits.maximumOperationIdLength, false)
		&& !expression.empty() && IsValidBoundedText(expression, m_limits.maximumExpressionLength, true);
}

void CDebugConsoleModel::EnqueueLocked(DebugConsoleNotification notification) noexcept
{
	if (!IsValidNotificationKind(notification.kind) || (notification.terminal && !IsValidEvaluationTerminal(*notification.terminal))) {
		m_delivery.RecordDropLocked();
		return;
	}
	m_delivery.EnqueueLocked(std::move(notification), m_limits.maximumPendingNotifications);
}

bool CDebugConsoleModel::TryFinalizeLocked(const PendingEvaluations::iterator pending,
	const EDebugConsoleEvaluationTerminal terminal, const std::string_view detail) noexcept
{
	if (!IsValidEvaluationTerminal(terminal) || !m_activeSessionGeneration) return false;
	const auto requestId = pending->first;
	try {
		// Own the validated detail only at commit. A failed copy or
		// deque growth preserves the pending entry, replay key and old history.
		const auto& [operationId, operation] = *pending->second;
		m_completedEvaluations.emplace_back(operation.generation, requestId, operationId,
			operation.expression, terminal, std::string(detail));
	} catch (const std::exception&) {
		return false;
	}
	m_pendingEvaluations.erase(pending);
	if (m_completedEvaluations.size() > m_limits.maximumCompletedEvaluations) {
		const auto& evicted = m_completedEvaluations.front();
		const auto operation = m_operations.find(evicted.operationId);
		if (operation != m_operations.end() && operation->second.generation == evicted.sessionGeneration
			&& operation->second.requestId == evicted.requestId) {
			m_operations.erase(operation);
		}
		m_completedEvaluations.pop_front();
		SaturatingIncrement(m_droppedCompletedEvaluationCount);
	}
	EnqueueLocked({ .kind = NotificationFor(terminal), .sessionGeneration = *m_activeSessionGeneration, .requestId = requestId, .terminal = terminal });
	return true;
}

bool CDebugConsoleModel::TryCancelPendingLocked(const std::string_view detail) noexcept
{
	while (!m_pendingEvaluations.empty()) {
		if (!TryFinalizeLocked(m_pendingEvaluations.begin(), EDebugConsoleEvaluationTerminal::Cancelled, detail)) return false;
	}
	return true;
}

DebugConsoleModelResult CDebugConsoleModel::StartSession(const DebugConsoleSessionGeneration generation)
{
	if (generation == 0) return { EDebugConsoleModelStatus::InvalidArgument };
	{
		const auto lock = m_delivery.Lock();
		if (m_stopped) return { EDebugConsoleModelStatus::Stopped };
		if (m_activeSessionGeneration) {
			return { *m_activeSessionGeneration == generation ? EDebugConsoleModelStatus::SessionActive : EDebugConsoleModelStatus::StaleGeneration };
		}
		if (generation <= m_newestSessionGeneration) return { EDebugConsoleModelStatus::StaleGeneration };
		m_newestSessionGeneration = generation;
		m_activeSessionGeneration = generation;
		EnqueueLocked({ .kind = EDebugConsoleNotificationKind::SessionStarted, .sessionGeneration = generation });
	}
	m_delivery.Drain();
	return { EDebugConsoleModelStatus::SessionStarted };
}

DebugConsoleModelResult CDebugConsoleModel::AppendOutput(const DebugConsoleSessionGeneration generation,
	const EDebugConsoleOutputCategory category, std::string text)
{
	if (!IsValidOutputCategory(category) || !IsValidBoundedText(text, m_limits.maximumOutputTextLength, true)) return { EDebugConsoleModelStatus::InvalidArgument };
	try {
		{
			const auto lock = m_delivery.Lock();
			auto status = SessionStatusLocked(generation);
			if (status.Status() != EDebugConsoleModelStatus::Accepted) return status;
			if (!IsSequenceAvailable(m_nextTranscriptSequence, m_limits.maximumTranscriptSequence)) return { EDebugConsoleModelStatus::SequenceExhausted };
			// Push before evicting.  An allocation failure leaves the bounded transcript completely unchanged.
			m_transcript.emplace_back(m_nextTranscriptSequence, generation, category, std::move(text));
			if (m_transcript.size() > m_limits.maximumTranscriptEntries) {
				m_transcript.pop_front();
				SaturatingIncrement(m_droppedTranscriptEntryCount);
			}
			ConsumeSequence(m_nextTranscriptSequence, m_limits.maximumTranscriptSequence);
			EnqueueLocked({ .kind = EDebugConsoleNotificationKind::OutputAppended, .sessionGeneration = generation,
				.transcriptSequence = m_transcript.back().sequence });
		}
	} catch (const std::exception&) {
		return { EDebugConsoleModelStatus::ResourceExhausted };
	}
	m_delivery.Drain();
	return { EDebugConsoleModelStatus::Accepted };
}

DebugConsoleModelResult CDebugConsoleModel::SubmitReplInput(const DebugConsoleSessionGeneration generation,
	const std::string_view operationId, const std::string_view expression, const std::optional<std::uint64_t> deadline)
{
	DebugConsoleEvaluationRequestId requestId{};
	try {
		const auto lock = m_delivery.Lock();
		if (!IsValidOperationLocked(operationId, expression)) return { EDebugConsoleModelStatus::InvalidArgument };
		auto status = SessionStatusLocked(generation);
		if (status.Status() != EDebugConsoleModelStatus::Accepted) return status;
		if (const auto existing = m_operations.find(operationId); existing != m_operations.end()) {
			if (existing->second.Matches(generation, expression, deadline)) {
				return { EDebugConsoleModelStatus::Replayed, existing->second.requestId };
			}
			return { EDebugConsoleModelStatus::Conflict };
		}
		if (m_pendingEvaluations.size() == m_limits.maximumPendingEvaluations) {
			return { EDebugConsoleModelStatus::PendingLimitExceeded };
		}
		if (!IsSequenceAvailable(m_nextEvaluationRequestId, m_limits.maximumEvaluationRequestId)
			|| !IsSequenceAvailable(m_nextHistorySequence, m_limits.maximumHistorySequence)) return { EDebugConsoleModelStatus::SequenceExhausted };
		requestId = m_nextEvaluationRequestId;
		const auto historySequence = m_nextHistorySequence;
		// Publish the history entry last. Until then only the two map entries
		// need rollback. No eviction or sequence allocation precedes commit.
		const auto [operation, inserted] = m_operations.try_emplace(std::string(operationId),
			generation, requestId, expression, deadline);
		if (!inserted) return { EDebugConsoleModelStatus::ResourceExhausted };
		auto pending = m_pendingEvaluations.end();
		try {
			const auto indexed = m_pendingEvaluations.emplace(requestId, operation);
			if (!indexed.second) {
				m_operations.erase(operation);
				return { EDebugConsoleModelStatus::ResourceExhausted };
			}
			pending = indexed.first;
			m_history.emplace_back(historySequence, generation, std::string(expression));
		} catch (const std::exception&) {
			if (pending != m_pendingEvaluations.end()) m_pendingEvaluations.erase(pending);
			m_operations.erase(operation);
			return { EDebugConsoleModelStatus::ResourceExhausted };
		}
		if (m_history.size() > m_limits.maximumHistoryEntries) {
			m_history.pop_front();
			SaturatingIncrement(m_droppedHistoryEntryCount);
		}
		ConsumeSequence(m_nextEvaluationRequestId, m_limits.maximumEvaluationRequestId);
		ConsumeSequence(m_nextHistorySequence, m_limits.maximumHistorySequence);
		EnqueueLocked({ .kind = EDebugConsoleNotificationKind::ReplSubmitted, .sessionGeneration = generation, .requestId = requestId });
	} catch (const std::exception&) {
		return { EDebugConsoleModelStatus::ResourceExhausted };
	}
	m_delivery.Drain();
	return { EDebugConsoleModelStatus::Accepted, requestId };
}

DebugConsoleModelResult CDebugConsoleModel::FinalizeEvaluation(const DebugConsoleSessionGeneration generation,
	const DebugConsoleEvaluationRequestId requestId, const EDebugConsoleEvaluationTerminal terminal, const std::string_view detail)
{
	if (!IsValidEvaluationTerminal(terminal) || !IsValidBoundedText(detail, m_limits.maximumCompletionDetailLength, true)) return { EDebugConsoleModelStatus::InvalidArgument };
	{
		const auto lock = m_delivery.Lock();
		auto status = SessionStatusLocked(generation);
		if (status.Status() != EDebugConsoleModelStatus::Accepted) return status;
		const auto evaluation = m_pendingEvaluations.find(requestId);
		if (evaluation == m_pendingEvaluations.end()) {
			const auto completed = std::find_if(m_completedEvaluations.begin(), m_completedEvaluations.end(),
				[requestId](const DebugConsoleCompletedEvaluation& item) { return item.requestId == requestId; });
			return { completed == m_completedEvaluations.end() ? EDebugConsoleModelStatus::UnknownRequest : EDebugConsoleModelStatus::AlreadyTerminal };
		}
		if (!TryFinalizeLocked(evaluation, terminal, detail)) {
			return { EDebugConsoleModelStatus::ResourceExhausted };
		}
	}
	m_delivery.Drain();
	return { EDebugConsoleModelStatus::Accepted, requestId };
}

DebugConsoleModelResult CDebugConsoleModel::CompleteEvaluation(const DebugConsoleSessionGeneration generation,
	const DebugConsoleEvaluationRequestId requestId, const std::string_view detail)
{
	return FinalizeEvaluation(generation, requestId, EDebugConsoleEvaluationTerminal::Completed, detail);
}

DebugConsoleModelResult CDebugConsoleModel::FailEvaluation(const DebugConsoleSessionGeneration generation,
	const DebugConsoleEvaluationRequestId requestId, const std::string_view detail)
{
	return FinalizeEvaluation(generation, requestId, EDebugConsoleEvaluationTerminal::Failed, detail);
}

DebugConsoleModelResult CDebugConsoleModel::CancelEvaluation(const DebugConsoleSessionGeneration generation,
	const DebugConsoleEvaluationRequestId requestId, const std::string_view detail)
{
	return FinalizeEvaluation(generation, requestId, EDebugConsoleEvaluationTerminal::Cancelled, detail);
}

DebugConsoleExpiryResult CDebugConsoleModel::ExpireEvaluations(const DebugConsoleSessionGeneration generation, const std::uint64_t callerSuppliedTime,
	const std::string_view detail)
{
	if (!IsValidBoundedText(detail, m_limits.maximumCompletionDetailLength, true)) return { EDebugConsoleModelStatus::InvalidArgument };
	auto status = EDebugConsoleModelStatus::Accepted;
	std::size_t expiredCount = 0;
	{
		const auto lock = m_delivery.Lock();
		const auto sessionStatus = SessionStatusLocked(generation);
		if (sessionStatus.Status() != EDebugConsoleModelStatus::Accepted) return { sessionStatus.Status() };
		for (auto it = m_pendingEvaluations.begin(); it != m_pendingEvaluations.end();) {
			const auto deadline = it->second->second.deadline;
			if (!deadline || *deadline > callerSuppliedTime) {
				++it;
				continue;
			}
			const auto expired = it++;
			if (!TryFinalizeLocked(expired, EDebugConsoleEvaluationTerminal::Expired, detail)) {
				status = EDebugConsoleModelStatus::ResourceExhausted;
				break;
			}
			++expiredCount;
		}
	}
	m_delivery.Drain();
	return { status, expiredCount };
}

DebugConsoleModelResult CDebugConsoleModel::DisposeSession(const DebugConsoleSessionGeneration generation)
{
	DebugConsoleModelResult result{ EDebugConsoleModelStatus::SessionDisposed };
	{
		const auto lock = m_delivery.Lock();
		auto status = SessionStatusLocked(generation);
		if (status.Status() != EDebugConsoleModelStatus::Accepted) return status;
		if (!TryCancelPendingLocked("session disposed")) {
			// A retry owns the unprocessed suffix in this same generation.
			// Entries already retained remain terminal.
			result = { EDebugConsoleModelStatus::ResourceExhausted };
		} else {
			m_operations.clear();
			m_activeSessionGeneration.reset();
			EnqueueLocked({ .kind = EDebugConsoleNotificationKind::SessionDisposed, .sessionGeneration = generation });
		}
	}
	m_delivery.Drain();
	return result;
}

DebugConsoleModelResult CDebugConsoleModel::Stop()
{
	DebugConsoleModelResult result;
	{
		const auto lock = m_delivery.Lock();
		// Claim the terminal state exactly once. All later callers join the
		// same delivery and observe the original result, including lost state.
		if (!m_stopped) {
			if (m_activeSessionGeneration) {
				if (TryCancelPendingLocked("model stopped")) {
					EnqueueLocked({ .kind = EDebugConsoleNotificationKind::Stopped,
						.sessionGeneration = *m_activeSessionGeneration });
				} else {
					m_pendingEvaluations.clear();
					m_operations.clear();
					m_delivery.RecordDropLocked();
					m_finalStopResult = { EDebugConsoleModelStatus::StoppedWithDroppedState };
				}
				m_activeSessionGeneration.reset();
			}
			m_stopped = true;
			m_delivery.ReleaseAfterDeliveryLocked();
		}
		result = m_finalStopResult;
	}
	if (m_delivery.DrainAndWait()) return { EDebugConsoleModelStatus::StopNotificationDrainDeferred };
	return result;
}

DebugConsoleSnapshot CDebugConsoleModel::Snapshot() const
{
	const auto lock = m_delivery.Lock();
	std::vector<DebugConsolePendingEvaluation> pending;
	pending.reserve(m_pendingEvaluations.size());
	for (const auto& [requestId, entry] : m_pendingEvaluations) {
		const auto& [operationId, operation] = *entry;
		pending.emplace_back(requestId, operationId, operation.expression, operation.deadline);
	}
	return {
		.stopped = m_stopped,
		.activeSessionGeneration = m_activeSessionGeneration,
		.newestSessionGeneration = m_newestSessionGeneration,
		.nextEvaluationRequestId = m_nextEvaluationRequestId,
		.nextTranscriptSequence = m_nextTranscriptSequence,
		.nextHistorySequence = m_nextHistorySequence,
		.droppedTranscriptEntryCount = m_droppedTranscriptEntryCount,
		.droppedHistoryEntryCount = m_droppedHistoryEntryCount,
		.droppedCompletedEvaluationCount = m_droppedCompletedEvaluationCount,
		.droppedNotificationCount = m_delivery.DroppedLocked(),
		.transcript = { m_transcript.begin(), m_transcript.end() },
		.history = { m_history.begin(), m_history.end() },
		.pendingEvaluations = std::move(pending),
		.completedEvaluations = { m_completedEvaluations.begin(), m_completedEvaluations.end() },
	};
}

DebugConsoleSubscription CDebugConsoleModel::Observe(DebugConsoleListener listener)
{
	if (!listener) return {};
	const auto target = std::make_shared<const DebugConsoleListener>(std::move(listener));
	const auto lock = m_delivery.Lock();
	if (m_stopped) return {};
	return m_delivery.ObserveLocked(target, m_limits.maximumSubscriptions);
}

} // namespace debug::console
