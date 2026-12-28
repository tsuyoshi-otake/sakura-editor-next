/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "terminal/runtime/TerminalRuntimeService.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <thread>

namespace {

using namespace std::chrono_literals;

class FakeBackendState final {
public:
	explicit FakeBackendState(terminal::TerminalStartResult result = terminal::TerminalStartResult::Success())
		: startResult(std::move(result)) {}

	bool WaitForInput(std::uint8_t value)
	{
		std::unique_lock lock(mutex);
		return condition.wait_for(lock, 2s, [&] {
			return std::find(input.begin(), input.end(), value) != input.end();
		});
	}
	[[nodiscard]] std::size_t CountInput(std::uint8_t value)
	{
		const std::lock_guard lock(mutex);
		return static_cast<std::size_t>(std::count(input.begin(), input.end(), value));
	}
	[[nodiscard]] terminal::TerminalLaunchOptions Launch()
	{
		const std::lock_guard lock(mutex);
		return launch;
	}
	[[nodiscard]] std::size_t Starts()
	{
		const std::lock_guard lock(mutex);
		return startCalls;
	}
	[[nodiscard]] bool Closed()
	{
		const std::lock_guard lock(mutex);
		return closed;
	}
	void SetIdentity(terminal::TerminalBackendProcessIdentity identity)
	{
		const std::lock_guard lock(mutex);
		processIdentity.emplace(identity);
	}
	void Close()
	{
		{
			const std::lock_guard lock(mutex);
			closed = true;
		}
		condition.notify_all();
	}

private:
	friend class FakeTerminalBackend;
	std::mutex mutex{};
	std::condition_variable condition;
	const terminal::TerminalStartResult startResult;
	terminal::TerminalLaunchOptions launch;
	std::optional<terminal::TerminalBackendProcessIdentity> processIdentity;
	std::vector<std::uint8_t> input;
	bool closed{};
	std::size_t startCalls{};
};

class EventReceiver final {
public:
	explicit EventReceiver(terminal::TerminalRuntimeEventCallback callback)
		: m_callback(std::move(callback)) {}
	void Receive(const terminal::TerminalInstanceEvent& event) { m_callback(event); }
private:
	const terminal::TerminalRuntimeEventCallback m_callback;
};

class FakeTerminalBackend final : public terminal::ITerminalBackend {
public:
	explicit FakeTerminalBackend(std::shared_ptr<FakeBackendState> state)
		: m_state(std::move(state))
	{
	}

	terminal::TerminalStartResult Start(const terminal::TerminalLaunchOptions& options) override
	{
		const std::lock_guard lock(m_state->mutex);
		m_state->launch = options;
		++m_state->startCalls;
		return m_state->startResult;
	}

	terminal::TerminalBackendReadResult ReadOutput(
		std::span<std::uint8_t> destination, std::chrono::milliseconds timeout) override
	{
		std::unique_lock lock(m_state->mutex);
		m_state->condition.wait_for(lock, timeout, [&] { return m_state->closed; });
		if (m_state->closed) {
			return { terminal::TerminalBackendReadStatus::EndOfFile, 0, 0 };
		}
		static_cast<void>(destination);
		return {};
	}

	terminal::TerminalBackendWriteResult WriteInput(std::span<const std::uint8_t> source) override
	{
		const std::lock_guard lock(m_state->mutex);
		if (m_state->closed) {
			return { terminal::TerminalBackendWriteStatus::Closed, 0, ERROR_OPERATION_ABORTED };
		}
		m_state->input.insert(m_state->input.end(), source.begin(), source.end());
		m_state->condition.notify_all();
		return { terminal::TerminalBackendWriteStatus::Completed, source.size(), 0 };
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
		m_state->Close();
	}

	std::optional<terminal::TerminalBackendProcessIdentity> GetProcessIdentity() const noexcept override
	{
		const std::lock_guard lock(m_state->mutex);
		return m_state->processIdentity;
	}

