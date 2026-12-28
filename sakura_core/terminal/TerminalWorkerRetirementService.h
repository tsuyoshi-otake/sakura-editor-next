/*!
    @file TerminalWorkerRetirementService.h
    @brief Admission-bounded ownership for terminal worker handles.
*/
#pragma once

#include <sakura/foundation/CallbackBoundary.h>
#include "platform/foundation/RetirementReapers.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <new>
#include <optional>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>

namespace terminal {

enum class TerminalWorkerRetirementStatus : std::uint8_t {
	Retired,
	NotJoinable,
	InvalidReservation,
};

//! A process-lifetime, fixed-capacity join owner for terminal worker handles.
//!
//! A reservation is acquired before the worker is created.  Retire only moves
//! the handle and a lifetime token into a fixed slot; it never waits, allocates,
//! detaches, or grows a queue.  A small reaper pool performs the only joins.
class TerminalWorkerRetirementService final {
public:
	static constexpr std::size_t kMaximumWorkers = 32;
	static constexpr std::size_t kReaperThreads = 4;

	class Reservation final {
	public:
		Reservation() noexcept = default;
		Reservation( const Reservation& ) = delete;
		Reservation& operator=( const Reservation& ) = delete;

		Reservation( Reservation&& other ) noexcept
		{
			MoveFrom(std::move(other));
		}

		Reservation& operator=( Reservation&& other ) noexcept
		{
			if( this != &other ) {
				Reset();
				MoveFrom(std::move(other));
			}
			return *this;
		}

		~Reservation() noexcept
		{
			Reset();
		}

		[[nodiscard]] explicit operator bool() const noexcept
		{
			return m_owner != nullptr;
		}

		void Reset() noexcept;

	private:
		friend class TerminalWorkerRetirementService;

		Reservation(
			TerminalWorkerRetirementService* owner,
			const std::size_t index,
			const std::uint64_t generation) noexcept
			: m_owner(owner)
			, m_index(index)
			, m_generation(generation)
		{
		}

		void Disarm() noexcept
		{
			m_owner = nullptr;
		}

		void MoveFrom( Reservation&& other ) noexcept
		{
			m_owner = other.m_owner;
			m_index = other.m_index;
			m_generation = other.m_generation;
			other.m_owner = nullptr;
		}

		TerminalWorkerRetirementService* m_owner = nullptr;
		std::size_t m_index = 0;
		std::uint64_t m_generation = 0;
	};

	static TerminalWorkerRetirementService& Instance() noexcept
	{
		return Reapers::Instance();
	}

	//! Reserves one join slot without waiting for an existing worker.
	[[nodiscard]] std::optional<Reservation> TryReserve() noexcept
	{
		auto lock = m_reapers.Lock();
		if( m_reapers.Started() == 0 ) return std::nullopt;
		for( std::size_t index = 0; index < m_slots.size(); ++index ) {
			if( m_slots[index].state != ESlotState::Free ) continue;
			m_slots[index].state = ESlotState::Reserved;
			return Reservation(this, index, m_slots[index].generation);
		}
		return std::nullopt;
	}

	//! Transfers a joinable worker to the fixed reaper queue.  This is nonblocking.
	[[nodiscard]] TerminalWorkerRetirementStatus Retire(
		std::thread&& worker,
		Reservation&& reservation,
		std::shared_ptr<void> lifetime = {}) noexcept
	{
		if( !worker.joinable() ) return TerminalWorkerRetirementStatus::NotJoinable;
		auto lock = m_reapers.Lock();
		if( !IsValidReservationLocked(reservation) ) {
			return TerminalWorkerRetirementStatus::InvalidReservation;
		}
		if( m_queuedCount >= m_queue.size() ) return TerminalWorkerRetirementStatus::InvalidReservation;
		Slot& slot = m_slots[reservation.m_index];
		slot.worker = std::move(worker);
		slot.task = {};
		slot.lifetime = std::move(lifetime);
		slot.state = ESlotState::Queued;
		m_queue[(m_queueHead + m_queuedCount) % m_queue.size()] = reservation.m_index;
		++m_queuedCount;
		reservation.Disarm();
		m_reapers.NotifyOne();
		return TerminalWorkerRetirementStatus::Retired;
	}

