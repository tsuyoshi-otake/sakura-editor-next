/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include <gtest/gtest.h>

#include "debug/dap/DapSession.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {

using namespace debug::dap;

class FakeTransport final : public IDapByteTransport {
public:
	void RejectSends() noexcept { m_acceptSend = false; }
	void OnSend(std::function<void()> callback) { m_onSend = std::move(callback); }
	[[nodiscard]] const std::vector<std::string>& SentFrames() const noexcept { return m_sent; }
	[[nodiscard]] std::size_t CloseCount() const noexcept { return m_closeCount; }

	bool Send(const std::string_view bytes) noexcept override
	{
		m_sent.emplace_back(bytes);
		if (m_onSend) m_onSend();
		return m_acceptSend;
	}
	void Close() noexcept override { ++m_closeCount; }

private:
	bool m_acceptSend{ true };
	std::function<void()> m_onSend;
	std::vector<std::string> m_sent;
	std::size_t m_closeCount{};
};

class BlockingTransport final : public IDapByteTransport {
public:
	bool Send(std::string_view) noexcept override
	{
		try {
			std::unique_lock lock(m_mutex);
			m_sendEntered = true;
			m_changed.notify_all();
			m_changed.wait(lock, [this] { return m_releaseSend; });
			return true;
		} catch (const std::exception&) {
			return false;
		}
	}

	void Close() noexcept override
	{
		m_closeCount.fetch_add(1, std::memory_order_relaxed);
	}

	[[nodiscard]] bool WaitForSendEntered(const std::chrono::milliseconds timeout)
	{
		std::unique_lock lock(m_mutex);
		return m_changed.wait_for(lock, timeout, [this] { return m_sendEntered; });
	}

	void ReleaseSend() noexcept
	{
		std::lock_guard lock(m_mutex);
		m_releaseSend = true;
		m_changed.notify_all();
	}

	[[nodiscard]] std::size_t CloseCount() const noexcept
	{
		return m_closeCount.load(std::memory_order_relaxed);
	}

private:
	std::mutex m_mutex;
	std::condition_variable m_changed;
	std::atomic<std::size_t> m_closeCount{};
	bool m_sendEntered{};
	bool m_releaseSend{};
};

std::string Frame(const std::string_view body)
{
	return "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + std::string(body);
}

TEST(DapSession, StartsOnlyOnceAndRejectsWorkBeforeStart)
{
	FakeTransport transport;
	CDapSession session(transport);
	EXPECT_EQ(EDapSessionStatus::NotStarted, session.SendRequest({ .command = "threads" }).Status());
	EXPECT_EQ(EDapSessionStatus::Started, session.Start().Status());
	EXPECT_EQ(EDapSessionStatus::AlreadyStarted, session.Start().Status());
	EXPECT_EQ(EDapSessionState::Running, session.Snapshot().state);
}

TEST(DapSession, SendsMonotonicRequestsAndCorrelatesResponses)
{
	FakeTransport transport;
	CDapSession session(transport);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
	const auto first = session.SendRequest({ .command = "initialize" });
	const auto second = session.SendRequest({ .command = "threads", .deadline = 100 });
	ASSERT_EQ(EDapSessionStatus::Sent, first.Status());
	ASSERT_EQ(EDapSessionStatus::Sent, second.Status());
	EXPECT_EQ(1U, *first.RequestSequence());
	EXPECT_EQ(2U, *second.RequestSequence());
	ASSERT_EQ(2U, transport.SentFrames().size());
	std::vector<DapSessionNotification> seen;
	auto listener = session.Observe([&seen](const auto& change) { seen.push_back(change); });
	ASSERT_TRUE(listener);
	EXPECT_EQ(EDapSessionStatus::Received, session.Feed(Frame(R"json({"seq":20,"type":"response","request_seq":1,"success":true,"command":"initialize"})json")).Status());
	const auto snapshot = session.Snapshot();
	ASSERT_EQ(1U, snapshot.pendingRequests.size());
	EXPECT_EQ(2U, snapshot.pendingRequests[0].sequence);
	ASSERT_FALSE(seen.empty());
	EXPECT_EQ(EDapSessionNotificationKind::ResponseReceived, seen.back().Kind());
	ASSERT_NE(nullptr, seen.back().Response());
	EXPECT_EQ("initialize", seen.back().Response()->Command());
	EXPECT_EQ(first.RequestSequence(), seen.back().RequestSequence());
	EXPECT_EQ(nullptr, seen.back().ServerRequest());
	EXPECT_EQ(nullptr, seen.back().Event());
	EXPECT_EQ(EDapSessionOutcome::None, seen.back().Outcome());
	EXPECT_EQ(EDapProtocolCodecError::None, seen.back().CodecError());
	EXPECT_EQ(100U, snapshot.pendingRequests.front().deadline);
}

