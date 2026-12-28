/*! @file */
#include "pch.h"

#include "terminal/TerminalSessionRetirementService.h"
#include "terminal/TerminalWorkerRetirementService.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <new>
#include <thread>
#include <utility>

namespace {

using namespace std::chrono_literals;

template <typename Predicate>
bool WaitUntil( Predicate&& predicate, const std::chrono::milliseconds timeout = 2s )
{
	const auto deadline = std::chrono::steady_clock::now() + timeout;
	while( std::chrono::steady_clock::now() < deadline ) {
		if( predicate() ) return true;
		std::this_thread::sleep_for(1ms);
	}
	return predicate();
}

class BackendState final {
public:
	bool WaitForClose( std::chrono::milliseconds timeout )
	{
		std::unique_lock lock(m_mutex);
		return m_condition.wait_for(lock, timeout, [this] { return m_closed; });
	}

	bool Closed()
	{
		std::lock_guard lock(m_mutex);
		return m_closed;
	}

	void Close()
	{
		{
			std::lock_guard lock(m_mutex);
			if( m_closed ) return;
			m_closed = true;
			++m_closeCalls;
		}
		m_condition.notify_all();
	}

	std::size_t CloseCalls()
	{
		std::lock_guard lock(m_mutex);
		return m_closeCalls;
	}

	void WaitForRelease()
	{
		std::unique_lock lock(m_mutex);
		m_waitEntered = true;
		m_condition.notify_all();
		m_condition.wait(lock, [this] { return m_releaseExit; });
	}

	bool WaitUntilStalled()
	{
		std::unique_lock lock(m_mutex);
		return m_condition.wait_for(lock, 2s, [this] { return m_waitEntered; });
	}

	void ReleaseExit()
	{
		{
			std::lock_guard lock(m_mutex);
			m_releaseExit = true;
		}
		m_condition.notify_all();
	}

	void Wake() { m_condition.notify_all(); }

private:
	std::mutex m_mutex;
	std::condition_variable m_condition;
	bool m_closed{};
	bool m_releaseExit{};
	bool m_waitEntered{};
	std::size_t m_closeCalls{};
};

class RetirementBackend final : public terminal::ITerminalBackend {
public:
	 explicit RetirementBackend( std::shared_ptr<BackendState> state )
		: m_state(std::move(state))
	{
	}

	terminal::TerminalStartResult Start( const terminal::TerminalLaunchOptions& ) override
	{
		return terminal::TerminalStartResult::Success();
	}

	terminal::TerminalBackendReadResult ReadOutput(
		std::span<std::uint8_t>, std::chrono::milliseconds timeout ) override
	{
		return m_state->WaitForClose(std::min(timeout, 10ms))
			? terminal::TerminalBackendReadResult{ terminal::TerminalBackendReadStatus::EndOfFile, 0, 0 }
			: terminal::TerminalBackendReadResult{};
	}

	terminal::TerminalBackendWriteResult WriteInput(
		std::span<const std::uint8_t> source ) override
	{
		return m_state->Closed()
			? terminal::TerminalBackendWriteResult{ terminal::TerminalBackendWriteStatus::Closed, 0, ERROR_OPERATION_ABORTED }
			: terminal::TerminalBackendWriteResult{ terminal::TerminalBackendWriteStatus::Completed, source.size(), 0 };
	}

	terminal::TerminalBackendOperationResult Resize( terminal::TerminalSize ) override
	{
		return { true, 0 };
	}

	void RequestGracefulClose() noexcept override
	{
		m_state->Wake();
	}

	terminal::TerminalBackendExitResult WaitForExit( std::chrono::milliseconds ) noexcept override
	{
		m_state->WaitForRelease();
		return { terminal::TerminalBackendExitStatus::Exited, 0, 0 };
	}

	void ForceTerminate() noexcept override
	{
		m_state->ReleaseExit();
	}

