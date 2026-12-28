/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "platform/foundation/ListenerRegistry.h"
#include "workbench/output/IOutputService.h"

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

namespace workbench::output {

/*!
	@brief Provider-neutral advisory notification lifetime and delivery boundary.

	The owner supplies its model mutex and drain condition variable.  Methods
	whose name ends in `Locked` require that mutex to be held by the caller;
	`Drain`, `Observe`, and `WaitForDrain` acquire it as needed.
	The dispatcher deliberately owns no model state and never calls a listener
	while the owner mutex is held.  `StopLocked` closes the advisory boundary,
	clears queued work and listeners, and leaves an already-running callback to
	finish.  The provider remains responsible for its own terminal state and for
	combining this drain with any other callback source it owns.
*/
class OutputServiceNotificationDispatcher final {
	using ListenerRegistry = platform::foundation::ListenerRegistry<
		OutputServiceSubscriptionId, OutputServiceListener, IOutputSubscription>;
public:
	using RetiredListeners = std::shared_ptr<const ListenerRegistry>;
	struct Limits final {
		std::size_t maximumSubscriptions{ 256 };
		std::size_t maximumPendingNotifications{ 512 };
	};

	OutputServiceNotificationDispatcher(std::mutex& modelMutex, std::condition_variable& drainCondition);
	OutputServiceNotificationDispatcher(std::mutex& modelMutex, std::condition_variable& drainCondition,
		Limits limits);
	~OutputServiceNotificationDispatcher() = default;

	OutputServiceNotificationDispatcher(const OutputServiceNotificationDispatcher&) = delete;
	OutputServiceNotificationDispatcher& operator=(const OutputServiceNotificationDispatcher&) = delete;

	//! Registrations are released by their owner, or by Stop, whichever is first.
	[[nodiscard]] OutputSubscription Observe(OutputServiceListener listener);

	/*!
		Queues one committed change while the provider model lock is held.
		The change is copied only after the bounded queue check, preserving the
		model's allocation boundary.  The return value tells the caller whether
		it owns the synchronous drain attempt.
	*/
	[[nodiscard]] bool QueueLocked(std::uint64_t revision, EOutputChangeKind kind,
		std::optional<std::string_view> channelId,
		std::optional<std::string_view> activeChannelId) noexcept;

	//! Closes the advisory boundary and drops not-yet-delivered notifications.
	//! The caller holds the provider model lock and must release the returned
	//! references outside both model and mutation locks. Destruction of a
	//! callback's captures may need to inspect the terminal provider state.
	[[nodiscard]] RetiredListeners StopLocked() noexcept;

	//! Starts/continues delivery.  Call only after releasing the provider lock.
	void Drain() noexcept;

	//! Reports whether an advisory listener is registered; caller holds the owner lock.
	[[nodiscard]] bool HasSubscriptionsLocked() const noexcept;

	//! Waits for an external caller to observe callback quiescence.  A callback
	//! on the dispatch thread returns true instead of waiting on itself.
	[[nodiscard]] bool WaitForDrain() noexcept;

	//! The following accessors require the provider model lock.
	[[nodiscard]] bool IsDrainingLocked() const noexcept;
	[[nodiscard]] bool IsDispatchThreadLocked() const noexcept;
	[[nodiscard]] std::uint64_t DroppedNotificationCountLocked() const noexcept;
	[[nodiscard]] std::uint64_t ListenerFailureCountLocked() const noexcept;

private:
	//! Capture IDs and an owned change atomically under the caller's model lock.
	//! Invocation still reacquires each listener at the point of delivery.
	class PendingNotification final {
	public:
		PendingNotification(ListenerRegistry& listeners, std::uint64_t revision, EOutputChangeKind kind,
			std::optional<std::string_view> channelId, std::optional<std::string_view> activeChannelId)
			: m_change(revision, kind, channelId, activeChannelId)
		{
			listeners.Collect(m_subscriberIds);
		}
		[[nodiscard]] const OutputServiceChange& Change() const noexcept { return m_change; }
		[[nodiscard]] const std::vector<OutputServiceSubscriptionId>& Subscribers() const noexcept
		{
			return m_subscriberIds;
		}

	private:
		OutputServiceChange m_change;
		std::vector<OutputServiceSubscriptionId> m_subscriberIds;
	};

	static void SaturatingIncrement(std::uint64_t& value) noexcept;

	std::mutex& m_modelMutex;
	std::condition_variable& m_drainCondition;
	Limits m_limits;
	std::shared_ptr<ListenerRegistry> m_listeners;
	std::deque<PendingNotification> m_pendingNotifications;
	std::uint64_t m_droppedNotificationCount{};
	std::uint64_t m_listenerFailureCount{};
	OutputServiceSubscriptionId m_nextSubscriptionId{ 1 };
	bool m_stopped{};
	bool m_draining{};
	std::thread::id m_dispatchThreadId;
};

} // namespace workbench::output