TEST(DapSession, DestructorFinalizesWithoutDispatchingBorrowedListeners)
{
	FakeTransport transport;
	std::size_t notifications{};
	DapSessionSubscription registration;
	{
		CDapSession session(transport);
		ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
		registration = session.Observe([&notifications](const auto&) { ++notifications; });
		ASSERT_TRUE(registration);
	}
	registration.reset();
	EXPECT_EQ(0U, notifications);
	EXPECT_EQ(1U, transport.CloseCount());
}

TEST(DapSession, StopReleasesCapturedStateOutsideLock)
{
	class Capture final {
	public:
		Capture(CDapSession& owner, DapSessionResult& observed) noexcept
			: m_owner(owner), m_observed(observed) {}
		~Capture() { m_observed = m_owner.Stop(); }
	private:
		CDapSession& m_owner;
		DapSessionResult& m_observed;
	};

	FakeTransport transport;
	CDapSession session(transport);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
	DapSessionResult reentrant;
	auto captured = std::make_shared<Capture>(session, reentrant);
	std::weak_ptr<Capture> lifetime = captured;
	auto registration = session.Observe([captured](const auto&) { (void)captured; });
	ASSERT_TRUE(registration);
	captured.reset();
	EXPECT_FALSE(lifetime.expired());
	EXPECT_EQ(EDapSessionStatus::Stopped, session.Stop().Status());
	EXPECT_TRUE(lifetime.expired());
	EXPECT_TRUE(reentrant.CallbackDrainDeferred());
	EXPECT_EQ(1U, transport.CloseCount());
}

TEST(DapSession, ResetAffectsNextBatchAndFreesCapacity)
{
	FakeTransport transport;
	const DapSessionLimits limits{ .maximumSubscriptions = 2 };
	CDapSession session(transport, limits);
	EXPECT_FALSE(session.Observe([](const auto&) {}));
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
	std::vector<EDapSessionNotificationKind> original;
	std::vector<EDapSessionNotificationKind> replacement;
	DapSessionSubscription second;
	DapSessionSubscription next;
	auto first = session.Observe([&](const auto& notice) {
		if (notice.Kind() != EDapSessionNotificationKind::RequestSent) return;
		ASSERT_TRUE(notice.RequestSequence());
		ASSERT_EQ(EDapSessionStatus::Cancelled, session.Cancel(*notice.RequestSequence()).Status());
		second.reset();
		next = session.Observe([&](const auto& item) { replacement.push_back(item.Kind()); });
	});
	ASSERT_TRUE(first);
	second = session.Observe([&](const auto& item) { original.push_back(item.Kind()); });
	ASSERT_TRUE(second);
	EXPECT_FALSE(session.Observe([](const auto&) {}));
	ASSERT_EQ(EDapSessionStatus::Sent, session.SendRequest({ .command = "threads" }).Status());
	ASSERT_TRUE(next);
	EXPECT_EQ(std::vector{ EDapSessionNotificationKind::RequestSent }, original);
	EXPECT_EQ(std::vector{ EDapSessionNotificationKind::RequestCancelled }, replacement);
}