	//! Executes a close fallback on a fixed reaper thread when a lifecycle
	//! worker cannot be constructed. The task is still admitted before the
	//! session starts, so this path never blocks the UI or grows a queue.
	[[nodiscard]] TerminalWorkerRetirementStatus RetireTask(
		Reservation&& reservation,
		std::function<void()>&& task,
		std::shared_ptr<void> lifetime = {}) noexcept
	{
		if( !task ) return TerminalWorkerRetirementStatus::NotJoinable;
		auto lock = m_reapers.Lock();
		if( !IsValidReservationLocked(reservation) ) {
			return TerminalWorkerRetirementStatus::InvalidReservation;
		}
		if( m_queuedCount >= m_queue.size() ) return TerminalWorkerRetirementStatus::InvalidReservation;
		Slot& slot = m_slots[reservation.m_index];
		// An admitted slot is empty until handoff. A fallback task never
		// replaces a worker or transfers ownership of a thread handle.
		if( slot.worker.joinable() ) std::terminate();
		slot.task = std::move(task);
		slot.lifetime = std::move(lifetime);
		slot.state = ESlotState::Queued;
		m_queue[(m_queueHead + m_queuedCount) % m_queue.size()] = reservation.m_index;
		++m_queuedCount;
		reservation.Disarm();
		m_reapers.NotifyOne();
		return TerminalWorkerRetirementStatus::Retired;
	}

	[[nodiscard]] std::size_t ReservedOrPendingCount() const noexcept
	{
		auto lock = m_reapers.Lock();
		return static_cast<std::size_t>(std::ranges::count_if(m_slots, [](const auto& slot) noexcept {
			return slot.state != ESlotState::Free;
		}));
	}

private:
	enum class ESlotState : std::uint8_t {
		Free,
		Reserved,
		Queued,
		Joining,
		Quarantined,
	};

	class Slot final {
		friend class TerminalWorkerRetirementService;

		ESlotState state{ ESlotState::Free };
		std::uint64_t generation{ 1 };
		std::thread worker;
		std::function<void()> task;
		std::shared_ptr<void> lifetime;
	};

	using Reapers = platform::foundation::RetirementReapers<TerminalWorkerRetirementService, kReaperThreads>;
	friend Reapers;

	explicit TerminalWorkerRetirementService(Reapers& reapers) noexcept : m_reapers(reapers) {}
	TerminalWorkerRetirementService(const TerminalWorkerRetirementService&) = delete;
	TerminalWorkerRetirementService& operator=(const TerminalWorkerRetirementService&) = delete;

	[[nodiscard]] bool IsValidReservationLocked( const Reservation& reservation ) const noexcept
	{
		return reservation.m_owner == this
			&& reservation.m_index < m_slots.size()
			&& m_slots[reservation.m_index].state == ESlotState::Reserved
			&& m_slots[reservation.m_index].generation == reservation.m_generation;
	}

	void ReleaseReservation( const std::size_t index, const std::uint64_t generation ) noexcept
	{
		auto lock = m_reapers.Lock();
		if( index >= m_slots.size() ) return;
		Slot& slot = m_slots[index];
		if( slot.state != ESlotState::Reserved || slot.generation != generation ) return;
		ReleaseSlotLocked(slot);
	}

	static void ReleaseSlotLocked( Slot& slot ) noexcept
	{
		// This is reached only after the reaper has joined the worker, or while a
		// reservation is still empty.  Never destroy a live joinable handle here.
		if( slot.worker.joinable() ) std::terminate();
		slot.task = {};
		slot.lifetime.reset();
		slot.state = ESlotState::Free;
		++slot.generation;
		if( slot.generation == 0 ) slot.generation = 1;
	}

