/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include <sakura/storage/IStorageService.h>

#include <sakura/foundation/CallbackBoundary.h>

#include <atomic>
#include <map>
#include <mutex>
#include <vector>

namespace platform::storage {

class IStorageService::ChangePublisher::State final : public std::enable_shared_from_this<State> {
	class Slot final {
	public:
		explicit Slot(StorageChangeCallback callback) : m_callback(std::move(callback)) {}
		void Revoke() noexcept { m_active.store(false); }
		void Deliver(const StorageChangeBatch& batch) const noexcept
		{
			// A failed callback cannot roll back a commit or suppress later
			// listeners. Check revocation at the point of delivery.
			if (m_active.load(std::memory_order_acquire)) {
				(void)foundation::CallbackBoundary::Try([&] { m_callback(batch); });
			}
		}

	private:
		std::atomic_bool m_active{ true };
		const StorageChangeCallback m_callback;
	};

	class Registration final : public IStorageChangeSubscription {
	public:
		Registration(std::weak_ptr<State> state, std::uint64_t id) noexcept
			: m_state(std::move(state)), m_id(id) {}
		~Registration() override { Unsubscribe(); }

		void Unsubscribe() noexcept override
		{
			if (const auto state = m_state.lock()) state->Remove(m_id);
		}

		[[nodiscard]] bool IsSubscribed() const noexcept override
		{
			const auto state = m_state.lock();
			return state && state->Contains(m_id);
		}

	private:
		const std::weak_ptr<State> m_state;
		const std::uint64_t m_id;
	};

	using Registry = std::map<std::uint64_t, std::shared_ptr<Slot>>;
	using Snapshot = std::vector<std::shared_ptr<const Slot>>;

public:
	[[nodiscard]] StorageChangeWatch Watch(StorageChangeCallback callback)
	{
		if (!callback) return StorageChangeWatch(EStorageWatchRejection::EmptyCallback);

		// Own both allocations outside the lock. Even an insertion failure
		// releases client captures and the unregistered handle after unlocking.
		const auto slot = std::make_shared<Slot>(std::move(callback));
		std::unique_ptr<Registration> registration;
		std::scoped_lock lock(m_mutex);
		if (m_stopped) return StorageChangeWatch(EStorageWatchRejection::ServiceStopped);
		if (!m_nextId) return StorageChangeWatch(EStorageWatchRejection::RegistrationIdsExhausted);

		// Grow space for a snapshot at registration, never mid-delivery. While
		// a drain borrows the buffer, new registrations provision the next one.
		if (m_spare.size() <= m_slots.size()) m_spare.resize(m_slots.size() + 1);
		const auto id = m_nextId++;
		registration = std::make_unique<Registration>(weak_from_this(), id);
		m_slots.emplace(id, slot);
		return StorageChangeWatch(std::move(registration));
	}

	void Stop() noexcept
	{
		std::unique_lock lock(m_mutex);
		if (m_stopped) return;
		m_stopped = true;
		for (const auto& entry : m_slots) entry.second->Revoke();
		m_queue.clear();
		// No allocation on teardown. Retire one node at a time so that the
		// last client capture can safely inspect or revoke other watches.
		while (!m_slots.empty()) {
			{
				auto retired = m_slots.extract(m_slots.begin());
				lock.unlock();
			}
			lock.lock();
		}
	}

	[[nodiscard]] bool Enqueue(std::list<StorageChangeBatch>& pending) noexcept
	{
		std::scoped_lock lock(m_mutex);
		if (m_stopped || pending.empty()) return false;
		m_queue.splice(m_queue.end(), pending);
		return !std::exchange(m_draining, true);
	}

	void Drain() noexcept
	{
		Snapshot snapshot;
		for (;;) {
			StorageChangeBatch batch;
			std::size_t count = 0;
			{
				std::scoped_lock lock(m_mutex);
				if (m_queue.empty()) {
					if (snapshot.size() > m_spare.size()) m_spare.swap(snapshot);
					m_draining = false;
					return;
				}
				batch = std::move(m_queue.front());
				m_queue.pop_front();
				if (m_spare.size() > snapshot.size()) m_spare.swap(snapshot);
				for (const auto& [id, slot] : m_slots) {
					(void)id;
					// Pin the slot through self-cancellation and reentrant writes.
					snapshot[count++] = slot;
				}
			}
			for (std::size_t i = 0; i < count; ++i) snapshot[i]->Deliver(batch);
			for (std::size_t i = 0; i < count; ++i) snapshot[i].reset();
		}
	}

private:
	void Remove(std::uint64_t id) noexcept
	{
		Registry::node_type retired;
		{
			std::scoped_lock lock(m_mutex);
			retired = m_slots.extract(id);
			if (retired) retired.mapped()->Revoke();
		}
	}

	[[nodiscard]] bool Contains(std::uint64_t id) noexcept
	{
		std::scoped_lock lock(m_mutex);
		return !m_stopped && m_slots.contains(id);
	}

	std::mutex m_mutex;
	Registry m_slots;
	Snapshot m_spare;
	std::list<StorageChangeBatch> m_queue;
	std::uint64_t m_nextId = 1;
	bool m_stopped = false;
	bool m_draining = false;
};

IStorageService::ChangePublisher::ChangePublisher() : m_state(std::make_shared<State>()) {}
IStorageService::ChangePublisher::~ChangePublisher() { Stop(); }

StorageChangeWatch IStorageService::ChangePublisher::Watch(StorageChangeCallback callback)
{
	return m_state->Watch(std::move(callback));
}

IStorageService::ChangePublisher::Pending::Pending(const StorageChangeBatch& batch)
{
	m_batches.emplace_back(batch);
}

bool IStorageService::ChangePublisher::Enqueue(Pending&& pending) noexcept
{
	return m_state->Enqueue(pending.m_batches);
}

void IStorageService::ChangePublisher::Drain() noexcept
{
	m_state->Drain();
}

void IStorageService::ChangePublisher::Stop() noexcept
{
	m_state->Stop();
}

} // namespace platform::storage
