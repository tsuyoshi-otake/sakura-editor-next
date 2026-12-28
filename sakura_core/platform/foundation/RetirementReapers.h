/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#pragma once

#include <array>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <system_error>
#include <thread>

namespace platform::foundation {

//! A process owns one fixed pool per retirement service. The service owns
//! admission, its queue and finalization. A blocked third-party wait must
//! neither block UI teardown nor become a join during static destruction.
template<class Service, std::size_t Capacity>
class RetirementReapers final {
	class ProcessKey final {
		friend class RetirementReapers;
		ProcessKey() = default;
	};

public:
	static Service& Instance() noexcept
	{
		// Only the backing bytes have a static lifetime. Construct the pool
		// once in place without registering a destructor with the CRT.
		alignas(RetirementReapers) static std::byte storage[sizeof(RetirementReapers)];
		static auto& pool = *std::construct_at(
			reinterpret_cast<RetirementReapers*>(storage), ProcessKey{});
		return pool.m_service;
	}

	explicit RetirementReapers(ProcessKey) noexcept : m_service(*this)
	{
		// Start only after the service and its queue have been constructed.
		// Admission decides whether a partially started pool is sufficient.
		for (auto& reaper : m_threads) {
			try {
				reaper.emplace([this](std::stop_token token) noexcept {
					m_service.ReaperMain(token);
				});
			} catch (const std::system_error&) {
				break;
			} catch (const std::bad_alloc&) {
				break;
			}
			++m_started;
		}
	}

	[[nodiscard]] std::size_t Started() const noexcept { return m_started; }

	[[nodiscard]] std::unique_lock<std::mutex> Lock()
	{
		return std::unique_lock<std::mutex>(m_mutex);
	}

	template<class Ready>
	[[nodiscard]] bool Wait(std::unique_lock<std::mutex>& lock,
		std::stop_token token, Ready ready)
	{
		// A stop request wakes an idle reaper. Already queued work is drained.
		return m_ready.wait(lock, token, ready);
	}

	void NotifyOne() noexcept { m_ready.notify_one(); }
	void NotifyAll() noexcept { m_ready.notify_all(); }

private:
	std::mutex m_mutex;
	std::condition_variable_any m_ready;
	Service m_service;
	std::size_t m_started = 0;
	std::array<std::optional<std::jthread>, Capacity> m_threads;
};

} // namespace platform::foundation