TEST(DapSession, DeliversServerRequestsAndEventsAndRetainsOnlyBoundedEvents)
{
	FakeTransport transport;
	const DapSessionLimits limits{ .maximumRecentEvents = 1 };
	CDapSession session(transport, limits);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
	std::vector<EDapSessionNotificationKind> kinds;
	auto listener = session.Observe([&kinds](const auto& change) {
		kinds.push_back(change.Kind());
		if (change.Kind() == EDapSessionNotificationKind::ServerRequestReceived) {
			ASSERT_NE(nullptr, change.ServerRequest());
			EXPECT_EQ("runInTerminal", change.ServerRequest()->Command());
			EXPECT_EQ(3U, change.RequestSequence());
			EXPECT_EQ(nullptr, change.Response());
			EXPECT_EQ(nullptr, change.Event());
		} else if (change.Kind() == EDapSessionNotificationKind::EventReceived) {
			EXPECT_NE(nullptr, change.Event());
			EXPECT_FALSE(change.RequestSequence());
			EXPECT_EQ(nullptr, change.Response());
			EXPECT_EQ(nullptr, change.ServerRequest());
		}
	});
	ASSERT_TRUE(listener);
	EXPECT_EQ(EDapSessionStatus::Received, session.Feed(Frame(R"json({"seq":3,"type":"request","command":"runInTerminal"})json")
		+ Frame(R"json({"seq":4,"type":"event","event":"initialized"})json")
		+ Frame(R"json({"seq":5,"type":"event","event":"stopped"})json")).Status());
	const auto snapshot = session.Snapshot();
	ASSERT_EQ(1U, snapshot.recentEvents.size());
	EXPECT_EQ("stopped", snapshot.recentEvents.front().Name());
	EXPECT_NE(kinds.end(), std::find(kinds.begin(), kinds.end(), EDapSessionNotificationKind::ServerRequestReceived));
	EXPECT_NE(kinds.end(), std::find(kinds.begin(), kinds.end(), EDapSessionNotificationKind::EventReceived));
}

TEST(DapSession, InvalidCodecAndUnknownOrMismatchedResponsesFailAndFinalizePending)
{
	for (const auto& response : { std::string(R"json({"seq":3,"type":"response","request_seq":99,"success":true,"command":"threads"})json"),
		std::string(R"json({"seq":3,"type":"response","request_seq":1,"success":true,"command":"other"})json") }) {
		FakeTransport transport;
		CDapSession session(transport);
		ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
		ASSERT_EQ(EDapSessionStatus::Sent, session.SendRequest({ .command = "threads" }).Status());
		EXPECT_EQ(EDapSessionStatus::ProtocolViolation, session.Feed(Frame(response)).Status());
		EXPECT_EQ(EDapSessionState::Failed, session.Snapshot().state);
		EXPECT_TRUE(session.Snapshot().pendingRequests.empty());
		EXPECT_EQ(1U, transport.CloseCount());
	}
	FakeTransport transport;
	CDapSession session(transport);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
	// A header fragment without CRLFCRLF is still valid incomplete stream input.
	// Complete the malformed header so the codec can reject it deterministically.
	EXPECT_EQ(EDapSessionStatus::CodecFailed, session.Feed("not a DAP frame\r\n\r\n").Status());
	EXPECT_EQ(EDapSessionOutcome::CodecFailure, session.Snapshot().outcome);
}

TEST(DapSession, CallerDrivenTimeoutAndCancellationFinalizeExactlyOnce)
{
	FakeTransport transport;
	CDapSession session(transport);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
	const auto timed = session.SendRequest({ .command = "one", .deadline = 9 });
	const auto cancelled = session.SendRequest({ .command = "two" });
	EXPECT_EQ(0U, session.Expire(8));
	EXPECT_EQ(1U, session.Expire(9));
	EXPECT_EQ(EDapSessionStatus::UnknownRequest, session.Cancel(*timed.RequestSequence()).Status());
	EXPECT_EQ(EDapSessionStatus::Cancelled, session.Cancel(*cancelled.RequestSequence()).Status());
	const auto snapshot = session.Snapshot();
	EXPECT_TRUE(snapshot.pendingRequests.empty());
	ASSERT_EQ(2U, snapshot.completedRequests.size());
	EXPECT_EQ(EDapRequestCompletionKind::TimedOut, snapshot.completedRequests[0].kind);
	EXPECT_EQ(EDapRequestCompletionKind::Cancelled, snapshot.completedRequests[1].kind);
}