	void ReaperMain( const std::stop_token stopToken ) noexcept
	{
		for( ;; ) {
			std::size_t index;
			std::thread worker;
			std::function<void()> task;
			std::shared_ptr<void> lifetime;
			{
				auto lock = m_reapers.Lock();
				if (!m_reapers.Wait(lock, stopToken, [this] { return m_queuedCount != 0; })) return;
				index = m_queue[m_queueHead];
				m_queueHead = (m_queueHead + 1) % m_queue.size();
				--m_queuedCount;
				Slot& slot = m_slots[index];
				slot.state = ESlotState::Joining;
				worker = std::move(slot.worker);
				task = std::move(slot.task);
				lifetime = std::move(slot.lifetime);
			}

			bool completed = false;
			if( task ) {
				// A failed callback retains both the task and its lifetime in quarantine.
				completed = platform::foundation::CallbackBoundary::Try(task);
			} else if( worker.joinable() && worker.get_id() != std::this_thread::get_id() ) {
				try {
					worker.join();
					completed = true;
				} catch( const std::system_error& ) {
					// Preserve ownership in the bounded slot.  A failed join must
					// never escape this noexcept reaper or silently detach.
				}
			}

			auto lock = m_reapers.Lock();
			Slot& slot = m_slots[index];
			if( completed || (!task && !worker.joinable()) ) {
				ReleaseSlotLocked(slot);
			} else {
				slot.worker = std::move(worker);
				slot.task = std::move(task);
				slot.lifetime = std::move(lifetime);
				slot.state = ESlotState::Quarantined;
			}
		}
	}

	Reapers& m_reapers;
	std::array<Slot, kMaximumWorkers> m_slots{};
	std::array<std::size_t, kMaximumWorkers> m_queue{};
	std::size_t m_queueHead = 0;
	std::size_t m_queuedCount = 0;
};

inline void TerminalWorkerRetirementService::Reservation::Reset() noexcept
{
	if( m_owner != nullptr ) {
		m_owner->ReleaseReservation(m_index, m_generation);
		m_owner = nullptr;
	}
}

//! Couples one pre-admitted worker with the reservation and shared state
//! needed to retire it. Signal shutdown before releasing this owner. A caller
//! may instead claim the join outside the UI, or submit a fallback after a
//! failed start. The owner must serialize those three terminal operations.
class TerminalWorkerLease final {
public:
	explicit TerminalWorkerLease(TerminalWorkerRetirementService::Reservation&& reservation) noexcept
		: m_reservation(std::move(reservation))
	{
	}

	TerminalWorkerLease(const TerminalWorkerLease&) = delete;
	TerminalWorkerLease& operator=(const TerminalWorkerLease&) = delete;
	TerminalWorkerLease(TerminalWorkerLease&&) noexcept = default;

	~TerminalWorkerLease() noexcept
	{
		if (Active()) Retire();
	}

	template<class Body>
	[[nodiscard]] bool TryStart(Body&& body, std::shared_ptr<void> lifetime) noexcept
	{
		static_assert(std::is_nothrow_invocable_v<Body>);
		static_assert(std::is_nothrow_constructible_v<std::decay_t<Body>, Body&&>);
		if (!m_reservation || Active()) return false;
		m_lifetime = std::move(lifetime);
		try {
			m_worker.emplace(std::forward<Body>(body));
			return true;
		} catch (const std::system_error&) {
			return false;
		} catch (const std::bad_alloc&) {
			return false;
		}
	}

	[[nodiscard]] bool Active() const noexcept { return m_worker && m_worker->joinable(); }

	void Retire() noexcept
	{
		if (!Active()) std::terminate();
		const auto status = TerminalWorkerRetirementService::Instance().Retire(
			std::move(*m_worker), std::move(m_reservation), std::move(m_lifetime));
		if (status != TerminalWorkerRetirementStatus::Retired) std::terminate();
	}

	void RetireFallback(std::function<void()>&& task) noexcept
	{
		if (Active()) std::terminate();
		const auto status = TerminalWorkerRetirementService::Instance().RetireTask(
			std::move(m_reservation), std::move(task), std::move(m_lifetime));
		if (status != TerminalWorkerRetirementStatus::Retired) std::terminate();
	}

	//! Only an external waiter may move a lease out of the lifecycle lock
	//! and join here. Keep the lifetime alive through the final callback.
	void Join() noexcept
	{
		if (!Active()) std::terminate();
		m_reservation.Reset();
		m_worker->join();
		m_lifetime.reset();
	}

private:
	TerminalWorkerRetirementService::Reservation m_reservation;
	std::optional<std::thread> m_worker;
	std::shared_ptr<void> m_lifetime;
};

} // namespace terminal
