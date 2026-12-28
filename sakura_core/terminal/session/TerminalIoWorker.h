/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#pragma once

#include <cstdint>
#include <exception>
#include <new>
#include <optional>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <windows.h>

namespace terminal {

//! A non-UI owner of one synchronous I/O operation. The caller signals its
//! own stop condition or closes the pipe before joining. Cancellation alone
//! cannot establish quiescence, so even a failed cancellation requires a join.
class TerminalIoWorker final {
public:
	TerminalIoWorker() noexcept = default;
	TerminalIoWorker(const TerminalIoWorker&) = delete;
	TerminalIoWorker& operator=(const TerminalIoWorker&) = delete;
	~TerminalIoWorker() noexcept { CancelAndJoin(); }

	//! A failed start leaves the caller responsible for its original handles.
	template<class Body>
	[[nodiscard]] std::uint32_t TryStart(Body&& body) noexcept
	{
		static_assert(std::is_nothrow_invocable_v<Body>);
		static_assert(std::is_nothrow_constructible_v<std::decay_t<Body>, Body&&>);
		if (Active()) return ERROR_INVALID_STATE;
		try {
			m_worker.emplace(std::forward<Body>(body));
			return ERROR_SUCCESS;
		} catch (const std::system_error& error) {
			const auto value = error.code().value();
			return value > 0 ? static_cast<std::uint32_t>(value) : ERROR_NOT_ENOUGH_MEMORY;
		} catch (const std::bad_alloc&) {
			return ERROR_NOT_ENOUGH_MEMORY;
		}
	}

	[[nodiscard]] bool Active() const noexcept { return m_worker && m_worker->joinable(); }

	//! Transfer a pending operation under the backend lock, then join outside.
	void TakeFrom(TerminalIoWorker& owner) noexcept
	{
		if (Active()) std::terminate();
		m_worker.swap(owner.m_worker);
	}

	[[nodiscard]] bool TimedOut(DWORD milliseconds) noexcept
	{
		return Active() && ::WaitForSingleObject(Handle(), milliseconds) == WAIT_TIMEOUT;
	}

	void Cancel() noexcept
	{
		if (Active()) ::CancelSynchronousIo(Handle());
	}

	void CancelAndJoin() noexcept
	{
		if (!Active()) return;
		Cancel();
		m_worker->join();
		m_worker.reset();
	}

private:
	HANDLE Handle() noexcept { return reinterpret_cast<HANDLE>(m_worker->native_handle()); }
	std::optional<std::thread> m_worker;
};

} // namespace terminal
