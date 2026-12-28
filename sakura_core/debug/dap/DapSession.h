/*! @file
 * @brief Bounded, transport-injected Debug Adapter Protocol session owner.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "debug/dap/DapProtocolCodec.h"

#include "platform/foundation/NotificationDispatch.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace debug::dap {

//! The session owns protocol state, never an adapter process or a native handle.
enum class EDapSessionState : std::uint8_t {
	Idle,
	Running,
	Failed,
	Closed,
	Stopped,
};

//! Terminal outcome remains observable after all pending requests are finalized.
enum class EDapSessionOutcome : std::uint8_t {
	None,
	CodecFailure,
	ProtocolViolation,
	TransportFailure,
	ClosedByCaller,
	StoppedByOwner,
};

enum class EDapSessionStatus : std::uint8_t {
	Started,
	Sent,
	Received,
	Cancelled,
	TimedOut,
	Closed,
	Stopped,
	NotStarted,
	AlreadyStarted,
	InvalidRequest,
	PendingRequestLimitExceeded,
	//! The configured monotonic outbound sequence space has been exhausted; no sequence is reused.
	OutgoingSequenceExhausted,
	//! A bounded state or observer record could not be allocated; the caller may retry or close explicitly.
	ResourceExhausted,
	UnknownRequest,
	TransportFailed,
	CodecFailed,
	ProtocolViolation,
	Terminal,
};

//! The only required adapter integration point. Implementations must not retain the passed view.
class IDapByteTransport {
public:
	virtual ~IDapByteTransport() = default;
	//! Returns false when the bytes were not accepted by the transport.
	virtual bool Send(std::string_view bytes) noexcept = 0;
	//! This is called at most once by a CDapSession terminal transition.
	virtual void Close() noexcept = 0;
};

struct DapSessionRequest final {
	const std::string command;
	const std::optional<std::string> argumentsJson;
	//! Caller-owned monotonic time; no session timer or background polling is created.
	const std::optional<std::uint64_t> deadline;

	[[nodiscard]] bool IsValidFor(const DapProtocolCodecLimits& codec) const noexcept
	{
		return !command.empty() && command.size() <= 1'024
			&& (!argumentsJson || argumentsJson->size() <= codec.maximumBodyBytes);
	}
};

struct DapPendingRequestSnapshot final {
	const std::uint64_t sequence{};
	const std::string command;
	const std::optional<std::uint64_t> deadline;
};

//! Immutable terminal accounting survives notification queue overflow until its bounded history is evicted.
enum class EDapRequestCompletionKind : std::uint8_t {
	Responded,
	Cancelled,
	TimedOut,
	Rejected,
};

struct DapCompletedRequestSnapshot final {
	const std::uint64_t sequence{};
	const std::string command;
	const EDapRequestCompletionKind kind{ EDapRequestCompletionKind::Rejected };
	const EDapSessionOutcome outcome{ EDapSessionOutcome::None };
};

struct DapSessionSnapshot final {
	const EDapSessionState state{ EDapSessionState::Idle };
	const EDapSessionOutcome outcome{ EDapSessionOutcome::None };
	const EDapProtocolCodecError codecError{ EDapProtocolCodecError::None };
	const std::uint64_t nextOutgoingSequence{ 1 };
	const bool transportClosed{};
	//! Saturating count of notifications lost before dispatch, including a
	//! batch whose listener snapshot could not be copied.
	const std::size_t droppedNotificationCount{};
	const std::size_t droppedCompletedRequestCount{};
	const std::vector<DapPendingRequestSnapshot> pendingRequests;
	const std::vector<DapCompletedRequestSnapshot> completedRequests;
	const std::vector<DapEvent> recentEvents;
};

enum class EDapSessionNotificationKind : std::uint8_t {
	RequestSent,
	ResponseReceived,
	ServerRequestReceived,
	EventReceived,
	RequestCancelled,
	RequestTimedOut,
	RequestRejected,
	LateResponseIgnored,
	Failed,
	Closed,
	Stopped,
};

//! Notification values are copies, safe to retain and valid after callbacks return.
class DapSessionNotification final {
public:
	[[nodiscard]] EDapSessionNotificationKind Kind() const noexcept { return m_kind; }
	[[nodiscard]] std::optional<std::uint64_t> RequestSequence() const noexcept { return m_sequence; }
	[[nodiscard]] EDapSessionOutcome Outcome() const noexcept { return m_outcome; }
	[[nodiscard]] EDapProtocolCodecError CodecError() const noexcept { return m_codecError; }
	[[nodiscard]] const DapResponse* Response() const noexcept { return Message<DapResponse>(); }
	[[nodiscard]] const DapRequest* ServerRequest() const noexcept { return Message<DapRequest>(); }
	[[nodiscard]] const DapEvent* Event() const noexcept { return Message<DapEvent>(); }

private:
	friend class CDapSession;
	//! A received envelope has exactly one payload. Derive the sequence from
	//! that envelope before transferring its storage into the delivery queue.
	DapSessionNotification(DapResponse response, bool late) noexcept
		: m_kind(late ? EDapSessionNotificationKind::LateResponseIgnored : EDapSessionNotificationKind::ResponseReceived)
		, m_sequence(response.RequestSequence()), m_message(std::move(response)) {}
	explicit DapSessionNotification(DapRequest request) noexcept
		: m_kind(EDapSessionNotificationKind::ServerRequestReceived)
		, m_sequence(request.Sequence()), m_message(std::move(request)) {}
	explicit DapSessionNotification(DapEvent event) noexcept
		: m_kind(EDapSessionNotificationKind::EventReceived), m_message(std::move(event)) {}
	DapSessionNotification(EDapSessionNotificationKind kind, std::optional<std::uint64_t> sequence,
		EDapSessionOutcome outcome = EDapSessionOutcome::None,
		EDapProtocolCodecError error = EDapProtocolCodecError::None) noexcept
		: m_kind(kind), m_sequence(sequence), m_outcome(outcome), m_codecError(error) {}

	template<class Payload>
	[[nodiscard]] const Payload* Message() const noexcept
	{
		return m_message ? std::get_if<Payload>(&*m_message) : nullptr;
	}

	EDapSessionNotificationKind m_kind;
	std::optional<std::uint64_t> m_sequence;
	std::optional<DapMessage> m_message;
	EDapSessionOutcome m_outcome = EDapSessionOutcome::None;
	EDapProtocolCodecError m_codecError = EDapProtocolCodecError::None;
};

using DapSessionSubscriptionId = std::uint64_t;
using DapSessionListener = std::function<void(const DapSessionNotification&)>;

//! A registration may outlive its provider. Release prevents future snapshots
//! without revoking the delivery already committed to a notification batch.
class IDapSessionSubscription {
public:
	virtual ~IDapSessionSubscription() = default;
};
using DapSessionSubscription = std::unique_ptr<IDapSessionSubscription>;

struct DapSessionLimits final {
	const std::size_t maximumPendingRequests{ 256 };
	const std::size_t maximumCompletedRequests{ 1'024 };
	const std::size_t maximumRecentEvents{ 512 };
	const std::size_t maximumSubscriptions{ 128 };
	const std::size_t maximumPendingNotifications{ 1'024 };
	//! Inclusive maximum allocated outgoing request sequence.  Lower values make exhaustion deterministic in tests.
	const std::uint64_t maximumOutgoingSequence{ std::numeric_limits<std::uint64_t>::max() };
	const DapProtocolCodecLimits codec{};

	//! Zero has always selected the smallest supported bound for session
	//! queues and sequence numbers. The codec owns its own default policy.
	[[nodiscard]] DapSessionLimits Normalized() const noexcept
	{
		const auto positive = [](auto value) { return value ? value : decltype(value){ 1 }; };
		return {
			.maximumPendingRequests = positive(maximumPendingRequests),
			.maximumCompletedRequests = positive(maximumCompletedRequests),
			.maximumRecentEvents = positive(maximumRecentEvents),
			.maximumSubscriptions = positive(maximumSubscriptions),
			.maximumPendingNotifications = positive(maximumPendingNotifications),
			.maximumOutgoingSequence = positive(maximumOutgoingSequence),
			.codec = codec,
		};
	}
};

class DapSessionResult final {
public:
	DapSessionResult(EDapSessionStatus status = EDapSessionStatus::NotStarted,
		std::optional<std::uint64_t> sequence = std::nullopt, bool deferred = false) noexcept
		: m_status(status), m_sequence(sequence), m_deferred(deferred) {}

	[[nodiscard]] EDapSessionStatus Status() const noexcept { return m_status; }
	[[nodiscard]] std::optional<std::uint64_t> RequestSequence() const noexcept { return m_sequence; }
	//! True only when Close/Stop was called by the notification-dispatch thread itself.
	//! That caller owns completion of its current callback, so waiting would deadlock; an external Stop waits for it.
	[[nodiscard]] bool CallbackDrainDeferred() const noexcept { return m_deferred; }

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return m_status == EDapSessionStatus::Started || m_status == EDapSessionStatus::Sent || m_status == EDapSessionStatus::Received
			|| m_status == EDapSessionStatus::Cancelled || m_status == EDapSessionStatus::TimedOut || m_status == EDapSessionStatus::Closed
			|| m_status == EDapSessionStatus::Stopped;
	}

private:
	EDapSessionStatus m_status;
	std::optional<std::uint64_t> m_sequence;
	bool m_deferred;
};

/*! 
 * @brief Thread-safe DAP session with explicit, caller-driven terminal state transitions.
 *
 * `Feed` may be called from a transport receive callback. `Expire` is deliberately
 * caller-driven so the owner controls time and scheduling. Listener callbacks occur
 * outside all session locks and exceptions from listeners are contained.
 */