	bool OwnsProcess(
		const std::uint32_t processId, const std::uint64_t creationTime) const noexcept override
	{
		const std::lock_guard lock(m_state->mutex);
		return m_state->processIdentity
			&& m_state->processIdentity->processId == processId
			&& m_state->processIdentity->creationTime == creationTime;
	}

private:
	std::shared_ptr<FakeBackendState> m_state;
};

terminal::HarnessOperationId Operation(const std::uint8_t value)
{
	terminal::HarnessOperationId operation;
	operation.value[0] = value;
	return operation;
}

terminal::TerminalRuntimeSessionFactory Factory(const std::shared_ptr<FakeBackendState>& state)
{
	return [state](terminal::TerminalSessionCallbacks callbacks) {
		return std::make_unique<terminal::CTerminalSession>(
			std::make_unique<FakeTerminalBackend>(state), std::move(callbacks));
	};
}

terminal::TerminalCreateRequest CreateRequest(const std::uint8_t operation)
{
	terminal::TerminalLaunchOptions launch{ L"fake-terminal.exe", {}, {}, { 80, 24 } };
	return terminal::TerminalCreateRequest::Interactive(Operation(operation), { 1 }, {}, {}, std::move(launch));
}

TEST(TerminalRuntimeService, DecoratorReceivesReservedIdentityAndInstanceIsOwned)
{
	auto backendState = std::make_shared<FakeBackendState>();
	auto boundCreateSession = Factory(backendState);
	terminal::TerminalInstanceId decoratedId;
	std::uint64_t decoratedGeneration{};
	auto boundDecorateLaunch = [&](const terminal::TerminalCreateRequest& request,
		terminal::TerminalLaunchOptions& launch) {
			decoratedId = request.InstanceId();
			decoratedGeneration = request.InstanceGeneration();
			launch.OverrideEnvironment({ L"SAKURA_TERMINAL_TARGET", L"runtime-test" });
	};

	terminal::TerminalRuntimeServiceDependencies dependencies{
		std::move(boundCreateSession), {}, std::move(boundDecorateLaunch),
		{}, {}, {}, { 80, 24 } };
	terminal::CTerminalRuntimeService service(std::move(dependencies));
	const auto result = service.CreateInstance(CreateRequest(1));
	ASSERT_TRUE(result.Succeeded());
	EXPECT_EQ(result.instanceId, decoratedId);
	EXPECT_EQ(result.instanceGeneration, decoratedGeneration);
	EXPECT_NE(0U, decoratedGeneration);
	{
		const auto launch = backendState->Launch();
		EXPECT_EQ(L"runtime-test", launch.EnvironmentOverrides().front().Value().value());
	}

	const auto snapshot = service.Snapshot({ service.Instance(result.instanceId)->Snapshot().Coordinate() });
	ASSERT_TRUE(snapshot.snapshot.has_value());
	EXPECT_EQ(result.instanceId, snapshot.snapshot->Coordinate().instanceId);
	EXPECT_EQ(terminal::TerminalInstanceState::Running, snapshot.snapshot->activity.state);

	service.BeginCloseInstance(result.instanceId, terminal::TerminalInstanceCloseReason::Explicit);
	EXPECT_EQ(terminal::TerminalInstanceCloseWaitStatus::Closed,
		service.WaitForInstanceClose(result.instanceId, std::chrono::steady_clock::now() + 2s).status);
}

TEST(TerminalRuntimeService, FailedInitialStartRollsBackTopologyAndKeepsOutcome)
{
	auto backendState = std::make_shared<FakeBackendState>(
		terminal::TerminalStartResult::Failure(ERROR_FILE_NOT_FOUND, L"fake failure"));
	terminal::TerminalRuntimeService service(Factory(backendState));

	const terminal::TerminalSessionCreateRequest request{ .operationId = Operation(2), .name = "failed" };
	const auto result = service.CreateSession(request);
	EXPECT_EQ(terminal::TerminalRuntimeOperationCode::InternalError, result.code);
	ASSERT_TRUE(result.instanceId.has_value());
	const auto topology = service.CollectionSnapshot();
	ASSERT_TRUE(topology.has_value());
	EXPECT_TRUE(topology->Sessions().empty());
	const auto* instance = service.Instance(*result.instanceId);
	ASSERT_NE(nullptr, instance);
	ASSERT_TRUE(instance->Outcome().has_value());
	EXPECT_EQ(terminal::TerminalInstanceOutcomeKind::StartFailed, instance->Outcome()->Kind());
}

TEST(TerminalRuntimeService, LaunchAndListenerFaultsPreserveFailureAndSubsequentDelivery)
{
	const auto backend = std::make_shared<FakeBackendState>();
	auto boundCreateSession = Factory(backend);
	auto boundDecorateLaunch = [](const terminal::TerminalCreateRequest&, terminal::TerminalLaunchOptions& launch) {
		launch.SetCommand(L"partially-decorated.exe", launch.Arguments());
		throw ERROR_GEN_FAILURE;
	};
	terminal::TerminalRuntimeServiceDependencies dependencies{
		std::move(boundCreateSession), {}, std::move(boundDecorateLaunch),
		{}, {}, {}, { 80, 24 } };
	terminal::CTerminalRuntimeService service(std::move(dependencies));
	unsigned failedCalls = 0;
	const auto faulty = std::make_shared<EventReceiver>([&](const terminal::TerminalInstanceEvent& event) {
		if (event.kind != terminal::TerminalInstanceEventKind::Completed) return;
		++failedCalls;
		throw ERROR_CANCELLED;
	});
	auto first = service.ObserveEvents(faulty, &EventReceiver::Receive);
	std::optional<terminal::TerminalInstanceOutcome> observed;
	const auto receiver = std::make_shared<EventReceiver>([&](const terminal::TerminalInstanceEvent& event) {
		if (event.kind != terminal::TerminalInstanceEventKind::Completed) return;
		// A synchronous observer may consult the committed outcome immediately.
		observed = service.WaitForInstanceClose(event.coordinate.instanceId, std::chrono::steady_clock::now()).outcome;
	});
	auto second = service.ObserveEvents(receiver, &EventReceiver::Receive);
	ASSERT_TRUE(first && second);
	const auto result = service.CreateInstance(CreateRequest(50));
	EXPECT_EQ(terminal::TerminalRuntimeOperationCode::InternalError, result.code);
	ASSERT_TRUE(result.outcome);
	EXPECT_EQ(terminal::TerminalInstanceOutcomeKind::StartFailed, result.outcome->Kind());
	EXPECT_EQ(ERROR_INVALID_PARAMETER, result.outcome->PlatformErrorCode().value_or(0));
	EXPECT_EQ(0u, backend->Starts());
	EXPECT_EQ(1u, failedCalls);
	ASSERT_TRUE(observed);
	EXPECT_EQ(result.outcome->Kind(), observed->Kind());
	EXPECT_EQ(result.outcome->PlatformErrorCode(), observed->PlatformErrorCode());
	EXPECT_TRUE(observed->IsQuiescent());
}

TEST(TerminalRuntimeService, ShutdownDuringLaunchDecorationNeverPublishesTheReservation)
{
	const auto backend = std::make_shared<FakeBackendState>();
	auto boundCreateSession = Factory(backend);
	terminal::CTerminalRuntimeService* owner = nullptr;
	auto boundDecorateLaunch = [&](const terminal::TerminalCreateRequest&, terminal::TerminalLaunchOptions&) {
		owner->BeginClose();
	};
	terminal::TerminalRuntimeServiceDependencies dependencies{
		std::move(boundCreateSession), {}, std::move(boundDecorateLaunch),
		{}, {}, {}, { 80, 24 } };
	terminal::CTerminalRuntimeService service(std::move(dependencies));
	owner = &service;
	unsigned events = 0;
	const auto receiver = std::make_shared<EventReceiver>([&](const terminal::TerminalInstanceEvent&) { ++events; });
	auto registration = service.ObserveEvents(receiver, &EventReceiver::Receive);
	ASSERT_TRUE(registration);
	const auto result = service.CreateInstance(CreateRequest(51));
	EXPECT_EQ(terminal::TerminalRuntimeOperationCode::ServerStopping, result.code);
	EXPECT_FALSE(service.AcquireProjection(result.instanceId));
	EXPECT_EQ(0u, backend->Starts());
	EXPECT_EQ(0u, events);
	EXPECT_EQ(terminal::TerminalRuntimeCloseWaitStatus::Closed,
		service.WaitForClose(std::chrono::steady_clock::now() + 2s).status);
}

TEST(TerminalRuntimeService, ReleasingTheRuntimeFromLaunchStillRollsBackTheSession)
{
	const auto backend = std::make_shared<FakeBackendState>();
	std::unique_ptr<terminal::CTerminalRuntimeService> owner;
	auto boundCreateSession = Factory(backend);
	auto boundDecorateLaunch = [&](const terminal::TerminalCreateRequest&, terminal::TerminalLaunchOptions&) {
		owner.reset();
	};
	terminal::TerminalRuntimeServiceDependencies dependencies{
		std::move(boundCreateSession), {}, std::move(boundDecorateLaunch),
		{}, {}, {}, { 80, 24 } };
	owner = std::make_unique<terminal::CTerminalRuntimeService>(std::move(dependencies));
	const terminal::TerminalSessionCreateRequest request{ .operationId = Operation(52), .launch = CreateRequest(52).Launch() };
	const auto result = owner->CreateSession(request);
	EXPECT_FALSE(owner);
	EXPECT_EQ(terminal::TerminalRuntimeOperationCode::ServerStopping, result.code);
	EXPECT_EQ(0u, backend->Starts());
}

TEST(TerminalRuntimeService, ReleasingTheRuntimeFromClosingStillFinishesRemoval)
{
	const auto backend = std::make_shared<FakeBackendState>();
	auto owner = std::make_unique<terminal::CTerminalRuntimeService>(Factory(backend));
	const terminal::TerminalSessionCreateRequest request{ .operationId = Operation(53), .launch = CreateRequest(53).Launch() };
	const auto created = owner->CreateSession(request);
	ASSERT_TRUE(created.sessionId);
	const auto released = std::make_shared<std::atomic<bool>>(false);
	const auto completed = std::make_shared<std::promise<void>>();
	const auto deliveries = std::make_shared<std::atomic<unsigned>>(0);
	auto delivered = completed->get_future();
	const auto receiver = std::make_shared<EventReceiver>([&owner, released, completed, deliveries](const terminal::TerminalInstanceEvent& event) {
		if (event.kind == terminal::TerminalInstanceEventKind::Completed && deliveries->fetch_add(1) == 0) {
			completed->set_value();
		}
		if (event.kind == terminal::TerminalInstanceEventKind::StateChanged
			&& event.state == terminal::TerminalInstanceState::Closing && !released->exchange(true)) {
			owner.reset();
		}
	});
	auto subscription = owner->ObserveEvents(receiver, &EventReceiver::Receive);
	ASSERT_TRUE(subscription);
	const auto result = owner->CloseSession({ Operation(54), *created.sessionId });
	EXPECT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded, result.code);
	EXPECT_FALSE(owner);
	// The record can retire before its observer runs. Wait for delivery
	// independently of the public owner's destruction.
	EXPECT_EQ(std::future_status::ready, delivered.wait_for(2s));
	EXPECT_EQ(1u, deliveries->load());
	EXPECT_TRUE(backend->Closed());
}