	void Close() noexcept override
	{
		m_state->Close();
	}

private:
	std::shared_ptr<BackendState> m_state;
};

terminal::TerminalLaunchOptions LaunchOptions()
{
	terminal::TerminalLaunchOptions options{ L"C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe", {},
		{}, { 80, 24 } };
	return options;
}

struct ReleaseAtScopeExit final {
	const std::shared_ptr<BackendState> state;
	~ReleaseAtScopeExit() { state->ReleaseExit(); }
};

TEST(TerminalSessionRetirementService, UiHandoffDoesNotWaitForStalledBackend)
{
	auto& service = terminal::TerminalSessionRetirementService::Instance();
	ASSERT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));

	auto reservation = service.TryReserve();
	ASSERT_TRUE(reservation.has_value());
	auto state = std::make_shared<BackendState>();
	ReleaseAtScopeExit release{ state };
	auto session = std::make_unique<terminal::CTerminalSession>(
		std::make_unique<RetirementBackend>(state));
	ASSERT_TRUE(session->Start(LaunchOptions()).succeeded);
	ASSERT_TRUE(reservation->Observation());

	// The fake backend intentionally stalls its exit wait. The handoff is the
	// exact operation performed by the UI-owned terminal tab manager.
	const auto begin = std::chrono::steady_clock::now();
	session->BeginClose();
	const auto result = service.Handoff(session, std::move(*reservation));
	const auto elapsed = std::chrono::steady_clock::now() - begin;
	EXPECT_TRUE(result.Accepted());
	EXPECT_FALSE(session);
	EXPECT_LT(elapsed, 100ms);
	ASSERT_TRUE(state->WaitUntilStalled());
	ASSERT_TRUE(result.observation);
	EXPECT_TRUE(WaitUntil([&] {
		return result.observation->Snapshot().phase == terminal::TerminalSessionRetirementPhase::Joining;
	}));

	state->ReleaseExit();
	ASSERT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));
	const auto snapshot = result.observation->Snapshot();
	EXPECT_EQ(terminal::TerminalSessionRetirementStatus::Retired, snapshot.status);
	EXPECT_EQ(terminal::TerminalSessionRetirementPhase::Completed, snapshot.phase);
	EXPECT_EQ(terminal::TerminalSessionCloseWaitStatus::Closed, snapshot.waitStatus);
	EXPECT_EQ(1u, state->CloseCalls());
}

TEST(TerminalSessionRetirementService, CompletionDeliveryDoesNotCopyCallbacks)
{
	class Completion final {
	public:
		explicit Completion(std::shared_ptr<std::atomic<unsigned>> calls) noexcept
			: m_calls(std::move(calls)) {}
		Completion(Completion&&) noexcept = default;
		Completion(const Completion&) { throw std::bad_alloc(); }
		void operator()(terminal::TerminalSessionCompletionResult) const
		{
			m_calls->fetch_add(1u, std::memory_order_release);
		}
	private:
		std::shared_ptr<std::atomic<unsigned>> m_calls;
	};

	auto state = std::make_shared<BackendState>();
	state->ReleaseExit();
	auto calls = std::make_shared<std::atomic<unsigned>>(0u);
	auto starting = std::make_shared<std::atomic<bool>>(false);
	terminal::TerminalSessionCallbacks callbacks;
	callbacks.completed = Completion(calls);
	callbacks.stateChanged = [starting](auto phase, auto) {
		if( phase == terminal::TerminalSessionState::Starting ) {
			starting->store(true, std::memory_order_release);
		}
	};
	terminal::CTerminalSession session(
		std::make_unique<RetirementBackend>(state), std::move(callbacks));
	ASSERT_TRUE(session.Start(LaunchOptions()).succeeded);
	EXPECT_TRUE(starting->load(std::memory_order_acquire));
	session.Close();
	ASSERT_TRUE(WaitUntil([&] { return calls->load(std::memory_order_acquire) == 1u; }));
	session.Close();
	EXPECT_EQ(1u, calls->load(std::memory_order_acquire));
	EXPECT_EQ(1u, state->CloseCalls());
}

