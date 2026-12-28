/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <windows.h>

namespace sakura::win32 {

//! UI-thread ownership of one (window, id) registration. Stop before the
//! window is detached. Killing a timer does not remove queued WM_TIMERs.
//! The native entry points can be replaced together to test admission failure.
template<class Window, auto Start, auto Cancel>
class BasicWindowTimer final {
public:
	BasicWindowTimer() = default;
	BasicWindowTimer(const BasicWindowTimer&) = delete;
	BasicWindowTimer& operator=(const BasicWindowTimer&) = delete;
	~BasicWindowTimer() { Stop(); }

	//! Replacing an interval on the same registration keeps the original
	//! cancellation obligation until replacement succeeds or Stop is called.
	[[nodiscard]] bool Arm(Window window, UINT_PTR id, UINT interval, TIMERPROC callback = nullptr) noexcept
	{
		if (!window || !interval) return false; // Never create a thread timer.
		if (m_window && (m_window != window || m_id != id)) Stop();
		if (!Start(window, id, interval, callback)) return false;
		m_window = window;
		m_id = id;
		m_interval = interval;
		return true;
	}

	void Stop() noexcept
	{
		if (!m_window) return;
		Cancel(m_window, m_id);
		m_window = {};
		m_interval = 0;
	}

	[[nodiscard]] bool Matches(UINT_PTR id) const noexcept { return m_window && id == m_id; }
	[[nodiscard]] UINT Interval() const noexcept { return m_interval; }

private:
	Window m_window{};
	UINT_PTR m_id{};
	UINT m_interval{};
};

using WindowTimer = BasicWindowTimer<decltype(::GetActiveWindow()), ::SetTimer, ::KillTimer>;

} // namespace sakura::win32