class CDapSession final {
public:
	explicit CDapSession(IDapByteTransport& transport, DapSessionLimits limits = {});
	~CDapSession();
	CDapSession(const CDapSession&) = delete;
	CDapSession& operator=(const CDapSession&) = delete;

	[[nodiscard]] DapSessionResult Start();
	[[nodiscard]] DapSessionResult SendRequest(const DapSessionRequest& request);
	[[nodiscard]] DapSessionResult Feed(std::string_view bytes);
	[[nodiscard]] DapSessionResult Cancel(std::uint64_t requestSequence);
	//! Finalizes every request whose deadline is no later than callerSuppliedTime.
	[[nodiscard]] std::size_t Expire(std::uint64_t callerSuppliedTime);
	//! A transport owner uses this when its receive/send side reports a terminal error.
	[[nodiscard]] DapSessionResult NotifyTransportFailure();
	//! A callback-originated Close/Stop defers callback-drain completion to its safe outer dispatcher.
	//! Listeners borrow this session and must not destroy it from inside the callback.
	[[nodiscard]] DapSessionResult Close();
	[[nodiscard]] DapSessionResult Stop();

	[[nodiscard]] DapSessionSnapshot Snapshot() const;
	//! Keep the returned registration for as long as notifications are wanted.
	[[nodiscard]] DapSessionSubscription Observe(DapSessionListener listener);

private:
	class PendingRequest final {
	public:
		explicit PendingRequest(const DapSessionRequest& request) : m_command(request.command), m_deadline(request.deadline) {}
		[[nodiscard]] const std::string& Command() const noexcept { return m_command; }
		[[nodiscard]] bool Expired(std::uint64_t now) const noexcept { return m_deadline && *m_deadline <= now; }
		[[nodiscard]] DapPendingRequestSnapshot Snapshot(std::uint64_t sequence) const
		{
			return { sequence, m_command, m_deadline };
		}