TEST(TerminalSessionRetirementService, LeaseRetainsObservationAfterHandoff)
{
	auto& service = terminal::TerminalSessionRetirementService::Instance();
	ASSERT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));
	auto state = std::make_shared<BackendState>();
	ReleaseAtScopeExit release{ state };
	auto lease = terminal::TerminalSessionRetirementLease::TryCreate();
	ASSERT_TRUE(lease);
	auto observation = lease->Observation();
	ASSERT_TRUE(observation);
	lease->Adopt(std::make_unique<terminal::CTerminalSession>(
		std::make_unique<RetirementBackend>(state)));
	ASSERT_TRUE(lease->Session()->Start(LaunchOptions()).succeeded);

	const auto result = lease->RetireNow();
	ASSERT_TRUE(result.Accepted());
	EXPECT_EQ(observation, result.observation);
	EXPECT_EQ(observation, lease->Observation());
	EXPECT_EQ(nullptr, lease->Session());
	const auto repeated = lease->RetireNow();
	EXPECT_EQ(terminal::TerminalSessionRetirementStatus::InvalidSession, repeated.status);
	EXPECT_EQ(observation, repeated.observation);
	lease.reset();
	ASSERT_TRUE(state->WaitUntilStalled());
	state->ReleaseExit();
	ASSERT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));
	ASSERT_TRUE(result.observation);
	EXPECT_EQ(terminal::TerminalSessionRetirementPhase::Completed,
		result.observation->Snapshot().phase);
	EXPECT_EQ(1u, state->CloseCalls());
}

TEST(TerminalSessionRetirementService, AdmissionIsBoundedBeforeAnyHandoff)
{
	auto& service = terminal::TerminalSessionRetirementService::Instance();
	ASSERT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));
	std::array<std::optional<terminal::TerminalSessionRetirementService::Reservation>,
		terminal::TerminalSessionRetirementService::kMaximumSessions> reservations;
	for( auto& reservation : reservations ) {
		reservation = service.TryReserve();
		ASSERT_TRUE(reservation.has_value());
	}
	EXPECT_FALSE(service.TryReserve().has_value());
	EXPECT_EQ(terminal::TerminalSessionRetirementService::kMaximumSessions,
		service.ReservedOrPendingCount());
	for( auto& reservation : reservations ) reservation.reset();
	EXPECT_EQ(0u, service.ReservedOrPendingCount());
}

TEST(TerminalWorkerRetirementService, JoinsAWorkerThroughTheBoundedReaper)
{
	auto& service = terminal::TerminalWorkerRetirementService::Instance();
	ASSERT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));
	auto reservation = service.TryReserve();
	ASSERT_TRUE(reservation.has_value());
	std::atomic<bool> finished{ false };
	auto lifetime = std::make_shared<int>(42);
	std::thread worker([&] {
		std::this_thread::sleep_for(10ms);
		finished.store(true, std::memory_order_release);
	});

	const auto status = service.Retire(std::move(worker), std::move(*reservation), lifetime);
	EXPECT_EQ(terminal::TerminalWorkerRetirementStatus::Retired, status);
	ASSERT_TRUE(WaitUntil([&] { return finished.load(std::memory_order_acquire); }));
	ASSERT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));
}

TEST(TerminalWorkerRetirementService, LeaseTransfersJoinAndLifetimeTogether)
{
	auto& service = terminal::TerminalWorkerRetirementService::Instance();
	ASSERT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));
	auto reservation = service.TryReserve();
	ASSERT_TRUE(reservation);
	terminal::TerminalWorkerLease worker(std::move(*reservation));
	auto lifetime = std::make_shared<std::atomic<unsigned>>(0u);
	std::weak_ptr<std::atomic<unsigned>> observed = lifetime;
	ASSERT_TRUE(worker.TryStart([count = lifetime.get()]() noexcept {
		count->fetch_add(1u, std::memory_order_release);
	}, lifetime));
	lifetime.reset();
	EXPECT_FALSE(worker.TryStart([]() noexcept {}, {}));
	terminal::TerminalWorkerLease waiter(std::move(worker));
	EXPECT_FALSE(worker.Active());
	EXPECT_TRUE(waiter.Active());
	EXPECT_FALSE(observed.expired());
	waiter.Join();
	EXPECT_FALSE(waiter.Active());
	EXPECT_TRUE(observed.expired());
	EXPECT_EQ(0u, service.ReservedOrPendingCount());
	EXPECT_FALSE(waiter.TryStart([]() noexcept {}, {}));
}