TEST(TerminalRuntimeService, ProcessIdentityIsScopedToCurrentTargetAndInstance)
{
	auto backendState = std::make_shared<FakeBackendState>();
	backendState->SetIdentity({ 4242, 987654321 });
	terminal::CTerminalRuntimeService service(Factory(backendState));
	const auto created = service.CreateInstance(CreateRequest(11));
	ASSERT_TRUE(created.Succeeded());
	const auto* instance = service.Instance(created.instanceId);
	ASSERT_NE(nullptr, instance);
	const auto target = instance->Snapshot().Coordinate();

	const auto identity = service.GetProcessIdentity(target);
	ASSERT_TRUE(identity.has_value());
	EXPECT_EQ(4242U, identity->processId);
	EXPECT_EQ(987654321ULL, identity->creationTime);
	EXPECT_TRUE(service.OwnsProcess(target, 4242, 987654321));
	EXPECT_FALSE(service.OwnsProcess(target, 4242, 987654322));
	const auto instanceIdentity = service.GetProcessIdentity(created.instanceId);
	ASSERT_TRUE(instanceIdentity.has_value());
	EXPECT_EQ(identity->processId, instanceIdentity->processId);
	EXPECT_EQ(identity->creationTime, instanceIdentity->creationTime);
	EXPECT_TRUE(service.OwnsProcess(created.instanceId, 4242, 987654321));

	auto staleTarget = target;
	++staleTarget.instanceGeneration;
	EXPECT_FALSE(service.GetProcessIdentity(staleTarget).has_value());
	EXPECT_FALSE(service.OwnsProcess(staleTarget, 4242, 987654321));
	staleTarget.instanceGeneration = 0;
	EXPECT_FALSE(service.GetProcessIdentity(staleTarget));
	EXPECT_FALSE(service.OwnsProcess(staleTarget, 4242, 987654321));
	staleTarget = target;
	++staleTarget.sessionId.value;
	EXPECT_FALSE(service.GetProcessIdentity(staleTarget));
	staleTarget = target;
	++staleTarget.windowId.value;
	EXPECT_FALSE(service.OwnsProcess(staleTarget, 4242, 987654321));
	staleTarget = target;
	++staleTarget.paneId.value;
	EXPECT_FALSE(service.GetProcessIdentity(staleTarget));

	service.BeginCloseInstance(created.instanceId, terminal::TerminalInstanceCloseReason::Explicit);
	EXPECT_EQ(terminal::TerminalInstanceCloseWaitStatus::Closed,
		service.WaitForInstanceClose(created.instanceId, std::chrono::steady_clock::now() + 2s).status);
	EXPECT_FALSE(service.GetProcessIdentity(target).has_value());
	EXPECT_FALSE(service.OwnsProcess(created.instanceId, 4242, 987654321));
}