TEST(DapSession, LateCancelledAndTimedOutResponsesAreSafelyIgnoredButUnknownDuplicatesFail)
{
	FakeTransport transport;
	CDapSession session(transport);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
	const auto cancelled = session.SendRequest({ .command = "cancelled" });
	const auto timedOut = session.SendRequest({ .command = "timed", .deadline = 5 });
	ASSERT_EQ(EDapSessionStatus::Cancelled, session.Cancel(*cancelled.RequestSequence()).Status());
	ASSERT_EQ(1U, session.Expire(5));
	std::vector<EDapSessionNotificationKind> kinds;
	auto listener = session.Observe([&](const auto& change) { kinds.push_back(change.Kind()); });
	ASSERT_TRUE(listener);
	EXPECT_EQ(EDapSessionStatus::Received, session.Feed(Frame(R"json({"seq":7,"type":"response","request_seq":1,"success":true,"command":"cancelled"})json")).Status());
	EXPECT_EQ(EDapSessionStatus::Received, session.Feed(Frame(R"json({"seq":8,"type":"response","request_seq":2,"success":true,"command":"timed"})json")).Status());
	EXPECT_EQ(EDapSessionState::Running, session.Snapshot().state);
	EXPECT_EQ(2U, std::count(kinds.begin(), kinds.end(), EDapSessionNotificationKind::LateResponseIgnored));
	EXPECT_EQ(EDapSessionStatus::ProtocolViolation, session.Feed(Frame(R"json({"seq":9,"type":"response","request_seq":1,"success":true,"command":"cancelled"})json")).Status());
}

TEST(DapSession, EvictionRemovesLateResponseMatch)
{
	FakeTransport transport;
	const DapSessionLimits limits{ .maximumCompletedRequests = 1 };
	CDapSession session(transport, limits);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
	ASSERT_EQ(EDapSessionStatus::Sent, session.SendRequest({ .command = "first" }).Status());
	ASSERT_EQ(EDapSessionStatus::Cancelled, session.Cancel(1).Status());
	ASSERT_EQ(EDapSessionStatus::Sent, session.SendRequest({ .command = "second", .deadline = 5 }).Status());
	ASSERT_EQ(1U, session.Expire(5));
	const auto snapshot = session.Snapshot();
	ASSERT_EQ(1U, snapshot.completedRequests.size());
	EXPECT_EQ(2U, snapshot.completedRequests.front().sequence);
	EXPECT_EQ(1U, snapshot.droppedCompletedRequestCount);
	EXPECT_EQ(EDapSessionStatus::Received, session.Feed(Frame(
		R"json({"seq":7,"type":"response","request_seq":2,"success":true,"command":"second"})json")).Status());
	EXPECT_EQ(EDapSessionStatus::ProtocolViolation, session.Feed(Frame(
		R"json({"seq":8,"type":"response","request_seq":1,"success":true,"command":"first"})json")).Status());
	EXPECT_EQ(1U, transport.CloseCount());
}

TEST(DapSession, FailedEncodingClosesBeforeNotifyingAndFinalizesTheReservedSequence)
{
	FakeTransport transport;
	CDapSession session(transport);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
	ASSERT_EQ(EDapSessionStatus::Sent, session.SendRequest({ .command = "first" }).Status());
	std::vector<DapSessionNotification> notices;
	auto subscription = session.Observe([&](const auto& notice) {
		EXPECT_EQ(1U, transport.CloseCount());
		EXPECT_TRUE(session.Snapshot().pendingRequests.empty());
		notices.push_back(notice);
	});
	ASSERT_TRUE(subscription);

	// Arrays are valid JSON but invalid DAP request arguments. Encoding
	// rejects this only after the sequence and request have been reserved.
	const auto failed = session.SendRequest({ .command = "second", .argumentsJson = "[]" });
	EXPECT_EQ(EDapSessionStatus::CodecFailed, failed.Status());
	EXPECT_EQ(2U, failed.RequestSequence());
	ASSERT_EQ(1U, transport.SentFrames().size());
	ASSERT_EQ(3U, notices.size());
	EXPECT_EQ(EDapSessionNotificationKind::RequestRejected, notices[0].Kind());
	EXPECT_EQ(1U, notices[0].RequestSequence());
	EXPECT_EQ(EDapSessionNotificationKind::RequestRejected, notices[1].Kind());
	EXPECT_EQ(2U, notices[1].RequestSequence());
	EXPECT_EQ(EDapSessionNotificationKind::Failed, notices[2].Kind());
	for (const auto& notice : notices) {
		EXPECT_EQ(EDapSessionOutcome::CodecFailure, notice.Outcome());
		EXPECT_EQ(EDapProtocolCodecError::InvalidMessage, notice.CodecError());
	}
	EXPECT_EQ(EDapSessionStatus::CodecFailed, session.NotifyTransportFailure().Status());
	EXPECT_EQ(EDapSessionStatus::CodecFailed, session.Close().Status());
	EXPECT_EQ(3U, notices.size());
	EXPECT_EQ(EDapSessionStatus::Stopped, session.Stop().Status());
	EXPECT_EQ(1U, transport.CloseCount());
	EXPECT_EQ(2U, session.Snapshot().completedRequests.size());
}

