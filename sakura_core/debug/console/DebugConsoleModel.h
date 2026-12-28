/*! @file
 * @brief Bounded, transport-free state model for a Debug Console.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "platform/foundation/NotificationDispatch.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace debug::console {

using DebugConsoleSessionGeneration = std::uint64_t;
using DebugConsoleEvaluationRequestId = std::uint64_t;
using DebugConsoleSubscriptionId = std::uint64_t;

//! Matches the stable output channels exposed by VS Code's Debug Console without importing DAP types.
enum class EDebugConsoleOutputCategory : std::uint8_t {
	Console,
	Stdout,
	Stderr,
	Telemetry,
	Important,
};

enum class EDebugConsoleEvaluationTerminal : std::uint8_t {
	Completed,
	Failed,
	Cancelled,
	Expired,
};

enum class EDebugConsoleModelStatus : std::uint8_t {
	SessionStarted,
	Accepted,
	Replayed,
	Conflict,
	InvalidArgument,
	StaleGeneration,
	NoActiveSession,
	SessionActive,
	SessionDisposed,
	Stopped,
	PendingLimitExceeded,
	UnknownRequest,
	AlreadyTerminal,
	SubscriptionLimitExceeded,
	SequenceExhausted,
	ResourceExhausted,
	StopNotificationDrainDeferred,
	StoppedWithDroppedState,
};

struct DebugConsoleOutput final {
	const std::uint64_t sequence{};
	const DebugConsoleSessionGeneration sessionGeneration{};
	const EDebugConsoleOutputCategory category{ EDebugConsoleOutputCategory::Console };
	const std::string text;
};

struct DebugConsoleReplHistoryEntry final {
	const std::uint64_t sequence{};
	const DebugConsoleSessionGeneration sessionGeneration{};
	const std::string expression;
};

struct DebugConsolePendingEvaluation final {
	const DebugConsoleEvaluationRequestId requestId{};
	const std::string operationId;
	const std::string expression;
	const std::optional<std::uint64_t> deadline;
};

struct DebugConsoleCompletedEvaluation final {
	const DebugConsoleSessionGeneration sessionGeneration{};
	const DebugConsoleEvaluationRequestId requestId{};
	const std::string operationId;
	const std::string expression;
	const EDebugConsoleEvaluationTerminal terminal{ EDebugConsoleEvaluationTerminal::Cancelled };
	const std::string detail;
};

enum class EDebugConsoleNotificationKind : std::uint8_t {
	SessionStarted,
	OutputAppended,
	ReplSubmitted,
	EvaluationCompleted,
	EvaluationFailed,
	EvaluationCancelled,
	EvaluationExpired,
	SessionDisposed,
	Stopped,
};

//! Values are copied before delivery and callbacks run outside the model mutex.
struct DebugConsoleNotification final {
	const EDebugConsoleNotificationKind kind{ EDebugConsoleNotificationKind::SessionStarted };
	const DebugConsoleSessionGeneration sessionGeneration{};
	const std::optional<DebugConsoleEvaluationRequestId> requestId;
	const std::optional<std::uint64_t> transcriptSequence;
	const std::optional<EDebugConsoleEvaluationTerminal> terminal;
};

using DebugConsoleListener = std::function<void(const DebugConsoleNotification&)>;

//! A registration may outlive its provider. Release prevents future snapshots
//! without revoking the delivery already committed to a notification batch.
class IDebugConsoleSubscription {
public:
	virtual ~IDebugConsoleSubscription() = default;
};
using DebugConsoleSubscription = std::unique_ptr<IDebugConsoleSubscription>;

struct DebugConsoleLimits final {
	const std::size_t maximumTranscriptEntries{ 2'048 };
	const std::size_t maximumHistoryEntries{ 512 };
	const std::size_t maximumPendingEvaluations{ 256 };
	const std::size_t maximumCompletedEvaluations{ 1'024 };
	const std::size_t maximumPendingNotifications{ 1'024 };
	const std::size_t maximumSubscriptions{ 128 };
	const std::size_t maximumOperationIdLength{ 256 };
	const std::size_t maximumExpressionLength{ 16'384 };
	const std::size_t maximumOutputTextLength{ 65'536 };
	const std::size_t maximumCompletionDetailLength{ 16'384 };
	//! Testable ceilings for monotonic identifiers.  A value of zero is normalized to one.
	const std::uint64_t maximumEvaluationRequestId{ (std::numeric_limits<std::uint64_t>::max)() };
	const std::uint64_t maximumTranscriptSequence{ (std::numeric_limits<std::uint64_t>::max)() };
	const std::uint64_t maximumHistorySequence{ (std::numeric_limits<std::uint64_t>::max)() };

	[[nodiscard]] DebugConsoleLimits Normalized() const noexcept;
};

class DebugConsoleModelResult final {
public:
	DebugConsoleModelResult(EDebugConsoleModelStatus status = EDebugConsoleModelStatus::InvalidArgument,
		std::optional<DebugConsoleEvaluationRequestId> request = std::nullopt) noexcept
		: m_status(status), m_requestId(request) {}

	[[nodiscard]] EDebugConsoleModelStatus Status() const noexcept { return m_status; }
	[[nodiscard]] std::optional<DebugConsoleEvaluationRequestId> RequestId() const noexcept { return m_requestId; }
	[[nodiscard]] bool Succeeded() const noexcept
	{
		return m_status == EDebugConsoleModelStatus::SessionStarted || m_status == EDebugConsoleModelStatus::Accepted
			|| m_status == EDebugConsoleModelStatus::Replayed || m_status == EDebugConsoleModelStatus::SessionDisposed
			|| m_status == EDebugConsoleModelStatus::Stopped || m_status == EDebugConsoleModelStatus::StopNotificationDrainDeferred
			|| m_status == EDebugConsoleModelStatus::StoppedWithDroppedState;
	}

private:
	EDebugConsoleModelStatus m_status;
	std::optional<DebugConsoleEvaluationRequestId> m_requestId;
};

//! Expiry can make bounded partial progress; the snapshot exposes every evaluation still pending after a failure.
class DebugConsoleExpiryResult final {
public:
	DebugConsoleExpiryResult(EDebugConsoleModelStatus status, std::size_t expired = 0) noexcept
		: m_status(status), m_expired(expired) {}
	[[nodiscard]] EDebugConsoleModelStatus Status() const noexcept { return m_status; }
	[[nodiscard]] std::size_t ExpiredCount() const noexcept { return m_expired; }

private:
	EDebugConsoleModelStatus m_status;
	std::size_t m_expired;
};

struct DebugConsoleSnapshot final {
	const bool stopped{};
	const std::optional<DebugConsoleSessionGeneration> activeSessionGeneration;
	const DebugConsoleSessionGeneration newestSessionGeneration{};
	const DebugConsoleEvaluationRequestId nextEvaluationRequestId{ 1 };
	const std::uint64_t nextTranscriptSequence{ 1 };
	const std::uint64_t nextHistorySequence{ 1 };
	const std::size_t droppedTranscriptEntryCount{};
	const std::size_t droppedHistoryEntryCount{};
	const std::size_t droppedCompletedEvaluationCount{};
	const std::size_t droppedNotificationCount{};
	const std::vector<DebugConsoleOutput> transcript;
	const std::vector<DebugConsoleReplHistoryEntry> history;
	const std::vector<DebugConsolePendingEvaluation> pendingEvaluations;
	const std::vector<DebugConsoleCompletedEvaluation> completedEvaluations;
};

/*! 
 * @brief A deterministic Debug Console state model; it never creates a transport, thread, process, or UI object.
 *
 * Session generation is an ownership fence.  Every session-scoped mutation must present the current
 * generation.  An integration adapter owns forwarding accepted evaluation requests and routing the
 * terminal calls back to this class.
 */
