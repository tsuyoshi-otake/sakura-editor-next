/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace platform::foundation {

//! A handle must not dereference a destroyed provider, even on a concurrent
//! disconnect. The registry is independent of the model and its mutex. Model
//! operations may enter the registry. Disconnection never enters the model.
template<class Id, class Listener, class Subscription>
class ListenerRegistry final {
	class Connection final : public Subscription {
	public:
		explicit Connection(Id id) noexcept : m_id(id) {}
		void Arm(const std::shared_ptr<ListenerRegistry>& owner) noexcept { m_owner = owner; }
		~Connection() override
		{
			if (auto owner = m_owner.lock()) owner->Remove(m_id);
		}
	private:
		std::weak_ptr<ListenerRegistry> m_owner;
		const Id m_id;
	};

public:
	//! Prepare the listener before taking the provider's model lock and keep
	//! a strong reference until after unlocking. Destruction of a rejected
	//! listener may call the provider or disconnect another observer.
	[[nodiscard]] static std::unique_ptr<Subscription> AttachPrepared(
		const std::shared_ptr<ListenerRegistry>& registry, Id id,
		const std::shared_ptr<const Listener>& target, std::size_t limit)
	{
		if (!target) return {};
		// The provider assigns a fresh, monotonically increasing ID under
		// its own lock. Never disconnect a different entry on failed admission.
		auto connection = std::make_unique<Connection>(id);
		std::lock_guard lock(registry->m_mutex);
		if (registry->m_entries.size() >= limit) return {};
		if (!registry->m_entries.try_emplace(id, target).second) return {};
		connection->Arm(registry);
		return connection;
	}

	void Clear() noexcept
	{
		decltype(m_entries) retired;
		std::lock_guard lock(m_mutex);
		retired.swap(m_entries);
	}

	void Collect(std::vector<Id>& ids)
	{
		std::lock_guard lock(m_mutex);
		ids.reserve(m_entries.size());
		std::transform(m_entries.begin(), m_entries.end(), std::back_inserter(ids),
			[](const auto& entry) -> const auto& { return entry.first; });
	}

	[[nodiscard]] std::shared_ptr<const Listener> Acquire(Id id)
	{
		std::lock_guard lock(m_mutex);
		const auto it = m_entries.find(id);
		return it == m_entries.end() ? nullptr : it->second;
	}

	//! For ordered delivery with no allocation. Start at zero and pin the
	//! last assigned ID once per dispatch. Disconnections skip pending entries.
	[[nodiscard]] std::shared_ptr<const Listener> AcquireNext(Id& cursor, Id through)
	{
		std::lock_guard lock(m_mutex);
		const auto entry = m_entries.upper_bound(cursor);
		if (entry == m_entries.end() || entry->first > through) return {};
		cursor = entry->first;
		return entry->second;
	}

	//! Pin the whole batch for providers that commit delivery to every
	//! current observer at once. Do not copy arbitrary user code under lock.
	[[nodiscard]] std::vector<std::shared_ptr<const Listener>> Snapshot()
	{
		std::vector<std::shared_ptr<const Listener>> listeners;
		std::lock_guard lock(m_mutex);
		listeners.reserve(m_entries.size());
		std::transform(m_entries.begin(), m_entries.end(), std::back_inserter(listeners),
			[](const auto& entry) -> const auto& { return entry.second; });
		return listeners;
	}

	[[nodiscard]] std::size_t Size() noexcept
	{
		std::lock_guard lock(m_mutex);
		return m_entries.size();
	}

	[[nodiscard]] bool HasListeners() noexcept { return Size() != 0; }

private:
	void Remove(Id id) noexcept
	{
		// A captured object may release a second connection in its destructor.
		typename decltype(m_entries)::node_type removed;
		std::lock_guard lock(m_mutex);
		removed = m_entries.extract(id);
	}

	std::mutex m_mutex;
	std::map<Id, std::shared_ptr<const Listener>> m_entries;
};

} // namespace platform::foundation
