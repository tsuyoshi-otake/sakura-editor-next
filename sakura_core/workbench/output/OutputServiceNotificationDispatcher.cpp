/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "workbench/output/OutputServiceNotificationDispatcher.h"

#include <sakura/foundation/CallbackBoundary.h>

#include <exception>
#include <limits>
#include <system_error>
#include <utility>

namespace workbench::output {

OutputServiceNotificationDispatcher::OutputServiceNotificationDispatcher(
	std::mutex& modelMutex, std::condition_variable& drainCondition)
	: OutputServiceNotificationDispatcher(modelMutex, drainCondition, Limits{})
{
}

OutputServiceNotificationDispatcher::OutputServiceNotificationDispatcher(
	std::mutex& modelMutex, std::condition_variable& drainCondition, Limits limits)
	: m_modelMutex(modelMutex)
	, m_drainCondition(drainCondition)
	, m_limits(limits)
	, m_listeners(std::make_shared<ListenerRegistry>())
{
	if (m_limits.maximumSubscriptions == 0) m_limits.maximumSubscriptions = 1;
	if (m_limits.maximumPendingNotifications == 0) m_limits.maximumPendingNotifications = 1;
}

void OutputServiceNotificationDispatcher::SaturatingIncrement(std::uint64_t& value) noexcept
{
	if (value != std::numeric_limits<std::uint64_t>::max()) ++value;
}

OutputSubscription OutputServiceNotificationDispatcher::Observe(OutputServiceListener listener)
{
	if (!listener) return {};
	auto target = std::make_shared<const OutputServiceListener>(std::move(listener));
	std::lock_guard lock(m_modelMutex);
	if (m_stopped || m_nextSubscriptionId == 0) return {};
	auto connection = ListenerRegistry::AttachPrepared(m_listeners, m_nextSubscriptionId, target,
		m_limits.maximumSubscriptions);
	if (connection) ++m_nextSubscriptionId;
	return connection;
}

bool OutputServiceNotificationDispatcher::QueueLocked(const std::uint64_t revision, const EOutputChangeKind kind,
	const std::optional<std::string_view> channelId, const std::optional<std::string_view> activeChannelId) noexcept
{
	try {
		if (m_stopped) return false;
		if (m_pendingNotifications.size() >= m_limits.maximumPendingNotifications) {
			SaturatingIncrement(m_droppedNotificationCount);
			return false;
		}
		m_pendingNotifications.emplace_back(*m_listeners, revision, kind, channelId, activeChannelId);
		if (m_draining) return false;
		m_draining = true;
		return true;
	}
	catch (const std::exception&) {
		// A notification is advisory.  Allocation failure must not roll back the
		// already accepted provider mutation.
		SaturatingIncrement(m_droppedNotificationCount);
		return false;
	}
}

OutputServiceNotificationDispatcher::RetiredListeners OutputServiceNotificationDispatcher::StopLocked() noexcept
{
	m_stopped = true;
	m_pendingNotifications.clear();
	return std::move(m_listeners);
}

bool OutputServiceNotificationDispatcher::IsDrainingLocked() const noexcept
{
	return m_draining;
}

bool OutputServiceNotificationDispatcher::IsDispatchThreadLocked() const noexcept
{
	return m_draining && m_dispatchThreadId == std::this_thread::get_id();
}

std::uint64_t OutputServiceNotificationDispatcher::DroppedNotificationCountLocked() const noexcept
{
	return m_droppedNotificationCount;
}

std::uint64_t OutputServiceNotificationDispatcher::ListenerFailureCountLocked() const noexcept
{
	return m_listenerFailureCount;
}

bool OutputServiceNotificationDispatcher::WaitForDrain() noexcept
{
	std::unique_lock lock(m_modelMutex);
	if (IsDispatchThreadLocked()) return true;
	try {
		m_drainCondition.wait(lock, [this] { return !m_draining; });
	}
	catch (const std::system_error&) {
		return m_draining;
	}
	return false;
}

void OutputServiceNotificationDispatcher::Drain() noexcept
{
	{
		std::lock_guard lock(m_modelMutex);
		if (!m_draining || m_dispatchThreadId != std::thread::id{}) return;
		m_dispatchThreadId = std::this_thread::get_id();
	}

	for (;;) {
		std::optional<PendingNotification> pending;
		{
			std::lock_guard lock(m_modelMutex);
			if (m_pendingNotifications.empty()) {
				m_draining = false;
				m_dispatchThreadId = {};
				m_drainCondition.notify_all();
				return;
			}
			pending.emplace(std::move(m_pendingNotifications.front()));
			m_pendingNotifications.pop_front();
		}

		for (const auto subscriptionId : pending->Subscribers()) {
			std::shared_ptr<const OutputServiceListener> target;
			{
				std::lock_guard lock(m_modelMutex);
				if (m_listeners) target = m_listeners->Acquire(subscriptionId);
			}
			if (!target) continue;

			// Acquisition commits this delivery. Copying and destroying a
			// user-defined target can reenter the provider just like invocation.
			OutputServiceListener listener;
			if (!platform::foundation::CallbackBoundary::Try([&] { listener = *target; })) {
				std::lock_guard lock(m_modelMutex);
				SaturatingIncrement(m_droppedNotificationCount);
				SaturatingIncrement(m_listenerFailureCount);
				continue;
			}
			if (!platform::foundation::CallbackBoundary::Try([&] { listener(pending->Change()); })) {
				std::lock_guard lock(m_modelMutex);
				SaturatingIncrement(m_listenerFailureCount);
			}
		}
	}
}

bool OutputServiceNotificationDispatcher::HasSubscriptionsLocked() const noexcept
{
	return m_listeners && m_listeners->HasListeners();
}

} // namespace workbench::output