class CDebugConsoleModel final {
public:
	explicit CDebugConsoleModel(DebugConsoleLimits limits = {});
	~CDebugConsoleModel();
	CDebugConsoleModel(const CDebugConsoleModel&) = delete;
	CDebugConsoleModel& operator=(const CDebugConsoleModel&) = delete;

	[[nodiscard]] DebugConsoleModelResult StartSession(DebugConsoleSessionGeneration generation);
	[[nodiscard]] DebugConsoleModelResult AppendOutput(DebugConsoleSessionGeneration generation, EDebugConsoleOutputCategory category,
		std::string text);
	//! Input and terminal text is borrowed only for this call. Validation and
	//! replay detection precede storage allocation. Accepted requests retain
	//! owned strings. Replay requires an identical session, input and deadline.
	[[nodiscard]] DebugConsoleModelResult SubmitReplInput(DebugConsoleSessionGeneration generation,
		const std::string_view operationId, const std::string_view expression,
		const std::optional<std::uint64_t> deadline = std::nullopt);
	[[nodiscard]] DebugConsoleModelResult CompleteEvaluation(DebugConsoleSessionGeneration generation, DebugConsoleEvaluationRequestId requestId,
		const std::string_view detail = {});
	[[nodiscard]] DebugConsoleModelResult FailEvaluation(DebugConsoleSessionGeneration generation, DebugConsoleEvaluationRequestId requestId,
		const std::string_view detail);
	[[nodiscard]] DebugConsoleModelResult CancelEvaluation(DebugConsoleSessionGeneration generation, DebugConsoleEvaluationRequestId requestId,
		const std::string_view detail = {});
	//! Finalizes pending evaluations whose deadline is no later than callerSuppliedTime, reporting partial resource failure explicitly.
	[[nodiscard]] DebugConsoleExpiryResult ExpireEvaluations(DebugConsoleSessionGeneration generation, std::uint64_t callerSuppliedTime,
		const std::string_view detail = "expired");
	//! Cancels every pending evaluation in the supplied generation and releases the active session.
	[[nodiscard]] DebugConsoleModelResult DisposeSession(DebugConsoleSessionGeneration generation);
	/*! @brief Globally finalizes the model.
	 *
	 * A call from a notification callback returns @c StopNotificationDrainDeferred: the current notification
	 * dispatcher owns the remaining final delivery and listener cleanup.  A call from any other thread waits
	 * until a callback already in progress has returned, so that thread never observes Stop complete while a
	 * callback is still using the model.  This is explicit because destruction is not a user-visible lifecycle event.
	 *
	 * The owner must keep this object alive until every public call and notification callback has returned.
	 * In particular, a listener must never destroy this model from its callback: callbacks borrow the model's
	 * lifetime and self-destruction would be use-after-free.  Arrange disposal on an owning dispatcher after Stop.
	 */
	[[nodiscard]] DebugConsoleModelResult Stop();

