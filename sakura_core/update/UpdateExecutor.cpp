/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "update/UpdateExecutor.h"

#include "platform/foundation/NativeWorkerThread.h"
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

namespace update {

class UpdateWorkerExecutor::State final : public std::enable_shared_from_this<State> {
public:
	explicit State(std::size_t maximum) : m_maximum(maximum == 0 ? 1 : maximum) {}

	void Start()
	{
		m_worker = platform::foundation::CNativeWorkerThread::Start<State, &State::Run>(this);
	}

	void Post(std::function<void()> work)
	{
		if (!work) return;
		{
			std::lock_guard guard(m_mutex);
			if (m_stopping || m_queue.size() >= m_maximum) return;
			m_queue.push_back(std::move(work));
		}
		m_posted.notify_one();
	}

	void Stop() noexcept
	{
		bool first;
		bool onWorker;
		{
			std::lock_guard guard(m_mutex);
			first = !std::exchange(m_stopping, true);
			onWorker = m_workerId == std::this_thread::get_id();
		}
		m_posted.notify_all();
		m_drained.notify_all();
		// All queue access checks m_stopping first. Only the first caller
		// releases abandoned work, whose captures can reenter Stop.
		if (first) m_queue.clear();
		if (onWorker) return;
		std::lock_guard join(m_joinMutex);
		if (m_worker.Started()) (void)m_worker.Join();
	}

	void Drain()
	{
		std::unique_lock guard(m_mutex);
		if (m_workerId == std::this_thread::get_id()) return;
		m_drained.wait(guard, [this] { return !m_executing && (m_stopping || m_queue.empty()); });
	}

private:
	void Run()
	{
		const auto keepAlive = shared_from_this();
		std::unique_lock guard(m_mutex);
		m_workerId = std::this_thread::get_id();
		for (;;) {
			m_posted.wait(guard, [this] { return m_stopping || !m_queue.empty(); });
			if (m_stopping) return;
			std::function<void()> work;
			work.swap(m_queue.front());
			m_queue.pop_front();
			m_executing = true;
			guard.unlock();

			// A failed operation must still retire its slot and wake Drain.
			(void)platform::foundation::CallbackBoundary::Try(work);
			work = nullptr;

			guard.lock();
			m_executing = false;
			m_drained.notify_all();
		}
	}

	std::mutex m_mutex;
	std::condition_variable m_posted;
	std::condition_variable m_drained;
	std::deque<std::function<void()>> m_queue;
	const std::size_t m_maximum;
	bool m_stopping = false;
	bool m_executing = false;
	std::thread::id m_workerId;
	std::mutex m_joinMutex;
	platform::foundation::CNativeWorkerThread m_worker;
};

UpdateWorkerExecutor::UpdateWorkerExecutor(std::size_t maximumQueuedItems)
	: m_state(std::make_shared<State>(maximumQueuedItems))
{
	m_state->Start();
}

UpdateWorkerExecutor::~UpdateWorkerExecutor()
{
	Stop();
}

void UpdateWorkerExecutor::Post(std::function<void()> work)
{
	m_state->Post(std::move(work));
}

void UpdateWorkerExecutor::Stop() noexcept
{
	const auto state = m_state;
	state->Stop();
}

void UpdateWorkerExecutor::Drain()
{
	m_state->Drain();
}

} // namespace update