TEST(DapSession, RejectedSendFinalizesAllPendingExactlyOnce)
{
	FakeTransport transport;
	CDapSession session(transport);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
	ASSERT_EQ(EDapSessionStatus::Sent, session.SendRequest({ .command = "first" }).Status());
	transport.RejectSends();
	const auto rejected = session.SendRequest({ .command = "second" });
	ASSERT_EQ(EDapSessionStatus::TransportFailed, rejected.Status());
	ASSERT_EQ(2U, rejected.RequestSequence());
	const auto failed = session.Snapshot();
	EXPECT_TRUE(failed.transportClosed);
	EXPECT_TRUE(failed.pendingRequests.empty());
	ASSERT_EQ(2U, failed.completedRequests.size());
	for (const auto& request : failed.completedRequests) {
		EXPECT_EQ(EDapRequestCompletionKind::Rejected, request.kind);
		EXPECT_EQ(EDapSessionOutcome::TransportFailure, request.outcome);
	}
	EXPECT_EQ(EDapSessionStatus::TransportFailed, session.Close().Status());
	EXPECT_EQ(EDapSessionStatus::Stopped, session.Stop().Status());
	EXPECT_EQ(2U, session.Snapshot().completedRequests.size());
	EXPECT_EQ(1U, transport.CloseCount());
}

TEST(DapSession, DroppedListenerCopyKeepsRequestPending)
{
	class RefuseCopy final {
	public:
		RefuseCopy() = default;
		RefuseCopy(RefuseCopy&&) noexcept = default;
		RefuseCopy(const RefuseCopy&) { throw std::runtime_error("cannot copy observer"); }
		void operator()(const DapSessionNotification&) const { ADD_FAILURE(); }
	};

	FakeTransport transport;
	CDapSession session(transport);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
	std::vector<EDapSessionNotificationKind> seen;
	auto first = session.Observe([&](const auto& item) { seen.push_back(item.Kind()); });
	auto failing = session.Observe(RefuseCopy{});
	ASSERT_TRUE(first);
	ASSERT_TRUE(failing);
	ASSERT_EQ(EDapSessionStatus::Sent, session.SendRequest({ .command = "threads" }).Status());
	EXPECT_TRUE(seen.empty());
	const auto pending = session.Snapshot();
	EXPECT_EQ(1U, pending.droppedNotificationCount);
	ASSERT_EQ(1U, pending.pendingRequests.size());
	failing.reset();
	ASSERT_EQ(EDapSessionStatus::Cancelled, session.Cancel(pending.pendingRequests.front().sequence).Status());
	EXPECT_EQ(std::vector{ EDapSessionNotificationKind::RequestCancelled }, seen);
	EXPECT_EQ(1U, session.Snapshot().droppedNotificationCount);
}

