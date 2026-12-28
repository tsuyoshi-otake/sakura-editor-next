/*! @file
 * @brief One cancellable Workbench worker and its preallocated join slot.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <sakura/foundation/CallbackBoundary.h>
#include "workbench/WorkerRetirementService.h"

#include <exception>
#include <memory>
#include <thread>
#include <utility>

namespace workbench {

// The owner serializes start and retirement, and signals its domain-specific
// cancellation before retiring. Only the reaper joins. The entry point holds
// state while running. A weak reference avoids a cycle when state owns the
// worker and becomes a strong lifetime again at handoff to the reaper.
class RetiringWorker final {
public:
	RetiringWorker() noexcept = default;
	explicit RetiringWorker(WorkerRetirementService::Reservation slot) noexcept
		: m_slot(std::move(slot)) {}
	RetiringWorker(RetiringWorker&&) = delete;
	RetiringWorker& operator=(RetiringWorker&&) = delete;
	RetiringWorker(const RetiringWorker&) = delete;
	RetiringWorker& operator=(const RetiringWorker&) = delete;
	~RetiringWorker() { Retire(); }

	[[nodiscard]] bool Started() const noexcept { return m_thread.joinable(); }
	[[nodiscard]] bool IsCurrentThread() const noexcept
	{
		return Started() && m_thread.get_id() == std::this_thread::get_id();
	}

	// A dispatcher can reserve its slot before admitting any optional watches.
	[[nodiscard]] bool TryReserve() noexcept
	{
		if (m_slot) return false;
		auto slot = WorkerRetirementService::Instance().TryReserve();
		if (!slot) return false;
		m_slot = std::move(*slot);
		return true;
	}

	// Failure leaves no worker and releases even an advance reservation.
	// A duplicate start never replaces a running worker or its reservation.
	template<class Entry, class State, class... Args>
	[[nodiscard]] bool TryStart(Entry&& entry, const std::shared_ptr<State>& state, Args&&... args) noexcept
	{
		if (Started()) return false;
		if (!m_slot && !TryReserve()) return false;
		if (!state || !platform::foundation::CallbackBoundary::Try([&] {
			std::thread started(std::forward<Entry>(entry), state, std::forward<Args>(args)...);
			m_thread.swap(started);
		})) {
			m_slot = {};
			return false;
		}
		m_lifetime = state;
		return true;
	}

	void Retire() noexcept
	{
		if (!Started()) {
			m_slot = {};
			return;
		}
		const auto status = WorkerRetirementService::Instance().Retire(
			std::move(m_thread), std::move(m_slot), m_lifetime.lock());
		// A live thread cannot outlast or be separated from its reserved slot.
		if (status != WorkerRetirementStatus::Retired) std::terminate();
		m_lifetime.reset();
	}

private:
	WorkerRetirementService::Reservation m_slot;
	std::thread m_thread;
	std::weak_ptr<void> m_lifetime;
};

} // namespace workbench