TEST(TerminalRuntimeService, TopologySplitAndCloseKeepInstancesExplicitlyOwned)
{
	auto backendState = std::make_shared<FakeBackendState>();
	terminal::CTerminalRuntimeService service(Factory(backendState));

	const terminal::TerminalSessionCreateRequest sessionRequest{
		.operationId = Operation(3),
		.name = "session",
		.launch = terminal::TerminalLaunchOptions{ L"fake-terminal.exe", {}, {}, {} } };
	const auto session = service.CreateSession(sessionRequest);
	ASSERT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded, session.code);
	ASSERT_TRUE(session.sessionId.has_value());
	ASSERT_TRUE(session.paneId.has_value());
	ASSERT_TRUE(session.instanceId.has_value());
	const auto firstInstance = *session.instanceId;

	const terminal::TerminalPaneSplitRequest splitRequest{
		.operationId = Operation(4),
		.paneId = *session.paneId,
		.orientation = terminal::TerminalPaneOrientation::Vertical,
		.launch = terminal::TerminalLaunchOptions{ L"fake-terminal.exe", {}, {}, {} } };
	const auto split = service.SplitPane(splitRequest);
	ASSERT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded, split.code);
	ASSERT_TRUE(split.paneId.has_value());
	ASSERT_TRUE(split.instanceId.has_value());
	EXPECT_NE(firstInstance, *split.instanceId);

	auto projection = service.AcquireProjection(*split.instanceId);
	ASSERT_NE(nullptr, projection);
	const std::weak_ptr<terminal::TerminalInstance> previous = projection;
	const auto target = projection->Snapshot().Coordinate();
	auto* model = projection->Model();
	model->Print(U'x');
	model->ScrollUp(1);
	ASSERT_EQ(1u, model->ScrollbackSize());
	const terminal::TerminalCaptureRequest capture{ Operation(20), target, 0, 0 };
	ASSERT_EQ(terminal::TerminalCaptureResultCode::Succeeded, service.Capture(capture).code);

	const terminal::TerminalPaneCloseRequest paneClose{ .operationId = Operation(5), .paneId = *split.paneId };
	EXPECT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded, service.ClosePane(paneClose).code);
	EXPECT_EQ(terminal::TerminalInstanceCloseWaitStatus::Closed,
		service.WaitForInstanceClose(*split.instanceId, std::chrono::steady_clock::now() + 2s).status);
	ASSERT_TRUE(service.CollectionSnapshot()->Sessions().size() == 1U);
	EXPECT_NE(nullptr, service.Instance(firstInstance));
	EXPECT_EQ(nullptr, service.AcquireProjection(*split.instanceId));
	EXPECT_EQ(terminal::TerminalCaptureResultCode::TargetMissing, service.Capture(capture).code);
	EXPECT_FALSE(service.DrainOutput(*split.instanceId).Found());
	// A renderer can receive the topology notification after completion.
	EXPECT_EQ(L"x", model->Scrollback()[0].CellAt(0).Text());
	projection.reset();
	const auto deadline = std::chrono::steady_clock::now() + 2s;
	while (!previous.expired() && std::chrono::steady_clock::now() < deadline) {
		std::this_thread::sleep_for(5ms);
	}
	EXPECT_TRUE(previous.expired());
	const auto late = service.WaitForInstanceClose(*split.instanceId, std::chrono::steady_clock::now());
	ASSERT_TRUE(late.outcome.has_value());
	EXPECT_TRUE(late.outcome->IsQuiescent());

	const terminal::TerminalSessionCloseRequest sessionClose{ .operationId = Operation(6), .sessionId = *session.sessionId };
	EXPECT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded, service.CloseSession(sessionClose).code);
	EXPECT_EQ(terminal::TerminalInstanceCloseWaitStatus::Closed,
		service.WaitForInstanceClose(firstInstance, std::chrono::steady_clock::now() + 2s).status);
	EXPECT_TRUE(service.CollectionSnapshot()->Sessions().empty());
	EXPECT_EQ(nullptr, service.Instance(firstInstance));
}