TEST(DapSession, EnforcesPendingCapacityAndTransitionsOnTransportFailure)
{
	FakeTransport transport;
	const DapSessionLimits limits{ .maximumPendingRequests = 1 };
	CDapSession session(transport, limits);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
	EXPECT_EQ(EDapSessionStatus::Sent, session.SendRequest({ .command = "one" }).Status());
	EXPECT_EQ(EDapSessionStatus::PendingRequestLimitExceeded, session.SendRequest({ .command = "two" }).Status());
	EXPECT_EQ(EDapSessionStatus::TransportFailed, session.NotifyTransportFailure().Status());
	EXPECT_EQ(EDapSessionState::Failed, session.Snapshot().state);
	EXPECT_EQ(1U, transport.CloseCount());
}

TEST(DapSession, ReportsOutboundSequenceExhaustionWithoutReusingOrMisclassifyingCapacity)
{
	FakeTransport transport;
	const DapSessionLimits limits{ .maximumPendingRequests = 2, .maximumOutgoingSequence = 1 };
	CDapSession session(transport, limits);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());

	const auto first = session.SendRequest({ .command = "initialize" });
	const auto exhausted = session.SendRequest({ .command = "threads" });

	ASSERT_EQ(EDapSessionStatus::Sent, first.Status());
	EXPECT_EQ(1U, *first.RequestSequence());
	EXPECT_EQ(EDapSessionStatus::OutgoingSequenceExhausted, exhausted.Status());
	EXPECT_EQ(0U, session.Snapshot().nextOutgoingSequence);
	ASSERT_EQ(1U, transport.SentFrames().size());
}

TEST(DapSession, AcceptsFragmentedInputAndContainsListenerReentrancyAndExceptions)
{
	FakeTransport transport;
	CDapSession session(transport);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
	const auto request = session.SendRequest({ .command = "threads" });
	std::size_t calls{};
	auto listener = session.Observe([&](const auto&) {
		++calls;
		(void)session.Snapshot();
		if (calls == 1) (void)session.Cancel(*request.RequestSequence());
		throw std::runtime_error("contained");
	});
	ASSERT_TRUE(listener);
	const auto frame = Frame(R"json({"seq":8,"type":"event","event":"initialized"})json");
	for (const char character : frame) EXPECT_EQ(EDapSessionStatus::Received, session.Feed(std::string_view(&character, 1)).Status());
	EXPECT_GE(calls, 1U);
	EXPECT_TRUE(session.Snapshot().pendingRequests.empty());
}

TEST(DapSession, ReentrantCloseDuringTransportSendReturnsTerminalInsteadOfSent)
{
	FakeTransport transport;
	CDapSession session(transport);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
	transport.OnSend([&session] { EXPECT_EQ(EDapSessionStatus::Closed, session.Close().Status()); });
	const auto sent = session.SendRequest({ .command = "initialize" });
	EXPECT_EQ(EDapSessionStatus::Closed, sent.Status());
	EXPECT_TRUE(session.Snapshot().pendingRequests.empty());
	EXPECT_EQ(1U, transport.CloseCount());
}

TEST(DapSession, ConcurrentCloseWaitsUntilPhysicalTransportSendCompletes)
{
	using namespace std::chrono_literals;

	BlockingTransport transport;
	CDapSession session(transport);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());

	std::promise<DapSessionResult> sendPromise;
	auto sendFuture = sendPromise.get_future();
	std::thread sender([&] { sendPromise.set_value(session.SendRequest({ .command = "initialize" })); });

	const bool sendEntered = transport.WaitForSendEntered(2s);
	EXPECT_TRUE(sendEntered);
	if (!sendEntered) {
		transport.ReleaseSend();
		sender.join();
		return;
	}

	std::promise<void> closeStartedPromise;
	auto closeStarted = closeStartedPromise.get_future();
	std::promise<DapSessionResult> closePromise;
	auto closeFuture = closePromise.get_future();
	std::thread closer([&] {
		closeStartedPromise.set_value();
		closePromise.set_value(session.Close());
	});
	const auto closeStartedStatus = closeStarted.wait_for(2s);

	const auto prematureClose = closeStartedStatus == std::future_status::ready
		? closeFuture.wait_for(50ms) : std::future_status::deferred;
	const auto whileBlocked = session.Snapshot();
	transport.ReleaseSend();

	const auto sendReady = sendFuture.wait_for(2s);
	const auto closeReady = closeFuture.wait_for(2s);
	const auto sendResult = sendFuture.get();
	const auto closeResult = closeFuture.get();
	sender.join();
	closer.join();

	EXPECT_EQ(std::future_status::ready, closeStartedStatus);
	EXPECT_EQ(std::future_status::ready, sendReady);
	EXPECT_EQ(std::future_status::ready, closeReady);
	EXPECT_EQ(std::future_status::timeout, prematureClose);
	EXPECT_EQ(EDapSessionState::Running, whileBlocked.state);
	EXPECT_EQ(1U, whileBlocked.pendingRequests.size());
	EXPECT_EQ(EDapSessionStatus::Sent, sendResult.Status());
	EXPECT_EQ(EDapSessionStatus::Closed, closeResult.Status());
	EXPECT_EQ(1U, transport.CloseCount());
	EXPECT_EQ(EDapSessionState::Closed, session.Snapshot().state);
}

