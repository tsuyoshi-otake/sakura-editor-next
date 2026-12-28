/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#pragma once

#include "cxx/ResourceHolder.hpp"
#include <Windows.h>
#include <gtest/gtest.h>

namespace tests1 {

//! One deadline for the entire wait, even when input keeps arriving. The
//! caller retains control of message selection, removal and dispatch order.
class MessageDeadline final {
public:
	explicit MessageDeadline(DWORD timeoutMs)
		: m_timer(::CreateWaitableTimerW(nullptr, TRUE, nullptr))
	{
		if (!m_timer) {
			Fail("CreateWaitableTimerW");
			return;
		}
		LARGE_INTEGER due{};
		due.QuadPart = -10000LL * timeoutMs;
		if (!::SetWaitableTimer(m_timer.get(), &due, 0, nullptr, nullptr, FALSE)) Fail("SetWaitableTimer");
	}

	[[nodiscard]] bool Valid() const noexcept { return static_cast<bool>(m_timer); }

	//! Check before a turn that must inspect the queue before blocking.
	[[nodiscard]] bool Pending()
	{
		if (!m_timer) return false;
		const auto result = ::WaitForSingleObject(m_timer.get(), 0);
		if (result == WAIT_FAILED) Fail("WaitForSingleObject");
		return result == WAIT_TIMEOUT;
	}

	//! Input and the regular polling interval both permit another turn.
	//! The deadline and all wait failures end the loop. Failures are test
	//! failures even when the caller was expecting a quiet timeout.
	[[nodiscard]] bool Wait(DWORD intervalMs, DWORD mask = QS_ALLINPUT, DWORD flags = MWMO_INPUTAVAILABLE)
	{
		if (!m_timer) return false;
		const HANDLE deadline = m_timer.get();
		const auto result = ::MsgWaitForMultipleObjectsEx(1, &deadline, intervalMs, mask, flags);
		if (result == WAIT_FAILED) Fail("MsgWaitForMultipleObjectsEx");
		return result == WAIT_TIMEOUT || result == WAIT_OBJECT_0 + 1;
	}

private:
	void Fail(const char* operation)
	{
		const auto error = ::GetLastError();
		m_timer.reset(nullptr);
		ADD_FAILURE() << operation << " failed with error " << error;
	}

	cxx::ResourceHolder<&::CloseHandle> m_timer;
};

} // namespace tests1
