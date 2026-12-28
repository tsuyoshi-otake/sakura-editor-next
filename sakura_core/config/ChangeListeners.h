/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include "platform/foundation/ListenerRegistry.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <type_traits>
#include <utility>

namespace config::detail {

//! One ordered queue per service. A commit enqueues while holding the model
//! lock. The drainer never takes that lock or runs user code under a lock.
template<class Change, class Listener, class Subscription>
class ChangeListeners final {
	struct Registration {
		virtual ~Registration() = default;
	};
	using Id = std::uint64_t;
	using Registry = platform::foundation::ListenerRegistry<Id, Listener, Registration>;
	using Event = std::pair<Change, Id>;
	static_assert(std::is_nothrow_move_constructible_v<Subscription>);
	static_assert(std::is_nothrow_move_constructible_v<Event>);

public:
	[[nodiscard]] Subscription Observe(Listener listener)
	{
		if (!listener) return {};

		// Allocate both the copyable cancellation closure and its one owned
		// connection before admission. No throwing work follows publication.
		// Keep the callback alive past unlock even if admission fails.
		auto target = std::make_shared<const Listener>(std::move(listener));
		auto owner = std::make_shared<std::unique_ptr<Registration>>();
		Subscription token([owner]() noexcept { owner->reset(); });
		std::lock_guard lock(m_mutex);
		if (m_closed || m_lastId == std::numeric_limits<Id>::max()) return {};
		*owner = Registry::AttachPrepared(m_registry, m_lastId + 1, target,
			std::numeric_limits<std::size_t>::max());
		if (!*owner) return {};
		++m_lastId;
		return token;
	}

	//! Only the caller receiving true must drain after releasing the model
	//! lock. Later observers must never receive an already committed event.
	[[nodiscard]] bool Enqueue(Change change)
	{
		std::lock_guard lock(m_mutex);
		if (m_closed || !m_registry->HasListeners()) return false;
		m_pending.emplace_back(std::move(change), m_lastId);
		return !std::exchange(m_draining, true);
	}

	//! Take one strong callback reference at a time. A reset before that
	//! point revokes delivery, including during reentry by an earlier listener.
	//! Pin the queue independently because a callback can release the service.
	static void Drain(std::shared_ptr<ChangeListeners> observers)
	{
		while (auto event = observers->NextEvent()) {
			Id cursor = 0;
			while (auto listener = observers->m_registry->AcquireNext(cursor, event->second)) {
				// A faulty observer cannot undo a commit or starve later observers.
				(void)platform::foundation::CallbackBoundary::Try([&] { (*listener)(event->first); });
			}
		}
	}

	void Close() noexcept
	{
		{
			std::lock_guard lock(m_mutex);
			m_closed = true;
			m_pending.clear();
		}
		// Captured destructors may themselves release other registrations.
		m_registry->Clear();
	}

private:
	[[nodiscard]] std::optional<Event> NextEvent()
	{
		std::lock_guard lock(m_mutex);
		if (m_pending.empty()) {
			m_draining = false;
			return std::nullopt;
		}
		auto event = std::move(m_pending.front());
		m_pending.pop_front();
		return event;
	}

	const std::shared_ptr<Registry> m_registry = std::make_shared<Registry>();
	std::mutex m_mutex;
	Id m_lastId = 0;
	std::deque<Event> m_pending;
	bool m_draining = false;
	bool m_closed = false;
};

} // namespace config::detail