TEST(TerminalWorkerRetirementService, AdmissionFailureCanCloseFromStartingCallback)
{
	auto& service = terminal::TerminalWorkerRetirementService::Instance();
	ASSERT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));
	std::array<std::optional<terminal::TerminalWorkerRetirementService::Reservation>,
		terminal::TerminalWorkerRetirementService::kMaximumWorkers> reservations;
	for( auto& slot : reservations ) {
		slot = service.TryReserve();
		ASSERT_TRUE(slot);
	}

	terminal::CTerminalSession* current = nullptr;
	std::optional<terminal::TerminalSessionCloseResult> callbackResult;
	bool sawClosing = false;
	auto state = std::make_shared<BackendState>();
	terminal::TerminalSessionCallbacks callbacks;
	callbacks.stateChanged = [&](auto phase, auto) {
		if( phase == terminal::TerminalSessionState::Starting ) {
			current->BeginClose();
		} else if( phase == terminal::TerminalSessionState::Closing ) {
			sawClosing = true;
			callbackResult.emplace(current->WaitForClose(std::chrono::steady_clock::now() + 1ms));
		}
	};
	terminal::CTerminalSession session(
		std::make_unique<RetirementBackend>(state), std::move(callbacks));
	current = &session;
	const auto start = session.Start(LaunchOptions());
	EXPECT_FALSE(start.succeeded);
	EXPECT_EQ(std::uint32_t{ ERROR_CANCELLED }, start.errorCode);
	EXPECT_TRUE(sawClosing);
	EXPECT_EQ(terminal::TerminalSessionCloseWaitStatus::InProgress, callbackResult.value().status);
	EXPECT_TRUE(session.WaitForClose(std::chrono::steady_clock::now() + 2s).IsQuiescent());
	EXPECT_EQ(terminal::TerminalSessionState::Exited, session.GetState());
	EXPECT_EQ(0u, state->CloseCalls());
	for( auto& slot : reservations ) slot.reset();
	EXPECT_EQ(0u, service.ReservedOrPendingCount());
}

TEST(TerminalWorkerRetirementService, RunsFallbackTaskThroughBoundedReaper)
{
	auto& service = terminal::TerminalWorkerRetirementService::Instance();
	ASSERT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));
	auto reservation = service.TryReserve();
	ASSERT_TRUE(reservation.has_value());
	std::atomic<bool> started{ false };
	std::atomic<bool> finished{ false };
	const auto status = service.RetireTask(
		std::move(*reservation),
		[&] {
			started.store(true, std::memory_order_release);
			std::this_thread::sleep_for(10ms);
			finished.store(true, std::memory_order_release);
		});
	EXPECT_EQ(terminal::TerminalWorkerRetirementStatus::Retired, status);
	ASSERT_TRUE(WaitUntil([&] { return started.load(std::memory_order_acquire); }));
	ASSERT_TRUE(WaitUntil([&] { return finished.load(std::memory_order_acquire); }));
	ASSERT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));
}

TEST(TerminalWorkerRetirementService, SessionDestructionDoesNotWaitForBackendExit)
{
	auto& service = terminal::TerminalWorkerRetirementService::Instance();
	ASSERT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));
	auto state = std::make_shared<BackendState>();
	ReleaseAtScopeExit release{ state };
	auto session = std::make_unique<terminal::CTerminalSession>(
		std::make_unique<RetirementBackend>(state));
	ASSERT_TRUE(session->Start(LaunchOptions()).succeeded);

	const auto begin = std::chrono::steady_clock::now();
	session.reset();
	const auto elapsed = std::chrono::steady_clock::now() - begin;
	EXPECT_LT(elapsed, 100ms);
	ASSERT_TRUE(state->WaitUntilStalled());

	state->ReleaseExit();
	ASSERT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));
	EXPECT_EQ(1u, state->CloseCalls());
}

} // namespace