	[[nodiscard]] DebugConsoleSnapshot Snapshot() const;
	//! Keep the returned registration for as long as notifications are wanted.
	[[nodiscard]] DebugConsoleSubscription Observe(DebugConsoleListener listener);

private:
	struct OperationRecord final {
		OperationRecord(DebugConsoleSessionGeneration session, DebugConsoleEvaluationRequestId request,
			std::string_view input, std::optional<std::uint64_t> expires)
			: generation(session), requestId(request), expression(input), deadline(expires) {}

		const DebugConsoleSessionGeneration generation;
		const DebugConsoleEvaluationRequestId requestId;
		const std::string expression;
		const std::optional<std::uint64_t> deadline;

		[[nodiscard]] bool Matches(DebugConsoleSessionGeneration candidate, std::string_view input,
			std::optional<std::uint64_t> expires) const noexcept
		{
			return generation == candidate && expression == input && deadline == expires;
		}
	};
	using Operations = std::map<std::string, OperationRecord, std::less<>>;
	// The replay ledger owns each submitted expression. Pending requests retain
	// stable iterators until completion commits. Only completed entries can be
	// evicted, and a terminal clear releases the pending index first.
	using PendingEvaluations = std::map<DebugConsoleEvaluationRequestId, Operations::const_iterator>;

	[[nodiscard]] DebugConsoleModelResult SessionStatusLocked(DebugConsoleSessionGeneration generation) const noexcept;
	[[nodiscard]] bool IsValidOperationLocked(std::string_view operationId, std::string_view expression) const noexcept;
	void EnqueueLocked(DebugConsoleNotification notification) noexcept;
	//! Consume a pending entry only after its durable completion can be retained.
	[[nodiscard]] bool TryFinalizeLocked(PendingEvaluations::iterator pending,
		EDebugConsoleEvaluationTerminal terminal, std::string_view detail) noexcept;
	[[nodiscard]] DebugConsoleModelResult FinalizeEvaluation(DebugConsoleSessionGeneration generation,
		DebugConsoleEvaluationRequestId requestId, EDebugConsoleEvaluationTerminal terminal, const std::string_view detail);
	[[nodiscard]] bool TryCancelPendingLocked(std::string_view detail) noexcept;

	const DebugConsoleLimits m_limits;
	platform::foundation::NotificationDispatch<DebugConsoleSubscriptionId, DebugConsoleNotification,
		DebugConsoleListener, IDebugConsoleSubscription> m_delivery;
	bool m_stopped{};
	std::optional<DebugConsoleSessionGeneration> m_activeSessionGeneration;
	DebugConsoleSessionGeneration m_newestSessionGeneration{};
	DebugConsoleEvaluationRequestId m_nextEvaluationRequestId{ 1 };
	std::uint64_t m_nextTranscriptSequence{ 1 };
	std::uint64_t m_nextHistorySequence{ 1 };
	Operations m_operations;
	PendingEvaluations m_pendingEvaluations;
	std::deque<DebugConsoleCompletedEvaluation> m_completedEvaluations;
	std::deque<DebugConsoleOutput> m_transcript;
	std::deque<DebugConsoleReplHistoryEntry> m_history;
	DebugConsoleModelResult m_finalStopResult{ EDebugConsoleModelStatus::Stopped };
	std::size_t m_droppedTranscriptEntryCount{};
	std::size_t m_droppedHistoryEntryCount{};
	std::size_t m_droppedCompletedEvaluationCount{};
};

} // namespace debug::console