TEST(TerminalRuntimeService, ExitedWindowRetainsFinalFrameUntilRemovedAndLastProjectionReleased)
{
	auto backendState = std::make_shared<FakeBackendState>();
	terminal::CTerminalRuntimeService service(Factory(backendState));
	const auto completed = std::make_shared<std::promise<void>>();
	auto notified = completed->get_future();
	const auto receiver = std::make_shared<EventReceiver>([completed](const terminal::TerminalInstanceEvent& event) {
		if (event.kind == terminal::TerminalInstanceEventKind::Completed) completed->set_value();
	});
	auto subscription = service.ObserveEvents(receiver, &EventReceiver::Receive);
	ASSERT_TRUE(subscription);
	const terminal::TerminalSessionCreateRequest request{
		.operationId = Operation(31),
		.name = "exited",
		.launch = CreateRequest(31).Launch() };
	const auto created = service.CreateSession(request);
	ASSERT_TRUE(created.instanceId && created.windowId);
	const auto id = *created.instanceId;
	auto projection = service.AcquireProjection(id);
	ASSERT_NE(nullptr, projection);
	projection->Model()->Print(U'Z');
	const std::weak_ptr<terminal::TerminalInstance> previous = projection;
	projection.reset();
	// Detaching a renderer and a shell exiting are both independent of Kill.
	EXPECT_FALSE(previous.expired());
	backendState->Close();
	ASSERT_EQ(std::future_status::ready, notified.wait_for(2s));
	projection = service.AcquireProjection(id);
	ASSERT_NE(nullptr, projection);
	EXPECT_EQ(L"Z", projection->Model()->Rows()[0].CellAt(0).Text());
	EXPECT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded,
		service.CloseWindow({ Operation(32), *created.windowId }).code);
	EXPECT_EQ(nullptr, service.Instance(id));
	EXPECT_FALSE(previous.expired());
	projection.reset();
	EXPECT_TRUE(previous.expired());
	EXPECT_EQ(terminal::TerminalInstanceCloseWaitStatus::Closed,
		service.WaitForInstanceClose(id, std::chrono::steady_clock::now()).status);
}

