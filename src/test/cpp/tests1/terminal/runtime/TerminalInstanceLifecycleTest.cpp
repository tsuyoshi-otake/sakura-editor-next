/*! @file */
#include "pch.h"

#include "terminal/runtime/TerminalInstance.h"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <utility>

namespace {

using namespace std::chrono_literals;

class FakeBackendState final {
public:
	explicit FakeBackendState(terminal::TerminalStartResult result = terminal::TerminalStartResult::Success())
		: startResult(std::move(result)) {}

	std::size_t StartCalls()
	{
		const std::lock_guard lock(mutex);
		return startCalls;
	}

	std::size_t CloseCalls()
	{
		const std::lock_guard lock(mutex);
		return closeCalls;
	}

private:
	friend class FakeTerminalBackend;
	const terminal::TerminalStartResult startResult;
	std::mutex mutex;
	std::condition_variable condition;
	bool closed{};
	std::size_t startCalls{};
	std::size_t closeCalls{};
};

class FakeTerminalBackend final : public terminal::ITerminalBackend {
public:
	explicit FakeTerminalBackend(std::shared_ptr<FakeBackendState> state)
		: m_state(std::move(state))
	{
	}

	terminal::TerminalStartResult Start(const terminal::TerminalLaunchOptions&) override
	{
		const std::lock_guard lock(m_state->mutex);
		++m_state->startCalls;
		return m_state->startResult;
	}

	terminal::TerminalBackendReadResult ReadOutput(
		std::span<std::uint8_t>, std::chrono::milliseconds timeout) override
	{
		std::unique_lock lock(m_state->mutex);
		m_state->condition.wait_for(lock, timeout, [&] { return m_state->closed; });
		return m_state->closed
			? terminal::TerminalBackendReadResult{ terminal::TerminalBackendReadStatus::EndOfFile, 0, 0 }
			: terminal::TerminalBackendReadResult{};
	}

	terminal::TerminalBackendWriteResult WriteInput(std::span<const std::uint8_t> source) override
	{
		const std::lock_guard lock(m_state->mutex);
		return m_state->closed
			? terminal::TerminalBackendWriteResult{ terminal::TerminalBackendWriteStatus::Closed, 0, ERROR_OPERATION_ABORTED }
			: terminal::TerminalBackendWriteResult{ terminal::TerminalBackendWriteStatus::Completed, source.size(), 0 };
	}

	terminal::TerminalBackendOperationResult Resize(terminal::TerminalSize) override
	{
		return { true, 0 };
	}

	void RequestGracefulClose() noexcept override
	{
		m_state->condition.notify_all();
	}

	terminal::TerminalBackendExitResult WaitForExit(std::chrono::milliseconds) noexcept override
	{
		return { terminal::TerminalBackendExitStatus::Exited, 0, 0 };
	}

	void ForceTerminate() noexcept override
	{
		m_state->condition.notify_all();
	}

