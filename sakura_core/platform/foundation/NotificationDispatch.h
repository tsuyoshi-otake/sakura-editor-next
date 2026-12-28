/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "platform/foundation/ListenerRegistry.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace platform::foundation {

//! Bounded synchronous notifications for a model that commits an entire
//! listener batch at once. The model and its queue share one transaction
//! lock. Dropping an advisory event never rolls back a model transition.
//! The model must outlive its callbacks, including captured destructors.
template<class Id, class Event, class Listener, class Subscription>
class NotificationDispatch final {
	using Registry = ListenerRegistry<Id, Listener, Subscription>;

public:
	[[nodiscard]] std::unique_lock<std::mutex> Lock() const
	{
		return std::unique_lock(*m_mutex);
	}

	//! Prepare and retain the listener outside the lock. Rejection must not
	//! destroy a user-owned capture until the caller has released the lock.
	[[nodiscard]] std::unique_ptr<Subscription> ObserveLocked(
		const std::shared_ptr<const Listener>& listener, std::size_t limit)
	{
		if (!m_nextId) return {};
		auto handle = Registry::AttachPrepared(m_listeners, m_nextId, listener, limit);
		if (handle) m_nextId = m_nextId == (std::numeric_limits<Id>::max)() ? 0 : m_nextId + 1;
		return handle;
	}

	void RecordDropLocked() noexcept
	{
		if (m_dropped < (std::numeric_limits<std::size_t>::max)()) ++m_dropped;
	}

	[[nodiscard]] std::size_t DroppedLocked() const noexcept { return m_dropped; }

	void EnqueueLocked(Event event, std::size_t limit) noexcept
	{
		if (!limit) {
			RecordDropLocked();
			return;
		}
		if (m_pending.size() >= limit) {
			m_pending.pop_front();
			RecordDropLocked();
		}
		try {
			m_pending.emplace_back(std::move(event));
		} catch (const std::exception&) {
			// A failed allocation following an eviction accounts for both.
			RecordDropLocked();
		}
	}

	//! Explicit Stop commits its terminal events first, then seals admission.
	void ReleaseAfterDeliveryLocked() noexcept
	{
		m_nextId = 0;
		m_releaseAfterDelivery = true;
	}

	//! Destruction has exclusive lifetime ownership and no terminal callback.
	void AbandonListeners() noexcept
	{
		m_nextId = 0;
		m_listeners->Clear();
	}

	//! An existing dispatcher also drains work committed by a nested writer.
	void Drain()
	{
		auto lock = Lock();
		if (m_dispatchThread == std::thread::id{}) Deliver(lock);
	}

	//! Returns true only for the dispatch thread itself. Other callers wait
	//! through destruction of terminal captures, outside all transport locks.
	[[nodiscard]] bool DrainAndWait()
	{
		auto lock = Lock();
		if (m_dispatchThread == std::this_thread::get_id()) return true;
		if (m_dispatchThread == std::thread::id{}) {
			Deliver(lock);
		} else {
			m_drained.wait(lock, [this] { return m_dispatchThread == std::thread::id{}; });
		}
		return false;
	}

private:
	void Deliver(std::unique_lock<std::mutex>& lock)
	{
		m_dispatchThread = std::this_thread::get_id();
		while (!m_pending.empty()) {
			auto event = std::move(m_pending.front());
			m_pending.pop_front();
			std::vector<std::shared_ptr<const Listener>> batch;
			try {
				batch = m_listeners->Snapshot();
			} catch (const std::exception&) {
				RecordDropLocked();
				continue;
			}
			lock.unlock();
			// Copy the whole batch before its first call. Copy, invocation and
			// destruction can each reenter the owner or cancel another handle.
			const bool copied = CallbackBoundary::Try([&] {
				std::vector<Listener> listeners;
				listeners.reserve(batch.size());
				for (const auto& target : batch) listeners.emplace_back(*target);
				for (const auto& notify : listeners) {
					(void)CallbackBoundary::Try([&] { notify(event); });
				}
			});
			batch.clear();
			lock.lock();
			if (!copied) RecordDropLocked();
		}
		if (m_releaseAfterDelivery) {
			m_releaseAfterDelivery = false;
			lock.unlock();
			m_listeners->Clear();
			lock.lock();
		}
		m_dispatchThread = {};
		m_drained.notify_all();
	}

	// Snapshot reads take the same lock without granting a mutable view of
	// the queue, subscriptions or owning model.
	const std::unique_ptr<std::mutex> m_mutex = std::make_unique<std::mutex>();
	const std::shared_ptr<Registry> m_listeners = std::make_shared<Registry>();
	std::condition_variable m_drained;
	std::thread::id m_dispatchThread;
	std::deque<Event> m_pending;
	Id m_nextId = 1;
	std::size_t m_dropped = 0;
	bool m_releaseAfterDelivery = false;
};

} // namespace platform::foundation