TEST(TerminalRuntimeService, InputBatchIsAtomicAndCaptureUsesTheSharedExtractor)
{
	auto backendState = std::make_shared<FakeBackendState>();
	terminal::CTerminalRuntimeService service(Factory(backendState));
	const auto created = service.CreateInstance(CreateRequest(7));
	ASSERT_TRUE(created.Succeeded());
	const auto instance = service.Instance(created.instanceId);
	ASSERT_NE(nullptr, instance);
	const auto target = instance->Snapshot().Coordinate();
	ASSERT_NE(nullptr, service.Model(created.instanceId));
	for (const auto codepoint : U"service") service.Model(created.instanceId)->Print(codepoint);

	const terminal::TerminalInputBatch batch{ Operation(8), target,
		{ { terminal::TerminalInputActionKind::LiteralText, u"x", {} } } };
	EXPECT_EQ(terminal::TerminalInputResultCode::Accepted, service.QueueInputBatch(batch).code);

	const terminal::TerminalInputBatch invalid{ Operation(9), target, { batch.actions.front(),
		{ terminal::TerminalInputActionKind::NamedKey, u"", static_cast<terminal::TerminalNamedKey>(255) } } };
	EXPECT_EQ(terminal::TerminalInputResultCode::UnsupportedKey, service.QueueInputBatch(invalid).code);
	EXPECT_TRUE(backendState->WaitForInput(static_cast<std::uint8_t>('x')));

	const terminal::TerminalCaptureRequest capture{ Operation(10), target, 0, 0 };
	const auto captured = service.Capture(capture);
	ASSERT_EQ(terminal::TerminalCaptureResultCode::Succeeded, captured.code);
	ASSERT_FALSE(captured.lines.empty());
	EXPECT_NE(std::u16string::npos, captured.lines.front().Text().find(u"service"));

	EXPECT_EQ(1U, backendState->CountInput(static_cast<std::uint8_t>('x')));
	service.BeginCloseInstance(created.instanceId, terminal::TerminalInstanceCloseReason::Explicit);
	EXPECT_EQ(terminal::TerminalInstanceCloseWaitStatus::Closed,
		service.WaitForInstanceClose(created.instanceId, std::chrono::steady_clock::now() + 2s).status);
}