	void Close() noexcept override
	{
		{
			const std::lock_guard lock(m_state->mutex);
			if (m_state->closed) return;
			m_state->closed = true;
			++m_state->closeCalls;
		}
		m_state->condition.notify_all();
	}

private:
	std::shared_ptr<FakeBackendState> m_state;
};

terminal::TerminalCreateRequest MakeRequest(const std::uint64_t sessionId)
{
	terminal::TerminalLaunchOptions launch{ L"fake-terminal.exe", {}, {}, { 80, 25 } };
	return terminal::TerminalCreateRequest::Interactive({}, { sessionId }, {}, {}, std::move(launch));
}

terminal::TerminalRuntimeSessionFactory MakeFactory(
	const std::shared_ptr<FakeBackendState>& state,
	const std::shared_ptr<terminal::TerminalSessionCallbacks>& callbacksCopy = {})
{
	return [state, callbacksCopy](terminal::TerminalSessionCallbacks callbacks) {
		if (callbacksCopy) *callbacksCopy = callbacks;
		return std::make_unique<terminal::CTerminalSession>(
			std::make_unique<FakeTerminalBackend>(state), std::move(callbacks));
	};
}

terminal::TerminalInstance MakeInstance(
	const std::uint64_t id,
	const std::shared_ptr<FakeBackendState>& state,
	terminal::TerminalInstanceEventCallback callback = {})
{
	terminal::TerminalRuntimeGeneration runtimeGeneration{ 1 };
	terminal::TerminalInstanceDependencies dependencies{ MakeFactory(state), {} };
	return terminal::TerminalInstance(
		terminal::TerminalInstanceId{ id }, runtimeGeneration, id, MakeRequest(id),
		std::move(dependencies), std::move(callback));
}

TEST(TerminalInstanceLifecycle, CompletionBeforeOutputStillOwnsARevision)
{
	const terminal::TerminalInstanceOutcome pending;
	EXPECT_FALSE(pending.IsQuiescent());
	EXPECT_FALSE(pending.FinalContentRevision().has_value());
	const auto completed = terminal::TerminalInstanceOutcome::AfterQuiescence(
		terminal::TerminalInstanceOutcomeKind::StartFailed, {}, {}, ERROR_INVALID_PARAMETER);
	EXPECT_TRUE(completed.IsQuiescent());
	ASSERT_TRUE(completed.FinalContentRevision().has_value());
	EXPECT_EQ(0u, completed.FinalContentRevision()->value);
	EXPECT_EQ(ERROR_INVALID_PARAMETER, completed.PlatformErrorCode().value_or(0));
}

TEST(TerminalInstanceLifecycle, ReservedClosePublishesOneTerminalCancellation)
{
	auto backendState = std::make_shared<FakeBackendState>();
	auto instance = MakeInstance(1, backendState);

	EXPECT_EQ(terminal::TerminalInstanceState::Reserved, instance.State());
	instance.RequestCancel();

	ASSERT_EQ(terminal::TerminalInstanceState::Terminalized, instance.State());
	const auto outcome = instance.Outcome();
	ASSERT_TRUE(outcome.has_value());
	EXPECT_EQ(terminal::TerminalInstanceOutcomeKind::StartCancelled, outcome->Kind());
	EXPECT_TRUE(outcome->IsQuiescent());
	EXPECT_EQ(0u, backendState->StartCalls());
	EXPECT_TRUE(instance.Start().Cancelled());
}

TEST(TerminalInstanceLifecycle, StartFailureIsTypedAndQuiesced)
{
	auto backendState = std::make_shared<FakeBackendState>(
		terminal::TerminalStartResult::Failure(ERROR_FILE_NOT_FOUND, L"fake backend failure"));
	std::atomic<unsigned> completed{};
	auto instance = MakeInstance(2, backendState, [&](const terminal::TerminalInstanceEvent& event) {
		if (event.kind == terminal::TerminalInstanceEventKind::Completed) completed.fetch_add(1);
	});

	const auto start = instance.Start();
	EXPECT_EQ(terminal::TerminalInstanceStartStatus::StartFailed, start.status);
	EXPECT_EQ(ERROR_FILE_NOT_FOUND, start.errorCode);
	EXPECT_EQ(terminal::TerminalInstanceState::Terminalized, instance.State());
	const auto outcome = instance.Outcome();
	ASSERT_TRUE(outcome.has_value());
	EXPECT_EQ(terminal::TerminalInstanceOutcomeKind::StartFailed, outcome->Kind());
	EXPECT_EQ(ERROR_FILE_NOT_FOUND, outcome->PlatformErrorCode().value_or(0));
	EXPECT_TRUE(outcome->IsQuiescent());
	EXPECT_EQ(1u, completed.load());
}

TEST(TerminalInstanceLifecycle, FactoryFaultCommitsOnceWithoutCopyingTheObserver)
{
	struct Observer final {
		explicit Observer(unsigned& calls) : completed(calls) {}
		Observer(Observer&&) = default;
		Observer(const Observer& source) : completed(source.completed) { throw ERROR_INVALID_FUNCTION; }

		void operator()(const terminal::TerminalInstanceEvent& event) const
		{
			if (event.kind == terminal::TerminalInstanceEventKind::Completed) ++completed;
			else throw ERROR_CANCELLED;
		}
	private:
		unsigned& completed;
	};
	unsigned completed = 0;
	terminal::TerminalInstanceDependencies dependencies{ [](terminal::TerminalSessionCallbacks) -> std::unique_ptr<terminal::CTerminalSession> {
		throw ERROR_GEN_FAILURE;
	}, {} };
	terminal::TerminalInstance instance(terminal::TerminalInstanceId{ 6 }, terminal::TerminalRuntimeGeneration{ 1 },
		6, MakeRequest(6), std::move(dependencies), Observer{ completed });
	const auto start = instance.Start();
	EXPECT_EQ(terminal::TerminalInstanceStartStatus::StartFailed, start.status);
	EXPECT_EQ(ERROR_UNHANDLED_EXCEPTION, start.errorCode);
	instance.Close();
	const auto outcome = instance.Outcome();
	ASSERT_TRUE(outcome);
	EXPECT_EQ(terminal::TerminalInstanceOutcomeKind::StartFailed, outcome->Kind());
	EXPECT_EQ(ERROR_UNHANDLED_EXCEPTION, outcome->PlatformErrorCode().value_or(0));
	EXPECT_TRUE(outcome->IsQuiescent());
	EXPECT_EQ(1u, completed);
}

TEST(TerminalInstanceLifecycle, DestructionFromStartingEventCancelsBeforeBackendLaunch)
{
	const auto backend = std::make_shared<FakeBackendState>();
	unsigned completed = 0;
	std::unique_ptr<terminal::TerminalInstance> instance;
	terminal::TerminalInstanceDependencies dependencies{ MakeFactory(backend), {} };
	instance = std::make_unique<terminal::TerminalInstance>(terminal::TerminalInstanceId{ 7 },
		terminal::TerminalRuntimeGeneration{ 1 }, 7, MakeRequest(7), std::move(dependencies),
		[&](const terminal::TerminalInstanceEvent& event) {
			if (event.state == terminal::TerminalInstanceState::Starting) instance.reset();
			if (event.kind == terminal::TerminalInstanceEventKind::Completed) ++completed;
		});
	const auto start = instance->Start();
	EXPECT_TRUE(start.Cancelled());
	EXPECT_FALSE(instance);
	EXPECT_EQ(0u, backend->StartCalls());
	EXPECT_EQ(1u, completed);
}

TEST(TerminalInstanceLifecycle, CloseRequestedDuringReservationCancelsBeforeFactory)
{
	auto backendState = std::make_shared<FakeBackendState>();
	std::atomic<bool> requested{};
	terminal::TerminalInstance* current = nullptr;
	terminal::TerminalRuntimeSessionFactory factory = MakeFactory(backendState);
	terminal::TerminalInstanceDependencies dependencies{ [factory, &current, &requested](terminal::TerminalSessionCallbacks callbacks) {
		return factory(std::move(callbacks));
	}, {} };
	auto instance = std::make_unique<terminal::TerminalInstance>(
		terminal::TerminalInstanceId{ 3 }, terminal::TerminalRuntimeGeneration{ 1 }, 3,
		MakeRequest(3), std::move(dependencies), [&](const terminal::TerminalInstanceEvent& event) {
			if (event.kind == terminal::TerminalInstanceEventKind::StateChanged
				&& event.state == terminal::TerminalInstanceState::Starting
				&& !requested.exchange(true)) {
				current->RequestCancel();
			}
		});
	current = instance.get();

	const auto start = instance->Start();
	EXPECT_TRUE(start.Cancelled());
	EXPECT_EQ(terminal::TerminalInstanceState::Terminalized, instance->State());
	EXPECT_EQ(0u, backendState->StartCalls());
	ASSERT_TRUE(instance->Outcome().has_value());
	EXPECT_EQ(terminal::TerminalInstanceOutcomeKind::StartCancelled, instance->Outcome()->Kind());
}

TEST(TerminalInstanceLifecycle, ExplicitClosePublishesOneClosedOutcome)
{
	auto backendState = std::make_shared<FakeBackendState>();
	std::atomic<unsigned> completed{};
	auto instance = MakeInstance(4, backendState, [&](const terminal::TerminalInstanceEvent& event) {
		if (event.kind == terminal::TerminalInstanceEventKind::Completed) completed.fetch_add(1);
	});

	ASSERT_TRUE(instance.Start().Succeeded());
	const auto close = instance.WaitForClose(std::chrono::steady_clock::now() + 2s);
	EXPECT_EQ(terminal::TerminalInstanceCloseWaitStatus::Closed, close.status);
	ASSERT_TRUE(close.outcome.has_value());
	EXPECT_EQ(terminal::TerminalInstanceOutcomeKind::Closed, close.outcome->Kind());
	EXPECT_TRUE(close.outcome->IsQuiescent());
	EXPECT_EQ(terminal::TerminalInstanceState::Terminalized, instance.State());
	EXPECT_EQ(1u, completed.load());
	EXPECT_EQ(1u, backendState->CloseCalls());
	EXPECT_EQ(terminal::TerminalInstanceCloseWaitStatus::Closed,
		instance.WaitForClose(std::chrono::steady_clock::now() + 1s).status);
	EXPECT_EQ(1u, completed.load());
}

TEST(TerminalInstanceLifecycle, LateSessionCallbackIsFencedAfterInstanceDestruction)
{
	auto backendState = std::make_shared<FakeBackendState>();
	auto callbacksCopy = std::make_shared<terminal::TerminalSessionCallbacks>();
	std::atomic<unsigned> events{};
	terminal::TerminalInstanceDependencies dependencies{ MakeFactory(backendState, callbacksCopy), {} };
	{
		terminal::TerminalInstance instance(
			terminal::TerminalInstanceId{ 5 }, terminal::TerminalRuntimeGeneration{ 1 }, 5,
			MakeRequest(5), std::move(dependencies), [&](const terminal::TerminalInstanceEvent&) {
				events.fetch_add(1);
			});
		ASSERT_TRUE(instance.Start().Succeeded());
		instance.Close();
	}
	const auto before = events.load();
	ASSERT_TRUE(callbacksCopy->outputAvailable);
	ASSERT_TRUE(callbacksCopy->stateChanged);
	ASSERT_TRUE(callbacksCopy->completed);
	callbacksCopy->outputAvailable();
	callbacksCopy->stateChanged(terminal::TerminalSessionState::Running, 0);
	callbacksCopy->completed({ terminal::TerminalSessionCompletionKind::Closed, 0, 0 });
	EXPECT_EQ(before, events.load());
}

} // namespace
