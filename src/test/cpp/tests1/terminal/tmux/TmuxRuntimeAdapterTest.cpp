/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include <gtest/gtest.h>

#include "terminal/tmux/TmuxRuntimeAdapter.h"

#include <future>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

namespace terminal::tmux {

class TmuxWaitChannelServiceTestProbe final {
public:
	[[nodiscard]] static std::size_t PendingWaiterCount(
		const TmuxWaitChannelService& service, const std::string_view channel) noexcept
	{
		return service.PendingWaiterCountForTesting(channel);
	}

	[[nodiscard]] static std::size_t PendingLockerCount(
		const TmuxWaitChannelService& service, const std::string_view channel) noexcept
	{
		return service.PendingLockerCountForTesting(channel);
	}
};

} // namespace terminal::tmux

namespace {

using namespace terminal;
using namespace terminal::tmux;
using namespace std::chrono_literals;

template<typename Observe>
bool WaitForObservedCount(Observe&& observe, const std::size_t expected,
	const std::chrono::steady_clock::time_point deadline)
{
	do {
		if (observe() == expected) return true;
		std::this_thread::yield();
	} while (std::chrono::steady_clock::now() < deadline);
	return observe() == expected;
}

template<typename Id>
Id MakeId(const std::uint64_t value)
{
	Id id;
	id.value = value;
	return id;
}

class FakeRuntimeService final : public ITerminalRuntimeService {
public:
	FakeRuntimeService() : collection(MakeCollection())
	{
		const auto& pane = collection.Sessions().front().Windows().front().Panes().front();
		m_coordinate.runtimeGeneration = MakeId<TerminalRuntimeGeneration>(5);
		m_coordinate.sessionId = pane.sessionId;
		m_coordinate.windowId = pane.windowId;
		m_coordinate.paneId = pane.id;
		m_coordinate.instanceId = pane.instanceId;
		m_coordinate.instanceGeneration = 9;
	}

	TerminalCreateResult CreateInstance(const TerminalCreateRequest&) override { return {}; }
	TerminalTopologyResult CreateSession(const TerminalSessionCreateRequest& request) override
	{
		m_lastSession.emplace(request);
		return TopologyResult(10, 11, 12, 13);
	}
	TerminalTopologyResult CreateTerminalWindow(const TerminalWindowCreateRequest& request) override
	{
		m_lastWindow.emplace(request);
		return TopologyResult(10, 11, 14, 15);
	}
	TerminalTopologyResult SplitPane(const TerminalPaneSplitRequest&) override
	{
		return TopologyResult(10, 11, 16, 17);
	}
	TerminalTopologyResult SelectWindow(const TerminalWindowSelectRequest&) override
	{
		return SuccessTopology();
	}
	TerminalTopologyResult SelectPane(const TerminalPaneSelectRequest&) override
	{
		return SuccessTopology();
	}
	TerminalTopologyResult ClosePane(const TerminalPaneCloseRequest&) override
	{
		return SuccessTopology();
	}
	TerminalTopologyResult CloseWindow(const TerminalWindowCloseRequest&) override
	{
		return SuccessTopology();
	}
	TerminalTopologyResult CloseSession(const TerminalSessionCloseRequest&) override
	{
		return SuccessTopology();
	}

	TerminalInputResult QueueInputBatch(const TerminalInputBatch& request) override
	{
		std::lock_guard lock(inputMutex);
		inputs.push_back(request);
		return { TerminalInputResultCode::Accepted };
	}
	TerminalCaptureResult Capture(const TerminalCaptureRequest& request) override
	{
		m_lastCapture.emplace(request);
		return { captureCode, {}, { { 0, false, u"hello" }, { 1, true, u"\u4e16\u754c" } },
			{}, {}, false, captureGap, false, captureTruncated };
	}
	TerminalSnapshotResult Snapshot(const TerminalSnapshotRequest&) const override { return {}; }
	TerminalResizeResult Resize(const TerminalResizeRequest&) override { return {}; }
	TerminalInstanceDrainResult DrainOutput(TerminalInstanceId) override { return {}; }
	bool RegisterListener(EventRoute) override { return false; }
	void BeginClose() noexcept override { closing = true; }
	TerminalRuntimeCloseResult WaitForClose(std::chrono::steady_clock::time_point) noexcept override
	{
		return { TerminalRuntimeCloseWaitStatus::Closed };
	}

