/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "update/UpdateAutoCheckTimer.h"

#include "platform/foundation/NativeWorkerThread.h"
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <utility>

namespace update {

class UpdateAutoCheckTimer::State final : public std::enable_shared_from_this<State> {
public:
	void Start()
	{
		m_worker = platform::foundation::CNativeWorkerThread::Start<State, &State::Run>(this);
	}

	void PostDelayed(std::chrono::milliseconds delay, std::function<void()> work)
	{
		if (!work) return;
		{
			std::lock_guard guard(m_mutex);
			if (m_stopping) return;
			// Destroy the replaced callback outside the lock.
			m_pending.swap(work);
			m_dueTime = std::chrono::steady_clock::now() + delay;
			++m_generation;
		}
		m_wake.notify_one();
	}

	void Stop() noexcept
	{
		std::function<void()> abandoned;
		bool onWorker;
		{
			std::lock_guard guard(m_mutex);
			m_stopping = true;
			m_pending.swap(abandoned);
			onWorker = m_workerId == std::this_thread::get_id();
		}
		m_wake.notify_all();
		abandoned = nullptr;
		if (onWorker) return;
		std::lock_guard join(m_joinMutex);
		if (m_worker.Started()) (void)m_worker.Join();
	}

private:
	void Run()
	{
		const auto keepAlive = shared_from_this();
		std::unique_lock guard(m_mutex);
		m_workerId = std::this_thread::get_id();
		for (;;) {
			m_wake.wait(guard, [this] { return m_stopping || m_pending != nullptr; });
			if (m_stopping) return;

			// A replacement invalidates the wait even at the same due time.
			const auto generation = m_generation;
			const auto until = m_dueTime;
			// Only a timeout owns the pending callback. Stop and replacement
			// both return to the admission check with the lock reacquired.
			if (m_wake.wait_until(guard, until, [this, generation] {
				return m_stopping || m_generation != generation;
			})) continue;

			std::function<void()> due;
			m_pending.swap(due);
			guard.unlock();
			// The state machine reports failures. A throwing callback must
			// not prevent a subsequently armed timer from running.
			(void)platform::foundation::CallbackBoundary::Try(due);
			due = nullptr;
			guard.lock();
		}
	}

	std::mutex m_mutex;
	std::condition_variable m_wake;
	std::function<void()> m_pending;
	std::chrono::steady_clock::time_point m_dueTime;
	std::uint64_t m_generation = 0;
	bool m_stopping = false;
	std::thread::id m_workerId;
	std::mutex m_joinMutex;
	platform::foundation::CNativeWorkerThread m_worker;
};

UpdateAutoCheckTimer::UpdateAutoCheckTimer() : m_state(std::make_shared<State>())
{
	m_state->Start();
}

UpdateAutoCheckTimer::~UpdateAutoCheckTimer()
{
	Stop();
}

void UpdateAutoCheckTimer::PostDelayed(std::chrono::milliseconds delay, std::function<void()> work)
{
	m_state->PostDelayed(delay, std::move(work));
}

void UpdateAutoCheckTimer::Stop() noexcept
{
	const auto state = m_state;
	state->Stop();
}

} // namespace update