TEST(DapSession, ExternalStopWaitsForAStartedNotificationCallbackToFinish)
{
	using namespace std::chrono_literals;

	FakeTransport transport;
	CDapSession session(transport);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());

	std::mutex callbackMutex;
	std::condition_variable callbackChanged;
	bool callbackEntered{};
	bool releaseCallback{};
	auto listener = session.Observe([&](const DapSessionNotification& notification) {
		if (notification.Kind() != EDapSessionNotificationKind::RequestSent) return;
		std::unique_lock lock(callbackMutex);
		callbackEntered = true;
		callbackChanged.notify_all();
		callbackChanged.wait(lock, [&] { return releaseCallback; });
	});
	ASSERT_TRUE(listener);

	std::promise<DapSessionResult> sendPromise;
	auto sendFuture = sendPromise.get_future();
	std::thread sender([&] { sendPromise.set_value(session.SendRequest({ .command = "initialize" })); });
	{
		std::unique_lock lock(callbackMutex);
		const auto entered = callbackChanged.wait_for(lock, 2s, [&] { return callbackEntered; });
		EXPECT_TRUE(entered);
		if (!entered) {
			releaseCallback = true;
			callbackChanged.notify_all();
		}
	}

	std::promise<void> stopStartedPromise;
	auto stopStartedFuture = stopStartedPromise.get_future();
	std::promise<DapSessionResult> stopPromise;
	auto stopFuture = stopPromise.get_future();
	std::thread stopper([&] {
		stopStartedPromise.set_value();
		stopPromise.set_value(session.Stop());
	});

	const auto stopStarted = stopStartedFuture.wait_for(2s);
	const auto prematureStop = stopStarted == std::future_status::ready ? stopFuture.wait_for(50ms) : std::future_status::deferred;
	{
		std::lock_guard lock(callbackMutex);
		releaseCallback = true;
		callbackChanged.notify_all();
	}

	const auto sendReady = sendFuture.wait_for(2s);
	const auto stopReady = stopFuture.wait_for(2s);
	const auto send = sendFuture.get();
	const auto stop = stopFuture.get();
	sender.join();
	stopper.join();

	EXPECT_EQ(std::future_status::ready, stopStarted);
	EXPECT_EQ(std::future_status::timeout, prematureStop);
	EXPECT_EQ(std::future_status::ready, sendReady);
	EXPECT_EQ(std::future_status::ready, stopReady);
	EXPECT_EQ(EDapSessionStatus::Sent, send.Status());
	EXPECT_EQ(EDapSessionStatus::Stopped, stop.Status());
	EXPECT_FALSE(stop.CallbackDrainDeferred());
	EXPECT_EQ(EDapSessionState::Stopped, session.Snapshot().state);
}