TEST(TerminalRuntimeService, ReleasedOrDestroyedReceiversCannotRunFromAnEarlierSnapshot)
{
	auto backendState = std::make_shared<FakeBackendState>();
	terminal::CTerminalRuntimeService service(Factory(backendState));
	terminal::TerminalSubscription first, second;
	std::atomic<unsigned> announced{}, stale{};
	const auto countStale = [&](const terminal::TerminalInstanceEvent& event) {
		if (event.kind == terminal::TerminalInstanceEventKind::TopologyChanged) ++stale;
	};
	auto removed = std::make_shared<EventReceiver>(countStale);
	auto destroyed = std::make_shared<EventReceiver>(countStale);
	std::weak_ptr<EventReceiver> previous = destroyed;
	const auto receiver = std::make_shared<EventReceiver>([&](const terminal::TerminalInstanceEvent& event) {
		if (event.kind != terminal::TerminalInstanceEventKind::TopologyChanged) return;
		++announced;
		// All three routes have been snapshotted. The two later deliveries
		// must still check both registration and receiver lifetime.
		first.Reset();
		second.Reset();
		destroyed.reset();
	});
	EXPECT_FALSE(service.ObserveEvents(std::shared_ptr<EventReceiver>{}, &EventReceiver::Receive));
	EXPECT_FALSE(service.ObserveEvents(receiver, nullptr));
	first = service.ObserveEvents(receiver, &EventReceiver::Receive);
	second = service.ObserveEvents(removed, &EventReceiver::Receive);
	auto third = service.ObserveEvents(destroyed, &EventReceiver::Receive);
	ASSERT_TRUE(first && second && third);

	const terminal::TerminalSessionCreateRequest request{ .operationId = Operation(47), .launch = CreateRequest(47).Launch() };
	const auto result = service.CreateSession(request);
	ASSERT_TRUE(result.sessionId);
	EXPECT_FALSE(first || second);
	second.Reset();
	EXPECT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded,
		service.CloseSession({ Operation(48), *result.sessionId }).code);
	EXPECT_EQ(1u, announced.load());
	EXPECT_EQ(0u, stale.load());
	service.BeginClose();
	EXPECT_FALSE(service.ObserveEvents(receiver, &EventReceiver::Receive));
	EXPECT_EQ(terminal::TerminalRuntimeCloseWaitStatus::Closed,
		service.WaitForClose(std::chrono::steady_clock::now() + 2s).status);
	// A non-topology callback already admitted on a reader may briefly pin it.
	EXPECT_TRUE(previous.expired());
}

