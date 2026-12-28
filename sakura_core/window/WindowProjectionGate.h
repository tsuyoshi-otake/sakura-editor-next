/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "cxx/WindowMessage.hpp"
#include <mutex>
#include <utility>

//! A worker posts one wakeup per pending UI projection. The UI re-reads the
//! model after acknowledging it. Only a request to reveal Output is sticky.
//! Disconnect serializes with posting. A retained callback never owns or
//! dereferences the frame, even during synchronous window destruction.
class WindowProjectionGate final {
public:
	enum class Pending { Disconnected, Refresh, RevealOutput };

	WindowProjectionGate(cxx::WindowMessage::Handle window, UINT message) noexcept
		: m_window(window), m_message(message) {}

	void Notify(bool revealOutput = false) noexcept
	{
		std::lock_guard lock(m_mutex);
		if (!m_window) return;
		m_revealOutput |= revealOutput;
		// Preserve a reveal across a failed post. The next change retries.
		if (!m_queued) m_queued = ::PostMessageW(m_window, m_message, 0, 0) != FALSE;
	}

	//! The UI may also request a refresh explicitly without a posted wakeup.
	[[nodiscard]] Pending Take() noexcept
	{
		std::lock_guard lock(m_mutex);
		if (!m_window) return Pending::Disconnected;
		m_queued = false;
		return std::exchange(m_revealOutput, false) ? Pending::RevealOutput : Pending::Refresh;
	}

	[[nodiscard]] bool Connected() noexcept
	{
		std::lock_guard lock(m_mutex);
		return m_window != nullptr;
	}

	void Disconnect() noexcept
	{
		std::lock_guard lock(m_mutex);
		m_window = nullptr;
		m_queued = false;
		m_revealOutput = false;
	}

private:
	std::mutex m_mutex;
	cxx::WindowMessage::Handle m_window;
	const UINT m_message;
	bool m_queued = false;
	bool m_revealOutput = false;
};