	static TerminalTopologyResult SuccessTopology()
	{
		return { TerminalRuntimeOperationCode::Succeeded, MakeId<TerminalTopologyRevision>(1) };
	}
	static TerminalTopologyResult TopologyResult(
		const std::uint64_t revision, const std::uint64_t session, const std::uint64_t window,
		const std::uint64_t pane)
	{
		return { TerminalRuntimeOperationCode::Succeeded, MakeId<TerminalTopologyRevision>(revision),
			MakeId<TerminalSessionId>(session), MakeId<TerminalWindowId>(window),
			MakeId<TerminalPaneId>(pane), MakeId<TerminalInstanceId>(pane + 100) };
	}

	[[nodiscard]] const runtime::topology::TerminalCollectionSnapshot& Collection() const noexcept { return collection; }
	[[nodiscard]] TerminalInstanceSnapshot Instance() const
	{
		return { m_coordinate, {}, L"pwsh", {}, L"PowerShell", {},
			{ .state = TerminalInstanceState::Running, .sessionState = TerminalSessionState::Running },
			{ .columns = 80, .rows = 24, .scrollbackSize = 12, .scrollbackLimit = 1000 } };
	}
	void SetReportedInstanceId(TerminalInstanceId id) { m_coordinate.instanceId = id; }
	[[nodiscard]] bool ReceivedSession() const noexcept { return m_lastSession.has_value(); }
	[[nodiscard]] const TerminalWindowCreateRequest& LastWindow() const { return m_lastWindow.value(); }
	[[nodiscard]] const TerminalCaptureRequest& LastCapture() const { return m_lastCapture.value(); }
	[[nodiscard]] std::vector<TerminalInputBatch> RecordedInputs()
	{
		std::lock_guard lock(inputMutex);
		return inputs;
	}
	TerminalCaptureResultCode captureCode{ TerminalCaptureResultCode::Succeeded };
	bool captureGap{};
	bool captureTruncated{};
	bool closing{};

private:
	static runtime::topology::TerminalCollectionSnapshot MakeCollection()
	{
		const auto session = MakeId<TerminalSessionId>(1);
		const auto window = MakeId<TerminalWindowId>(2);
		const auto pane = MakeId<TerminalPaneId>(3);
		const auto id = MakeId<TerminalInstanceId>(7);
		const runtime::topology::TerminalWindowSnapshot view{ window, "main",
			runtime::topology::TerminalLayoutNode::Leaf(pane, id), pane, { { pane, id, session, window } } };
		return { { 1 }, session, { session }, { { session, "dev", { window }, window, { view } } } };
	}
	const runtime::topology::TerminalCollectionSnapshot collection;
	TerminalTargetCoordinate m_coordinate;
	std::optional<TerminalSessionCreateRequest> m_lastSession;
	std::optional<TerminalWindowCreateRequest> m_lastWindow;
	std::optional<TerminalCaptureRequest> m_lastCapture;
	std::mutex inputMutex;
	std::vector<TerminalInputBatch> inputs;
};

TmuxRuntimeAdapter MakeAdapter(FakeRuntimeService& runtime, TmuxWaitChannelService& wait)
{
	return TmuxRuntimeAdapter(runtime,
		[&runtime] { return std::optional(runtime.Collection()); },
		[&runtime](const TerminalInstanceId id) -> std::optional<TerminalInstanceSnapshot> {
			return id == runtime.Instance().Coordinate().instanceId ? std::optional(runtime.Instance()) : std::nullopt;
		}, wait);
}

TEST(TmuxRuntimeAdapter, ReplacementRuntimeDoesNotReuseShutdownOrPendingWaits)
{
	FakeRuntimeService runtime;
	TmuxWaitChannelService oldChannels;
	auto old = MakeAdapter(runtime, oldChannels);
	const TmuxWaitRequest signal{ TmuxWaitOperation::Signal, "restart", {}, {} };
	ASSERT_EQ(TmuxRuntimeCode::Succeeded, old.WaitFor(signal).code);
	old.BeginShutdown();
	EXPECT_EQ(TmuxRuntimeCode::Stopped, old.WaitFor(signal).code);

	TmuxWaitChannelService newChannels;
	auto replacement = MakeAdapter(runtime, newChannels);
	const TmuxWaitRequest consume{ TmuxWaitOperation::Wait, "restart", std::chrono::steady_clock::now() + 10ms, {} };
	EXPECT_EQ(TmuxRuntimeCode::DeadlineExceeded, replacement.WaitFor(consume).code);
	EXPECT_EQ(TmuxRuntimeCode::Succeeded, replacement.WaitFor(signal).code);
	EXPECT_EQ(TmuxRuntimeCode::Stopped, old.WaitFor(signal).code);
}

TEST(TmuxRuntimeAdapter, ProviderFailuresCannotDonateIdentityOrMetadataToAnotherPane)
{
	FakeRuntimeService runtime;
	TmuxWaitChannelService waits;
	bool collectionFault = true;
	bool instanceFault = true;
	TmuxRuntimeAdapter adapter(runtime,
		[&] {
			if (std::exchange(collectionFault, false)) throw 1;
			return std::optional(runtime.Collection());
		},
		[&](TerminalInstanceId) {
			if (std::exchange(instanceFault, false)) throw 2;
			return std::optional(runtime.Instance());
		}, waits);
	EXPECT_TRUE(adapter.Snapshot().sessions.empty());
	const auto incomplete = adapter.Snapshot();
	ASSERT_EQ(1u, incomplete.sessions.size());
	EXPECT_TRUE(incomplete.sessions.front().windows.front().panes.front().title.empty());
	runtime.SetReportedInstanceId(MakeId<TerminalInstanceId>(8));
	const auto stale = adapter.Snapshot();
	ASSERT_EQ(1u, stale.sessions.size());
	const auto& pane = stale.sessions.front().windows.front().panes.front();
	EXPECT_EQ(7u, pane.instanceId.value);
	EXPECT_TRUE(pane.currentCommand.empty());
	EXPECT_FALSE(pane.coordinate.runtimeGeneration.IsValid());
	runtime.SetReportedInstanceId(MakeId<TerminalInstanceId>(7));
	const auto recovered = adapter.Snapshot();
	ASSERT_EQ(1u, recovered.sessions.size());
	EXPECT_EQ("pwsh", recovered.sessions.front().windows.front().panes.front().currentCommand);
}

TEST(TmuxWaitChannelService, TimedOutLockerReleasesItsTicketAndWaiterSlot)
{
	TmuxWaitChannelService service({ .maximumChannels = 1, .maximumWaiters = 1 });
	ASSERT_TRUE(service.Lock("busy", std::chrono::steady_clock::now() + 1s).Succeeded());
	EXPECT_EQ(TmuxWaitCode::DeadlineExceeded, service.Lock("busy", std::chrono::steady_clock::now() + 10ms).code);
	EXPECT_EQ(0u, TmuxWaitChannelServiceTestProbe::PendingLockerCount(service, "busy"));
	ASSERT_TRUE(service.Unlock("busy").Succeeded());
	ASSERT_TRUE(service.Lock("another", std::chrono::steady_clock::now() + 1s).Succeeded());
	EXPECT_EQ(TmuxWaitCode::DeadlineExceeded, service.Lock("another", std::chrono::steady_clock::now() + 10ms).code);
	EXPECT_TRUE(service.Unlock("another").Succeeded());
}

TEST(TmuxWaitChannelService, ExhaustedWaitSlotsStillConsumePendingSignalsAndReleaseUnusedChannels)
{
	TmuxWaitChannelService service({ .maximumChannels = 2, .maximumWaiters = 1 });
	const auto deadline = std::chrono::steady_clock::now() + 2s;
	auto waiting = std::async(std::launch::async, [&] { return service.Wait("busy", deadline); });
	const auto registered = WaitForObservedCount(
		[&] { return TmuxWaitChannelServiceTestProbe::PendingWaiterCount(service, "busy"); },
		1, deadline);
	if (!registered) service.BeginShutdown();
	ASSERT_TRUE(registered);
	EXPECT_EQ(TmuxWaitCode::ResourceExhausted, service.Wait("overflow", deadline).code);
	EXPECT_EQ(TmuxWaitCode::Succeeded, service.Signal("pending").code);
	EXPECT_EQ(TmuxWaitCode::Succeeded, service.Wait("pending", deadline).code);
	service.BeginShutdown();
	EXPECT_EQ(TmuxWaitCode::Stopped, waiting.get().code);
}

TEST(TmuxWaitChannelService, SignalReleasesAllWaitersAndPendingSignalIsConsumed)
{
	TmuxWaitChannelService service;
	TmuxWaitResult first;
	TmuxWaitResult second;
	std::thread waiter1([&] {
		first = service.Wait("ready", std::chrono::steady_clock::now() + 2s);
	});
	std::thread waiter2([&] {
		second = service.Wait("ready", std::chrono::steady_clock::now() + 2s);
	});
	const auto waitersRegistered = WaitForObservedCount(
		[&] { return TmuxWaitChannelServiceTestProbe::PendingWaiterCount(service, "ready"); },
		2, std::chrono::steady_clock::now() + 2s);
	if (!waitersRegistered) {
		service.BeginShutdown();
		waiter1.join();
		waiter2.join();
	}
	ASSERT_TRUE(waitersRegistered);
	EXPECT_TRUE(service.Signal("ready").Succeeded());
	waiter1.join();
	waiter2.join();
	EXPECT_TRUE(first.Succeeded());
	EXPECT_TRUE(second.Succeeded());

	EXPECT_TRUE(service.Signal("pending").Succeeded());
	EXPECT_TRUE(service.Wait("pending", std::chrono::steady_clock::now() + 100ms).Succeeded());
	EXPECT_EQ(TmuxWaitCode::DeadlineExceeded,
		service.Wait("pending", std::chrono::steady_clock::now() + 20ms).code);
}

TEST(TmuxWaitChannelService, LockTransfersInFifoOrderAndShutdownWakesBlockedWaiter)
{
	TmuxWaitChannelService service;
	ASSERT_TRUE(service.Lock("lock", std::chrono::steady_clock::now() + 100ms).Succeeded());
	TmuxWaitResult first;
	TmuxWaitResult second;
	std::thread locker1([&] { first = service.Lock("lock", std::chrono::steady_clock::now() + 2s); });
	const auto firstRegistered = WaitForObservedCount(
		[&] { return TmuxWaitChannelServiceTestProbe::PendingLockerCount(service, "lock"); },
		1, std::chrono::steady_clock::now() + 2s);
	if (!firstRegistered) {
		service.BeginShutdown();
		locker1.join();
		FAIL() << "First locker did not register before its deadline.";
	}
	std::thread locker2([&] { second = service.Lock("lock", std::chrono::steady_clock::now() + 2s); });
	const auto secondRegistered = WaitForObservedCount(
		[&] { return TmuxWaitChannelServiceTestProbe::PendingLockerCount(service, "lock"); },
		2, std::chrono::steady_clock::now() + 2s);
	if (!secondRegistered) {
		service.BeginShutdown();
		locker1.join();
		locker2.join();
		FAIL() << "Second locker did not register behind the first locker.";
	}
	if (!service.Unlock("lock").Succeeded()) {
		service.BeginShutdown();
		locker1.join();
		locker2.join();
		FAIL() << "Initial lock could not transfer to the first queued locker.";
	}
	locker1.join();
	if (!first.Succeeded()) {
		service.BeginShutdown();
		locker2.join();
		FAIL() << "First queued locker did not receive the lock.";
	}
	if (!service.Unlock("lock").Succeeded()) {
		service.BeginShutdown();
		locker2.join();
		FAIL() << "First queued locker could not transfer to the second locker.";
	}
	locker2.join();
	EXPECT_TRUE(second.Succeeded());
	ASSERT_TRUE(service.Lock("shutdown", std::chrono::steady_clock::now() + 100ms).Succeeded());
	TmuxWaitResult stopped;
	std::thread blocked([&] { stopped = service.Lock("shutdown", std::chrono::steady_clock::now() + 2s); });
	const auto blockedRegistered = WaitForObservedCount(
		[&] { return TmuxWaitChannelServiceTestProbe::PendingLockerCount(service, "shutdown"); },
		1, std::chrono::steady_clock::now() + 2s);
	service.BeginShutdown();
	blocked.join();
	ASSERT_TRUE(blockedRegistered);
	EXPECT_EQ(TmuxWaitCode::Stopped, stopped.code);
}

TEST(TmuxRuntimeAdapter, MapsSnapshotTopologyInputAndCaptureThroughRuntimeService)
{
	FakeRuntimeService runtime;
	TmuxWaitChannelService wait;
	auto adapter = MakeAdapter(runtime, wait);
	const auto snapshot = adapter.Snapshot();
	ASSERT_EQ(1u, snapshot.sessions.size());
	ASSERT_EQ(1u, snapshot.sessions.front().windows.size());
	ASSERT_EQ(1u, snapshot.sessions.front().windows.front().panes.size());
	const auto& pane = snapshot.sessions.front().windows.front().panes.front();
	EXPECT_EQ(7u, pane.instanceId.value);
	EXPECT_EQ("pwsh", pane.currentCommand);
	EXPECT_EQ("PowerShell", pane.title);
	EXPECT_EQ(80u, pane.width);
	EXPECT_EQ(24u, pane.height);
	EXPECT_TRUE(pane.coordinate.runtimeGeneration.IsValid());

	const TmuxResolvedTarget target{ TmuxTargetKind::Pane, snapshot.revision,
		pane.coordinate.sessionId, pane.coordinate.windowId, pane.id, pane.coordinate, true };
	const TmuxInputBatch input{ target,
		{ { TmuxInputTokenKind::NamedKey, "Enter" }, { TmuxInputTokenKind::NamedKey, "C-c" } },
		2, snapshot.revision };
	EXPECT_EQ(TmuxRuntimeCode::Succeeded, adapter.SendKeys(input).code);
	const auto recorded = runtime.RecordedInputs();
	ASSERT_EQ(1u, recorded.size());
	const auto& batch = recorded.front();
	ASSERT_EQ(2u, batch.actions.size());
	EXPECT_EQ(TerminalInputActionKind::NamedKey, batch.actions[0].kind);
	EXPECT_EQ(TerminalNamedKey::Enter, batch.actions[0].key);
	EXPECT_EQ(TerminalInputActionKind::LiteralText, batch.actions[1].kind);
	ASSERT_EQ(1u, batch.actions[1].text.size());
	EXPECT_EQ(u'\x03', batch.actions[1].text.front());
	EXPECT_EQ(2, batch.repeatCount);
	EXPECT_TRUE(batch.operationId.IsValid());

	const TmuxCaptureRequest capture{ target, {}, {}, false, false, false, snapshot.revision };
	const auto captured = adapter.CapturePane(capture);
	EXPECT_EQ(TmuxRuntimeCode::Succeeded, captured.code);
	EXPECT_TRUE(captured.complete);
	ASSERT_EQ(2u, captured.lines.size());
	EXPECT_EQ("hello", captured.lines[0].text);
	EXPECT_EQ("\xE4\xB8\x96\xE7\x95\x8C", captured.lines[1].text);
	EXPECT_EQ(1u, runtime.LastCapture().startLine.value_or(1));

	const TmuxCreateWindowRequest createWindow{ MakeId<TerminalSessionId>(1), "logs", {}, true, snapshot.revision };
	EXPECT_EQ(TmuxRuntimeCode::Succeeded, adapter.CreateTerminalWindow(createWindow).code);
	EXPECT_TRUE(runtime.LastWindow().operationId.IsValid());
	EXPECT_TRUE(runtime.LastWindow().detached);
}

TEST(TmuxRuntimeAdapter, RevisionFenceAndCaptureBoundedStateArePreserved)
{
	FakeRuntimeService runtime;
	TmuxWaitChannelService wait;
	auto adapter = MakeAdapter(runtime, wait);
	const TmuxCreateSessionRequest stale{ {}, {}, true, MakeId<TerminalTopologyRevision>(99) };
	const auto rejected = adapter.CreateSession(stale);
	EXPECT_EQ(TmuxRuntimeCode::TopologyChanged, rejected.code);
	EXPECT_FALSE(runtime.ReceivedSession());

	const auto snapshot = adapter.Snapshot();
	const auto pane = snapshot.sessions.front().windows.front().panes.front();
	const TmuxResolvedTarget target{ TmuxTargetKind::Pane, snapshot.revision,
		pane.coordinate.sessionId, pane.coordinate.windowId, pane.id, pane.coordinate, true };
	const TmuxCaptureRequest capture{ target, {}, {}, false, false, false, snapshot.revision };
	runtime.captureGap = true;
	runtime.captureTruncated = true;
	const auto bounded = adapter.CapturePane(capture);
	EXPECT_EQ(TmuxRuntimeCode::Succeeded, bounded.code);
	EXPECT_TRUE(bounded.gap);
	EXPECT_TRUE(bounded.truncated);
	EXPECT_FALSE(bounded.complete);

	const TmuxWaitRequest signal{ TmuxWaitOperation::Signal, "adapter", {}, {} };
	EXPECT_EQ(TmuxRuntimeCode::Succeeded, adapter.WaitFor(signal).code);
	const TmuxWaitRequest consume{ TmuxWaitOperation::Wait, "adapter", std::chrono::steady_clock::now() + 100ms, {} };
	EXPECT_EQ(TmuxRuntimeCode::Succeeded, adapter.WaitFor(consume).code);
	adapter.BeginShutdown();
	EXPECT_EQ(TmuxRuntimeCode::Stopped, adapter.WaitFor(signal).code);
}

} // namespace
