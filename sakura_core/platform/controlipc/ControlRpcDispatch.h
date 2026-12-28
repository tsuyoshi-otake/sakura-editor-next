/*! @file
	@brief Terminal error and admission contracts shared by Control RPC sessions.
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <sakura/controlipc/ControlIpcProtocol.h>
#include <sakura/foundation/CallbackBoundary.h>

#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <optional>
#include <vector>
#include <string>
#include <string_view>
#include <utility>

namespace platform::controlipc {

//! Build a terminal header independently of the fallible diagnostic encoding.
//! Diagnostics are fixed protocol text, never values from a request or exception.
[[nodiscard]] inline ControlIpcFrame ControlRpcError(const ControlIpcFrame& request,
	EControlIpcTerminalStatus status, std::uint64_t generation, std::string_view diagnostic = {}) noexcept
{
	const ControlIpcHeader header{ kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::Error,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, request.Header().RequestId(), generation };
	auto payload = foundation::CallbackBoundary::Invoke([&] {
		return EncodeControlIpcError({ status, std::string(diagnostic) });
	}, []() noexcept { return std::optional<std::vector<std::uint8_t>>{}; });
	return { header, std::move(payload).value_or(std::vector<std::uint8_t>{}) };
}

//! A session retains the gate through response construction. No gate mutex
//! crosses a service callback, credential revocation or handler destruction.
//! Stop from a callback closes admission immediately. The last admitted call
//! completes a deferred Stop, while an external shutdown waits for all calls.
template<class State>
class ControlRpcDispatchGate {
public:
	class Admission final {
	public:
		explicit Admission(ControlRpcDispatchGate& owner) : m_owner(owner)
		{
			std::lock_guard lock(owner.m_mutex);
			if (owner.m_state != State::Accepting) return;
			++owner.m_active;
			m_previous = std::exchange(s_current, this);
			m_admitted = true;
		}
		Admission(const Admission&) = delete;
		Admission& operator=(const Admission&) = delete;
		~Admission()
		{
			if (!m_admitted) return;
			s_current = m_previous;
			std::lock_guard lock(m_owner.m_mutex);
			if (--m_owner.m_active == 0) {
				if (m_owner.m_stopRequested) m_owner.m_state = State::Stopped;
				m_owner.m_drained.notify_all();
			}
		}

		[[nodiscard]] explicit operator bool() const noexcept { return m_admitted; }
		[[nodiscard]] static bool IsDispatching(const ControlRpcDispatchGate& gate) noexcept
		{
			for (const auto* current = s_current; current; current = current->m_previous) {
				if (&current->m_owner == &gate) return true;
			}
			return false;
		}

	private:
		// Nested synchronous calls may target a different Control instance.
		inline static thread_local const Admission* s_current = nullptr;
		ControlRpcDispatchGate& m_owner;
		const Admission* m_previous{};
		bool m_admitted{};
	};

	[[nodiscard]] State Current() noexcept
	{
		std::lock_guard lock(m_mutex);
		return m_state;
	}

	[[nodiscard]] bool BeginStopping() noexcept { return Close(false); }
	void Stop() noexcept { (void)Close(true); }

private:
	[[nodiscard]] bool Close(bool terminal) noexcept
	{
		std::unique_lock lock(m_mutex);
		const bool changed = m_state == State::Accepting;
		if (changed) m_state = State::Stopping;
		if (terminal) m_stopRequested = true;
		if (!Admission::IsDispatching(*this)) {
			m_drained.wait(lock, [this] { return m_active == 0; });
			if (m_stopRequested) m_state = State::Stopped;
		}
		return changed;
	}

	std::mutex m_mutex;
	std::condition_variable m_drained;
	State m_state{ State::Accepting };
	std::size_t m_active{};
	bool m_stopRequested{};
};

} // namespace platform::controlipc