TEST(TerminalRuntimeService, TopologyChangesAreAnnouncedOnceTheirInstancesExist)
{
	auto backendState = std::make_shared<FakeBackendState>();
	std::atomic<int> topologyEvents{};
	std::atomic<int> panesWithoutInstance{};
	terminal::CTerminalRuntimeService service(Factory(backendState));
	const auto receiver = std::make_shared<EventReceiver>([&](const terminal::TerminalInstanceEvent& event) {
		if (event.kind != terminal::TerminalInstanceEventKind::TopologyChanged) return;
		++topologyEvents;
		const auto snapshot = service.CollectionSnapshot();
		if (!snapshot) return;
		for (const auto& session : snapshot->Sessions()) {
			for (const auto& window : session.Windows()) {
				const auto missing = std::ranges::count_if(window.Panes(), [&](const auto& pane) {
					return service.Instance(pane.instanceId) == nullptr;
				});
				panesWithoutInstance.fetch_add(static_cast<int>(missing));
			}
		}
	});
	auto subscription = service.ObserveEvents(receiver, &EventReceiver::Receive);
	ASSERT_TRUE(subscription);

	const terminal::TerminalSessionCreateRequest sessionRequest{
		.operationId = Operation(40),
		.launch = terminal::TerminalLaunchOptions{ L"fake-terminal.exe", {}, {}, {} } };
	const auto session = service.CreateSession(sessionRequest);
	ASSERT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded, session.code);
	EXPECT_EQ(1, topologyEvents.load());

	const terminal::TerminalPaneSplitRequest splitRequest{
		.operationId = Operation(41),
		.paneId = *session.paneId,
		.launch = sessionRequest.launch };
	const auto split = service.SplitPane(splitRequest);
	ASSERT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded, split.code);
	EXPECT_EQ(2, topologyEvents.load());

	// Selecting the pane that is already current changes nothing.
	const terminal::TerminalPaneSelectRequest select{ .operationId = Operation(42), .paneId = *split.paneId };
	EXPECT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded, service.SelectPane(select).code);
	EXPECT_EQ(2, topologyEvents.load());
	const terminal::TerminalPaneSelectRequest restore{ .operationId = select.operationId, .paneId = *session.paneId };
	EXPECT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded, service.SelectPane(restore).code);
	EXPECT_EQ(3, topologyEvents.load());

	const terminal::TerminalPaneCloseRequest close{ .operationId = Operation(43), .paneId = *split.paneId };
	EXPECT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded, service.ClosePane(close).code);
	EXPECT_EQ(4, topologyEvents.load());
	EXPECT_EQ(0, panesWithoutInstance.load());

	const terminal::TerminalSessionCloseRequest sessionClose{ .operationId = Operation(44), .sessionId = *session.sessionId };
	EXPECT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded, service.CloseSession(sessionClose).code);
	EXPECT_EQ(5, topologyEvents.load());
	EXPECT_EQ(terminal::TerminalInstanceCloseWaitStatus::Closed,
		service.WaitForInstanceClose(*split.instanceId, std::chrono::steady_clock::now() + 2s).status);
	EXPECT_EQ(terminal::TerminalInstanceCloseWaitStatus::Closed,
		service.WaitForInstanceClose(*session.instanceId, std::chrono::steady_clock::now() + 2s).status);
}

} // namespace