	private:
		std::string m_command;
		std::optional<std::uint64_t> m_deadline;
	};

	[[nodiscard]] bool IsRunningLocked() const noexcept;
	[[nodiscard]] DapSessionResult TerminalResultLocked(std::optional<std::uint64_t> sequence = std::nullopt) const noexcept;
	void EnqueueLocked(DapSessionNotification notification) noexcept;
	using RequestMap = std::map<std::uint64_t, PendingRequest>;
	//! Consume a request exactly once. Retained cancellation and expiry records
	//! transfer their map node to late-response matching.
	void CompleteRequestLocked(RequestMap::iterator request, EDapRequestCompletionKind kind,
		EDapSessionOutcome outcome = EDapSessionOutcome::None) noexcept;
	void FinalizePendingLocked(EDapSessionOutcome outcome) noexcept;
	//! The caller owns the transport and delivery locks. A true result obliges
	//! it to close the transport after releasing delivery and before draining.
	[[nodiscard]] bool FailAndClaimCloseLocked(EDapSessionOutcome outcome,
		EDapProtocolCodecError codecError = EDapProtocolCodecError::None) noexcept;
	[[nodiscard]] bool MarkTransportCloseNeededLocked() noexcept;
	void CloseTransportIfNeeded(bool closeNeeded) noexcept;
	//! Never wait for a callback while holding the transport lock.
	[[nodiscard]] bool WaitForNotificationDrain() noexcept;
	static void SaturatingIncrement(std::size_t& value) noexcept;

	IDapByteTransport& m_transport;
	const DapSessionLimits m_limits;
	// Serializes the final Running check, physical Send, terminal transition,
	// and physical Close. Recursive ownership permits a transport callback to
	// close the session synchronously from inside Send without deadlocking.
	std::recursive_mutex m_transportLifecycleMutex;
	platform::foundation::NotificationDispatch<DapSessionSubscriptionId, DapSessionNotification,
		DapSessionListener, IDapSessionSubscription> m_delivery;
	CDapProtocolCodec m_codec;
	EDapSessionState m_state{ EDapSessionState::Idle };
	EDapSessionOutcome m_outcome{ EDapSessionOutcome::None };
	EDapProtocolCodecError m_codecError{ EDapProtocolCodecError::None };
	std::uint64_t m_nextOutgoingSequence{ 1 };
	RequestMap m_pendingRequests;
	std::deque<DapEvent> m_recentEvents;
	std::deque<DapCompletedRequestSnapshot> m_completedRequests;
	//! Only caller-cancelled/timed-out request IDs are temporarily tolerated if their adapter response races the caller.
	RequestMap m_lateResponseTombstones;
	bool m_transportClosed{};
	std::size_t m_droppedCompletedRequestCount{};
};

} // namespace debug::dap