TEST(DapSession, ReentrantNotificationTerminalCallsReportDeferredCallbackDrain)
{
	for (const auto operation : { 0, 1 }) {
		FakeTransport transport;
		CDapSession session(transport);
		ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
		std::optional<DapSessionResult> terminal;
		auto listener = session.Observe([&](const DapSessionNotification& notification) {
			if (notification.Kind() != EDapSessionNotificationKind::RequestSent || terminal) return;
			terminal = operation == 0 ? session.Close() : session.Stop();
		});
		ASSERT_TRUE(listener);

		EXPECT_EQ(EDapSessionStatus::Sent, session.SendRequest({ .command = "initialize" }).Status());
		ASSERT_TRUE(terminal.has_value());
		EXPECT_TRUE(terminal->CallbackDrainDeferred());
		EXPECT_EQ(operation == 0 ? EDapSessionStatus::Closed : EDapSessionStatus::Stopped, terminal->Status());
		EXPECT_EQ(operation == 0 ? EDapSessionState::Closed : EDapSessionState::Stopped, session.Snapshot().state);
		const auto final = session.Stop();
		EXPECT_EQ(EDapSessionStatus::Stopped, final.Status());
		EXPECT_FALSE(final.CallbackDrainDeferred());
		EXPECT_FALSE(session.Observe([](const auto&) {}));
	}
}

TEST(DapSession, CloseAndStopAreTerminalAndCloseTransportOnlyOnce)
{
	FakeTransport transport;
	CDapSession session(transport);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
	ASSERT_EQ(EDapSessionStatus::Sent, session.SendRequest({ .command = "disconnect" }).Status());
	EXPECT_EQ(EDapSessionStatus::Closed, session.Close().Status());
	EXPECT_TRUE(session.Snapshot().pendingRequests.empty());
	EXPECT_EQ(EDapSessionStatus::Closed, session.SendRequest({ .command = "later" }).Status());
	EXPECT_EQ(EDapSessionStatus::Stopped, session.Stop().Status());
	EXPECT_EQ(EDapSessionStatus::Stopped, session.Stop().Status());
	EXPECT_EQ(1U, transport.CloseCount());
}

TEST(DapSession, StopDeliversCommittedTerminalNotificationsThenDropsSubscriptions)
{
	FakeTransport transport;
	CDapSession session(transport);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
	ASSERT_EQ(EDapSessionStatus::Sent, session.SendRequest({ .command = "disconnect" }).Status());
	std::vector<EDapSessionNotificationKind> observed;
	auto listener = session.Observe([&observed](const auto& change) { observed.push_back(change.Kind()); });
	ASSERT_TRUE(listener);
	EXPECT_EQ(EDapSessionStatus::Stopped, session.Stop().Status());
	EXPECT_NE(observed.end(), std::find(observed.begin(), observed.end(), EDapSessionNotificationKind::RequestRejected));
	EXPECT_NE(observed.end(), std::find(observed.begin(), observed.end(), EDapSessionNotificationKind::Stopped));
	EXPECT_FALSE(session.Observe([](const auto&) {}));
}

TEST(DapSession, CompletedHistoryRemainsObservableWhenNotificationQueueOverflows)
{
	FakeTransport transport;
	const DapSessionLimits limits{ .maximumCompletedRequests = 2, .maximumPendingNotifications = 1 };
	CDapSession session(transport, limits);
	ASSERT_EQ(EDapSessionStatus::Started, session.Start().Status());
	bool expanded{};
	auto listener = session.Observe([&](const auto& change) {
		if (expanded || change.Kind() != EDapSessionNotificationKind::RequestSent) return;
		expanded = true;
		const auto two = session.SendRequest({ .command = "two" });
		ASSERT_EQ(EDapSessionStatus::Sent, two.Status());
		ASSERT_EQ(EDapSessionStatus::Cancelled, session.Cancel(*change.RequestSequence()).Status());
		ASSERT_EQ(EDapSessionStatus::Cancelled, session.Cancel(*two.RequestSequence()).Status());
	});
	ASSERT_TRUE(listener);
	ASSERT_EQ(EDapSessionStatus::Sent, session.SendRequest({ .command = "one" }).Status());
	const auto snapshot = session.Snapshot();
	ASSERT_EQ(2U, snapshot.completedRequests.size());
	EXPECT_EQ(EDapRequestCompletionKind::Cancelled, snapshot.completedRequests[0].kind);
	EXPECT_EQ(EDapRequestCompletionKind::Cancelled, snapshot.completedRequests[1].kind);
	EXPECT_GT(snapshot.droppedNotificationCount, 0U);
}

} // namespace
