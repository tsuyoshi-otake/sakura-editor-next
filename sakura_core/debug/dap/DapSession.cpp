/*! @file @brief Bounded, transport-injected Debug Adapter Protocol session owner. */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"

#include "debug/dap/DapSession.h"

#include <algorithm>
#include <exception>
#include <limits>
#include <system_error>
#include <utility>

namespace debug::dap {

CDapSession::CDapSession(IDapByteTransport& transport, DapSessionLimits limits)
	: m_transport(transport)
	, m_limits(limits.Normalized())
	, m_codec(m_limits.codec)
{
}

CDapSession::~CDapSession()
{
	// Destruction is a finalization fallback, not a lifecycle notification. An
	// explicit Stop owns terminal listener delivery while its callback targets
	// are still alive; a destructor must never resurrect borrowed callbacks.
	// No public call can race destruction. Disallow re-registration from a
	// captured object's destructor and release those objects outside the lock.
	m_delivery.AbandonListeners();
	(void)Stop();
}

bool CDapSession::IsRunningLocked() const noexcept
{
	return m_state == EDapSessionState::Running;
}

DapSessionResult CDapSession::TerminalResultLocked(std::optional<std::uint64_t> sequence) const noexcept
{
	if (m_state == EDapSessionState::Stopped) return { EDapSessionStatus::Stopped, sequence };
	if (m_state == EDapSessionState::Closed) return { EDapSessionStatus::Closed, sequence };
	if (m_state == EDapSessionState::Failed) {
		if (m_outcome == EDapSessionOutcome::CodecFailure) return { EDapSessionStatus::CodecFailed, sequence };
		if (m_outcome == EDapSessionOutcome::TransportFailure) return { EDapSessionStatus::TransportFailed, sequence };
		return { EDapSessionStatus::ProtocolViolation, sequence };
	}
	return { EDapSessionStatus::NotStarted, sequence };
}

void CDapSession::EnqueueLocked(DapSessionNotification notification) noexcept
{
	m_delivery.EnqueueLocked(std::move(notification), m_limits.maximumPendingNotifications);
}

void CDapSession::CompleteRequestLocked(const RequestMap::iterator pending,
	const EDapRequestCompletionKind kind, const EDapSessionOutcome outcome) noexcept
{
	// No later response, retry or close can claim this request again, even
	// if retaining the completion record fails.
	auto request = m_pendingRequests.extract(pending);
	try {
		if (m_completedRequests.size() == m_limits.maximumCompletedRequests) {
			const auto& evicted = m_completedRequests.front();
			if (evicted.kind == EDapRequestCompletionKind::Cancelled || evicted.kind == EDapRequestCompletionKind::TimedOut) {
				m_lateResponseTombstones.erase(evicted.sequence);
			}
			m_completedRequests.pop_front();
			SaturatingIncrement(m_droppedCompletedRequestCount);
		}
		m_completedRequests.emplace_back(request.key(), request.mapped().Command(), kind, outcome);
	} catch (const std::exception&) {
		SaturatingIncrement(m_droppedCompletedRequestCount);
		return;
	}
	if (kind == EDapRequestCompletionKind::Cancelled || kind == EDapRequestCompletionKind::TimedOut) {
		// Reuse the unique sequence and its command without another allocation.
		// The match expires with this history entry or the first matching reply.
		m_lateResponseTombstones.insert(std::move(request));
	}
}

void CDapSession::SaturatingIncrement(std::size_t& value) noexcept
{
	if (value != std::numeric_limits<std::size_t>::max()) ++value;
}

void CDapSession::FinalizePendingLocked(const EDapSessionOutcome outcome) noexcept
{
	while (!m_pendingRequests.empty()) {
		const auto pending = m_pendingRequests.begin();
		const auto sequence = pending->first;
		CompleteRequestLocked(pending, EDapRequestCompletionKind::Rejected, outcome);
		EnqueueLocked({ EDapSessionNotificationKind::RequestRejected, sequence, outcome, m_codecError });
	}
}

bool CDapSession::FailAndClaimCloseLocked(const EDapSessionOutcome outcome, const EDapProtocolCodecError codecError) noexcept
{
	if (!IsRunningLocked()) return false;
	m_state = EDapSessionState::Failed;
	m_outcome = outcome;
	m_codecError = codecError;
	FinalizePendingLocked(outcome);
	EnqueueLocked({ EDapSessionNotificationKind::Failed, std::nullopt, outcome, codecError });
	return MarkTransportCloseNeededLocked();
}

bool CDapSession::MarkTransportCloseNeededLocked() noexcept
{
	if (m_transportClosed) return false;
	m_transportClosed = true;
	return true;
}

void CDapSession::CloseTransportIfNeeded(const bool closeNeeded) noexcept
{
	if (closeNeeded) {
		std::lock_guard transportLock(m_transportLifecycleMutex);
		m_transport.Close();
	}
}

bool CDapSession::WaitForNotificationDrain() noexcept
{
	try {
		return m_delivery.DrainAndWait();
	} catch (const std::system_error&) {
		// A failed OS wait cannot certify that listener delivery completed.
		// Keep the terminal transport result and report deferred cleanup.
		return true;
	}
}

DapSessionResult CDapSession::Start()
{
	{
		const auto lock = m_delivery.Lock();
		if (m_state == EDapSessionState::Idle) {
			m_state = EDapSessionState::Running;
			return { EDapSessionStatus::Started };
		}
		if (m_state == EDapSessionState::Running) return { EDapSessionStatus::AlreadyStarted };
		return TerminalResultLocked();
	}
}

DapSessionResult CDapSession::SendRequest(const DapSessionRequest& request)
{
	if (!request.IsValidFor(m_limits.codec)) {
		return { EDapSessionStatus::InvalidRequest };
	}

	std::optional<DapMessage> outbound;
	{
		const auto lock = m_delivery.Lock();
		if (!IsRunningLocked()) return TerminalResultLocked();
		if (m_nextOutgoingSequence == 0 || m_nextOutgoingSequence > m_limits.maximumOutgoingSequence) {
			return { EDapSessionStatus::OutgoingSequenceExhausted };
		}
		if (m_pendingRequests.size() >= m_limits.maximumPendingRequests) return { EDapSessionStatus::PendingRequestLimitExceeded };
		try {
			outbound.emplace(std::in_place_type<DapRequest>, m_nextOutgoingSequence, request.command, request.argumentsJson);
			if (!m_pendingRequests.try_emplace(m_nextOutgoingSequence, request).second) {
				return { EDapSessionStatus::ResourceExhausted };
			}
			if (m_nextOutgoingSequence == m_limits.maximumOutgoingSequence) m_nextOutgoingSequence = 0;
			else ++m_nextOutgoingSequence;
		} catch (const std::exception&) {
			return { EDapSessionStatus::ResourceExhausted };
		}
	}

	const auto sequence = std::get<DapRequest>(*outbound).Sequence();
	std::string frame;
	DapProtocolCodecResult encoded;
	{
		const auto lock = m_delivery.Lock();
		if (!IsRunningLocked()) {
			return TerminalResultLocked(sequence);
		}
		try {
			encoded = m_codec.Encode(*outbound, frame);
		} catch (const std::exception&) {
			// A sequence is already reserved. Route an encoding exception through
			// the same terminal transition and close as a rejected frame.
			encoded = DapProtocolCodecResult::Failed(EDapProtocolCodecError::InvalidJson);
		}
	}
	if (!encoded.Succeeded()) {
		DapSessionResult failure{ EDapSessionStatus::CodecFailed, sequence };
		{
			std::lock_guard transportLock(m_transportLifecycleMutex);
			bool closeNeeded = false;
			{
				const auto lock = m_delivery.Lock();
				if (IsRunningLocked()) {
					closeNeeded = FailAndClaimCloseLocked(EDapSessionOutcome::CodecFailure, encoded.Error());
				} else {
					failure = TerminalResultLocked(sequence);
				}
			}
			CloseTransportIfNeeded(closeNeeded);
		}
		m_delivery.Drain();
		return failure;
	}

	DapSessionResult sendResult{ EDapSessionStatus::Sent, sequence };
	{
		std::lock_guard transportLock(m_transportLifecycleMutex);
		{
			const auto lock = m_delivery.Lock();
			if (!IsRunningLocked()) {
				return TerminalResultLocked(sequence);
			}
		}

		// IDapByteTransport::Send is noexcept and reports rejection with false.
		if (!m_transport.Send(frame)) {
			bool closeNeeded = false;
			sendResult = { EDapSessionStatus::TransportFailed, sequence };
			{
				const auto lock = m_delivery.Lock();
				if (IsRunningLocked()) {
					closeNeeded = FailAndClaimCloseLocked(EDapSessionOutcome::TransportFailure);
				} else {
					sendResult = TerminalResultLocked(sequence);
				}
			}
			CloseTransportIfNeeded(closeNeeded);
		} else {
			const auto lock = m_delivery.Lock();
			if (!IsRunningLocked()) {
				sendResult = TerminalResultLocked(sequence);
			} else {
				EnqueueLocked({ EDapSessionNotificationKind::RequestSent, sequence });
			}
		}
	}
	m_delivery.Drain();
	return sendResult;
}

DapSessionResult CDapSession::Feed(const std::string_view bytes)
{
	DapSessionResult result{ EDapSessionStatus::Received };
	{
		// Release the decoded frame storage outside both locks and before
		// a listener can synchronously feed another batch.
		std::vector<DapMessage> messages;
		std::lock_guard transportLock(m_transportLifecycleMutex);
		bool closeNeeded = false;
		auto deliveryLock = m_delivery.Lock();
		if (!IsRunningLocked()) return TerminalResultLocked();
		const auto fed = m_codec.Feed(bytes, messages);
		if (!fed.Succeeded()) {
			closeNeeded = FailAndClaimCloseLocked(EDapSessionOutcome::CodecFailure, fed.Error());
			result = { EDapSessionStatus::CodecFailed };
		} else {
			for (auto& message : messages) {
				if (auto* response = std::get_if<DapResponse>(&message)) {
					const auto found = m_pendingRequests.find(response->RequestSequence());
					if (found == m_pendingRequests.end()) {
						const auto retired = m_lateResponseTombstones.find(response->RequestSequence());
						if (retired != m_lateResponseTombstones.end() && retired->second.Command() == response->Command()) {
							m_lateResponseTombstones.erase(retired);
							EnqueueLocked(DapSessionNotification(std::move(*response), true));
							continue;
						}
					}
					if (found == m_pendingRequests.end() || found->second.Command() != response->Command()) {
						closeNeeded = FailAndClaimCloseLocked(EDapSessionOutcome::ProtocolViolation);
						result = { EDapSessionStatus::ProtocolViolation };
						break;
					}
					CompleteRequestLocked(found, EDapRequestCompletionKind::Responded);
					EnqueueLocked(DapSessionNotification(std::move(*response), false));
				} else if (auto* request = std::get_if<DapRequest>(&message)) {
					EnqueueLocked(DapSessionNotification(std::move(*request)));
				} else {
					auto& event = std::get<DapEvent>(message);
					if (m_recentEvents.size() == m_limits.maximumRecentEvents) m_recentEvents.pop_front();
					m_recentEvents.emplace_back(event);
					EnqueueLocked(DapSessionNotification(std::move(event)));
				}
			}
		}
		// Transport Close may reenter the session. Keep transport serialization
		// through Close while allowing a callback to acquire the delivery lock.
		deliveryLock.unlock();
		CloseTransportIfNeeded(closeNeeded);
	}
	m_delivery.Drain();
	return result;
}

DapSessionResult CDapSession::Cancel(const std::uint64_t requestSequence)
{
	{
		const auto lock = m_delivery.Lock();
		if (!IsRunningLocked()) return TerminalResultLocked();
		const auto found = m_pendingRequests.find(requestSequence);
		if (found == m_pendingRequests.end()) return { EDapSessionStatus::UnknownRequest, requestSequence };
		CompleteRequestLocked(found, EDapRequestCompletionKind::Cancelled);
		EnqueueLocked({ EDapSessionNotificationKind::RequestCancelled, requestSequence });
	}
	m_delivery.Drain();
	return { EDapSessionStatus::Cancelled, requestSequence };
}

std::size_t CDapSession::Expire(const std::uint64_t callerSuppliedTime)
{
	std::size_t expired = 0;
	{
		const auto lock = m_delivery.Lock();
		if (!IsRunningLocked()) return 0;
		for (auto it = m_pendingRequests.begin(); it != m_pendingRequests.end();) {
			if (it->second.Expired(callerSuppliedTime)) {
				const auto sequence = it->first;
				const auto pending = it++;
				CompleteRequestLocked(pending, EDapRequestCompletionKind::TimedOut);
				EnqueueLocked({ EDapSessionNotificationKind::RequestTimedOut, sequence });
				++expired;
			} else ++it;
		}
	}
	m_delivery.Drain();
	return expired;
}

DapSessionResult CDapSession::NotifyTransportFailure()
{
	{
		std::lock_guard transportLock(m_transportLifecycleMutex);
		bool closeNeeded;
		{
			const auto lock = m_delivery.Lock();
			if (!IsRunningLocked()) return TerminalResultLocked();
			closeNeeded = FailAndClaimCloseLocked(EDapSessionOutcome::TransportFailure);
		}
		CloseTransportIfNeeded(closeNeeded);
	}
	m_delivery.Drain();
	return { EDapSessionStatus::TransportFailed };
}

DapSessionResult CDapSession::Close()
{
	DapSessionResult result{ EDapSessionStatus::Closed };
	{
		std::lock_guard transportLock(m_transportLifecycleMutex);
		bool closeNeeded = false;
		{
			const auto lock = m_delivery.Lock();
			if (!IsRunningLocked()) {
				result = TerminalResultLocked();
			} else {
				m_state = EDapSessionState::Closed;
				m_outcome = EDapSessionOutcome::ClosedByCaller;
				m_codec.Stop();
				FinalizePendingLocked(m_outcome);
				EnqueueLocked({ EDapSessionNotificationKind::Closed, std::nullopt, m_outcome });
				closeNeeded = MarkTransportCloseNeededLocked();
			}
		}
		CloseTransportIfNeeded(closeNeeded);
	}
	return { result.Status(), result.RequestSequence(), WaitForNotificationDrain() };
}

DapSessionResult CDapSession::Stop()
{
	{
		std::lock_guard transportLock(m_transportLifecycleMutex);
		bool closeNeeded = false;
		{
			const auto lock = m_delivery.Lock();
			if (m_state != EDapSessionState::Stopped) {
				m_state = EDapSessionState::Stopped;
				m_outcome = EDapSessionOutcome::StoppedByOwner;
				m_codec.Stop();
				FinalizePendingLocked(m_outcome);
				EnqueueLocked({ EDapSessionNotificationKind::Stopped, std::nullopt, m_outcome });
				m_delivery.ReleaseAfterDeliveryLocked();
				closeNeeded = MarkTransportCloseNeededLocked();
			}
		}
		CloseTransportIfNeeded(closeNeeded);
	}
	return { EDapSessionStatus::Stopped, std::nullopt, WaitForNotificationDrain() };
}

DapSessionSnapshot CDapSession::Snapshot() const
{
	const auto lock = m_delivery.Lock();
	std::vector<DapPendingRequestSnapshot> pending;
	pending.reserve(m_pendingRequests.size());
	for (const auto& [sequence, request] : m_pendingRequests) pending.push_back(request.Snapshot(sequence));
	return {
		.state = m_state, .outcome = m_outcome, .codecError = m_codecError, .nextOutgoingSequence = m_nextOutgoingSequence,
		.transportClosed = m_transportClosed, .droppedNotificationCount = m_delivery.DroppedLocked(),
		.droppedCompletedRequestCount = m_droppedCompletedRequestCount,
		.pendingRequests = std::move(pending),
		.completedRequests = { m_completedRequests.begin(), m_completedRequests.end() },
		.recentEvents = { m_recentEvents.begin(), m_recentEvents.end() },
	};
}

DapSessionSubscription CDapSession::Observe(DapSessionListener listener)
{
	if (!listener) return {};
	const auto target = std::make_shared<const DapSessionListener>(std::move(listener));
	const auto lock = m_delivery.Lock();
	if (!IsRunningLocked()) return {};
	return m_delivery.ObserveLocked(target, m_limits.maximumSubscriptions);
}

} // namespace debug::dap
