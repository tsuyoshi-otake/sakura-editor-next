/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <exception>
#include <functional>
#include <iterator>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <type_traits>
#include <utility>
#include <vector>

namespace platform::foundation {

//! Post-commit delivery for revisioned models. A single caller drains the FIFO
//! after releasing the model lock. Nested writes only append to that FIFO.
//! Each batch sees registrations in order at delivery time. A disconnect can
//! still cancel a listener in the snapshot before the final active check.
template<class Batch, class Subscription>
class ChangeNotifications final {
	using Callback = std::function<void(const Batch&)>;

	class Slot final {
	public:
		explicit Slot(Callback callback) noexcept : m_callback(std::move(callback)) {}
		[[nodiscard]] bool Active() const noexcept { return m_active.load(std::memory_order_acquire); }
		[[nodiscard]] bool Cancel() noexcept { return m_active.exchange(false, std::memory_order_acq_rel); }
		void Notify(const Batch& batch) const noexcept
		{
			if (Active()) (void)CallbackBoundary::Try([&] { m_callback(batch); });
		}
	private:
		const Callback m_callback;
		std::atomic_bool m_active = true;
	};

	using Snapshot = std::vector<std::shared_ptr<Slot>>;
	class Connection;
	class State final {
		friend class ChangeNotifications;
		friend class Connection;
		std::mutex mutex;
		std::map<std::uint64_t, std::shared_ptr<Slot>> listeners;
		std::uint64_t nextId = 1;
		std::atomic_bool closed = false;
		std::list<Batch> pending;
		// Only the elected drainer touches this node outside the mutex.
		std::list<Batch> delivering;
		bool draining = false;
		Snapshot spare;
	};

	class Connection final : public Subscription {
	public:
		Connection(const std::shared_ptr<State>& state, const std::shared_ptr<Slot>& slot) noexcept
			: m_state(state), m_slot(slot) {}
		~Connection() override { Unsubscribe(); }
		void Arm(std::uint64_t id) noexcept { m_id = id; }

		void Unsubscribe() noexcept override
		{
			if (m_id == 0) return;
			const auto slot = m_slot.lock();
			if (!slot || !slot->Cancel()) return;
			// Pin the callback until after unlocking. Its captures may themselves
			// own handles into this model and disconnect during destruction.
			if (const auto state = m_state.lock()) {
				std::lock_guard lock(state->mutex);
				state->listeners.erase(m_id);
			}
		}

		[[nodiscard]] bool IsSubscribed() const noexcept override
		{
			const auto state = m_state.lock();
			const auto slot = m_slot.lock();
			return state && !state->closed.load(std::memory_order_acquire) && slot && slot->Active();
		}
	private:
		const std::weak_ptr<State> m_state;
		const std::weak_ptr<Slot> m_slot;
		std::uint64_t m_id = 0;
	};

public:
	ChangeNotifications() = default;
	ChangeNotifications(const ChangeNotifications&) = delete;
	ChangeNotifications& operator=(const ChangeNotifications&) = delete;
	~ChangeNotifications() { m_state->closed.store(true, std::memory_order_release); }

	//! Empty callback, exhausted IDs or allocation failure leave no registration.
	[[nodiscard]] std::unique_ptr<Subscription> Observe(Callback callback) noexcept
	{
		if (!callback) return {};
		try {
			const auto slot = std::make_shared<Slot>(std::move(callback));
			auto handle = std::make_unique<Connection>(m_state, slot);
			std::lock_guard lock(m_state->mutex);
			if (m_state->closed.load(std::memory_order_acquire) || !m_state->nextId) return {};
			// Reserve during admission. Delivery must not fail to allocate a
			// snapshot after the model has committed and elected a drainer.
			auto& spare = m_state->spare;
			if (spare.capacity() <= m_state->listeners.size()) {
				spare.reserve(2 * m_state->listeners.size() + 1);
			}
			const auto id = m_state->nextId;
			if (!m_state->listeners.try_emplace(id, slot).second) return {};
			handle->Arm(id);
			++m_state->nextId;
			return handle;
		} catch (const std::exception&) {
			return {};
		}
	}

	enum class EnqueueResult { Rejected, Queued, Drain };

	//! The caller serializes model writes until publication. Its commit must leave
	//! the model unchanged on false or exception. Stage a private node first so a
	//! concurrent drainer cannot see a rejected batch. Neither model code nor batch
	//! copy/destruction runs under the notification mutex. Publication only links
	//! the prepared node. Exceptions propagate without electing a drainer.
	template<class Commit>
	[[nodiscard]] EnqueueResult TryEnqueue(const Batch& batch, Commit&& commit)
	{
		static_assert(std::is_same_v<std::invoke_result_t<Commit&>, bool>);
		const auto state = m_state;
		std::list<Batch> staged;
		staged.push_back(batch);
		if (!commit()) return EnqueueResult::Rejected;

		std::lock_guard lock(state->mutex);
		state->pending.splice(state->pending.end(), staged);
		return std::exchange(state->draining, true) ? EnqueueResult::Queued : EnqueueResult::Drain;
	}

	//! A no-throw unconditional commit only needs the drain election result.
	template<class Commit>
	[[nodiscard]] bool Enqueue(const Batch& batch, Commit&& commit)
	{
		static_assert(std::is_nothrow_invocable_v<Commit&>);
		return TryEnqueue(batch, [&]() noexcept {
			commit();
			return true;
		}) == EnqueueResult::Drain;
	}

	[[nodiscard]] bool Enqueue(const Batch& batch)
	{
		return Enqueue(batch, []() noexcept {});
	}

	//! Only the caller elected by Enqueue enters here, outside the model lock.
	void Drain()
	{
		// A callback may release the model. From here on only state is used.
		const auto state = m_state;
		Snapshot listeners;
		std::unique_lock lock(state->mutex);
		for (;;) {
			if (state->closed.load(std::memory_order_acquire) || state->pending.empty()) {
				state->draining = false;
				return;
			}
			if (listeners.capacity() < state->spare.capacity()) listeners.swap(state->spare);
			std::transform(state->listeners.begin(), state->listeners.end(), std::back_inserter(listeners),
				[](const auto& entry) -> const auto& { return entry.second; });
			state->delivering.splice(state->delivering.end(), state->pending, state->pending.begin());
			const auto& batch = state->delivering.front();
			lock.unlock();
			for (const auto& listener : listeners) {
				if (state->closed.load(std::memory_order_acquire)) break;
				listener->Notify(batch);
			}
			listeners.clear();
			state->delivering.clear();
			lock.lock();
			if (state->spare.capacity() < listeners.capacity()) state->spare.swap(listeners);
		}
	}

private:
	const std::shared_ptr<State> m_state = std::make_shared<State>();
};

} // namespace platform::foundation
