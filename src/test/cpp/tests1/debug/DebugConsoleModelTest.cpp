/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include <gtest/gtest.h>

#include "debug/console/DebugConsoleModel.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace {

using namespace debug::console;

TEST(DebugConsoleModel, FencesOldGenerationsAndRequiresExplicitDispose)
{
	CDebugConsoleModel model;
	EXPECT_EQ(EDebugConsoleModelStatus::InvalidArgument, model.StartSession(0).Status());
	EXPECT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(7).Status());
	EXPECT_EQ(EDebugConsoleModelStatus::SessionActive, model.StartSession(7).Status());
	EXPECT_EQ(EDebugConsoleModelStatus::StaleGeneration, model.StartSession(8).Status());
	EXPECT_EQ(EDebugConsoleModelStatus::StaleGeneration, model.AppendOutput(6, EDebugConsoleOutputCategory::Stdout, "old").Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.SubmitReplInput(7, "same-client-operation", "old session").Status());
	EXPECT_EQ(EDebugConsoleModelStatus::SessionDisposed, model.DisposeSession(7).Status());
	EXPECT_EQ(EDebugConsoleModelStatus::SessionDisposed, model.AppendOutput(7, EDebugConsoleOutputCategory::Stdout, "late").Status());
	EXPECT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(8).Status());
	EXPECT_EQ(EDebugConsoleModelStatus::Accepted, model.SubmitReplInput(8, "same-client-operation", "new session").Status());
	EXPECT_EQ(EDebugConsoleModelStatus::StaleGeneration, model.AppendOutput(7, EDebugConsoleOutputCategory::Stdout, "old").Status());
}

TEST(DebugConsoleModel, AppendsStructuredTranscriptAndBoundsItDeterministically)
{
	const DebugConsoleLimits limits{
		.maximumTranscriptEntries = 2,
	};
	CDebugConsoleModel model(limits);
	ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(1).Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.AppendOutput(1, EDebugConsoleOutputCategory::Stdout, "one").Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.AppendOutput(1, EDebugConsoleOutputCategory::Stderr, "two").Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.AppendOutput(1, EDebugConsoleOutputCategory::Important, "three").Status());
	const auto snapshot = model.Snapshot();
	ASSERT_EQ(2U, snapshot.transcript.size());
	EXPECT_EQ(2U, snapshot.transcript[0].sequence);
	EXPECT_EQ(EDebugConsoleOutputCategory::Stderr, snapshot.transcript[0].category);
	EXPECT_EQ("three", snapshot.transcript[1].text);
	EXPECT_EQ(1U, snapshot.droppedTranscriptEntryCount);
}

TEST(DebugConsoleModel, ReplAllocatesIdsKeepsHistoryAndReplaysExactOperations)
{
	CDebugConsoleModel model;
	ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(4).Status());
	const auto first = model.SubmitReplInput(4, "client-1", "counter + 1", 20);
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, first.Status());
	ASSERT_TRUE(first.RequestId());
	const auto replay = model.SubmitReplInput(4, "client-1", "counter + 1", 20);
	EXPECT_EQ(EDebugConsoleModelStatus::Replayed, replay.Status());
	EXPECT_EQ(first.RequestId(), replay.RequestId());
	EXPECT_EQ(EDebugConsoleModelStatus::Conflict, model.SubmitReplInput(4, "client-1", "counter + 2", 20).Status());
	EXPECT_EQ(EDebugConsoleModelStatus::Conflict, model.SubmitReplInput(4, "client-1", "counter + 1", 21).Status());
	const auto second = model.SubmitReplInput(4, "client-2", "counter + 2");
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, second.Status());
	EXPECT_EQ(2U, *second.RequestId());
	const auto snapshot = model.Snapshot();
	ASSERT_EQ(2U, snapshot.history.size());
	EXPECT_EQ("counter + 1", snapshot.history[0].expression);
	EXPECT_EQ("counter + 2", snapshot.history[1].expression);
	ASSERT_EQ(2U, snapshot.pendingEvaluations.size());
	EXPECT_EQ("client-1", snapshot.pendingEvaluations[0].operationId);
}

TEST(DebugConsoleModel, ReplayLedgerPreservesSnapshotsAcrossCompletionAndEviction)
{
	CDebugConsoleModel model({ .maximumCompletedEvaluations = 0 });
	ASSERT_TRUE(model.StartSession(1).Succeeded());
	const auto original = model.SubmitReplInput(1, "op", "first", 5);
	ASSERT_TRUE(original.RequestId());
	const auto before = model.Snapshot();
	ASSERT_EQ(1U, before.pendingEvaluations.size());
	ASSERT_TRUE(model.CompleteEvaluation(1, *original.RequestId(), "ok").Succeeded());
	EXPECT_EQ(original.RequestId(), model.SubmitReplInput(1, "op", "first", 5).RequestId());
	const auto next = model.SubmitReplInput(1, "other", "second", 6);
	ASSERT_TRUE(next.RequestId());
	ASSERT_EQ(1U, model.ExpireEvaluations(1, 6).ExpiredCount());
	const auto reused = model.SubmitReplInput(1, "op", "third", 7);
	ASSERT_TRUE(reused.RequestId());
	EXPECT_NE(original.RequestId(), reused.RequestId());
	EXPECT_EQ("first", before.pendingEvaluations.front().expression);
	EXPECT_EQ(5U, before.pendingEvaluations.front().deadline);
	const auto after = model.Snapshot();
	ASSERT_EQ(1U, after.pendingEvaluations.size());
	EXPECT_EQ("third", after.pendingEvaluations.front().expression);
	ASSERT_EQ(1U, after.completedEvaluations.size());
	EXPECT_EQ("second", after.completedEvaluations.front().expression);
}

TEST(DebugConsoleModel, RetainsOnlyTheSubmittedAndCompletedTextRanges)
{
	CDebugConsoleModel model;
	ASSERT_TRUE(model.StartSession(1).Succeeded());
	std::string buffer = "op:first!";
	const auto original = model.SubmitReplInput(1,
		std::string_view(buffer).substr(0, 2), std::string_view(buffer).substr(3, 5));
	ASSERT_TRUE(original.RequestId());
	buffer = "ok!";
	EXPECT_EQ(original.RequestId(), model.SubmitReplInput(1, "op", "first").RequestId());
	ASSERT_TRUE(model.CompleteEvaluation(1, *original.RequestId(), std::string_view(buffer).substr(0, 2)).Succeeded());
	buffer = "reused";
	const auto snapshot = model.Snapshot();
	ASSERT_EQ(1U, snapshot.history.size());
	EXPECT_EQ("first", snapshot.history.front().expression);
	ASSERT_EQ(1U, snapshot.completedEvaluations.size());
	const auto& completed = snapshot.completedEvaluations.front();
	EXPECT_EQ("op", completed.operationId);
	EXPECT_EQ("first", completed.expression);
	EXPECT_EQ("ok", completed.detail);
}

TEST(DebugConsoleModel, RejectsInvalidInputAndCapsPendingAndHistory)
{
	const DebugConsoleLimits limits{
		.maximumHistoryEntries = 1,
		.maximumPendingEvaluations = 1,
		.maximumExpressionLength = 3,
	};
	CDebugConsoleModel model(limits);
	ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(1).Status());
	EXPECT_EQ(EDebugConsoleModelStatus::InvalidArgument, model.SubmitReplInput(1, "", "x").Status());
	EXPECT_EQ(EDebugConsoleModelStatus::InvalidArgument, model.SubmitReplInput(1, "a", "").Status());
	EXPECT_EQ(EDebugConsoleModelStatus::InvalidArgument, model.SubmitReplInput(1, "a", "long").Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.SubmitReplInput(1, "a", "one").Status());
	EXPECT_EQ(EDebugConsoleModelStatus::PendingLimitExceeded, model.SubmitReplInput(1, "b", "two").Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.CompleteEvaluation(1, 1).Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.SubmitReplInput(1, "b", "two").Status());
	const auto snapshot = model.Snapshot();
	ASSERT_EQ(1U, snapshot.history.size());
	EXPECT_EQ("two", snapshot.history.front().expression);
	EXPECT_EQ(1U, snapshot.droppedHistoryEntryCount);
}

TEST(DebugConsoleModel, RejectsInvalidEnumsAndUtf8AcrossEveryTextIngress)
{
	CDebugConsoleModel model;
	const std::string invalidUtf8("\xc3\x28", 2);
	ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(1).Status());
	EXPECT_EQ(EDebugConsoleModelStatus::InvalidArgument,
		model.AppendOutput(1, static_cast<EDebugConsoleOutputCategory>(255), "valid").Status());
	EXPECT_EQ(EDebugConsoleModelStatus::InvalidArgument,
		model.AppendOutput(1, EDebugConsoleOutputCategory::Console, invalidUtf8).Status());
	EXPECT_EQ(EDebugConsoleModelStatus::InvalidArgument, model.SubmitReplInput(1, invalidUtf8, "expression").Status());
	EXPECT_EQ(EDebugConsoleModelStatus::InvalidArgument, model.SubmitReplInput(1, "operation", invalidUtf8).Status());
	const auto accepted = model.SubmitReplInput(1, "operation", "expression");
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, accepted.Status());
	ASSERT_TRUE(accepted.RequestId());
	EXPECT_EQ(EDebugConsoleModelStatus::InvalidArgument, model.CompleteEvaluation(1, *accepted.RequestId(), invalidUtf8).Status());
	const auto invalidExpiry = model.ExpireEvaluations(1, 99, invalidUtf8);
	EXPECT_EQ(EDebugConsoleModelStatus::InvalidArgument, invalidExpiry.Status());
	EXPECT_EQ(0U, invalidExpiry.ExpiredCount());
	EXPECT_EQ(EDebugConsoleModelStatus::Accepted, model.CompleteEvaluation(1, *accepted.RequestId(), "valid").Status());
}

TEST(DebugConsoleModel, FencesTranscriptHistoryAndEvaluationIdExhaustionWithoutWrapping)
{
	{
		const DebugConsoleLimits limits{
			.maximumTranscriptEntries = 1,
			.maximumTranscriptSequence = 1,
		};
		CDebugConsoleModel model(limits);
		ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(1).Status());
		ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.AppendOutput(1, EDebugConsoleOutputCategory::Console, "first").Status());
		EXPECT_EQ(EDebugConsoleModelStatus::SequenceExhausted, model.AppendOutput(1, EDebugConsoleOutputCategory::Console, "second").Status());
		const auto snapshot = model.Snapshot();
		ASSERT_EQ(1U, snapshot.transcript.size());
		EXPECT_EQ(1U, snapshot.transcript.front().sequence);
		EXPECT_EQ("first", snapshot.transcript.front().text);
		EXPECT_EQ(0U, snapshot.nextTranscriptSequence);
		EXPECT_EQ(0U, snapshot.droppedTranscriptEntryCount);
	}
	{
		const DebugConsoleLimits limits{
			.maximumEvaluationRequestId = 2,
			.maximumHistorySequence = 1,
		};
		CDebugConsoleModel model(limits);
		ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(1).Status());
		ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.SubmitReplInput(1, "first", "first").Status());
		ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.CompleteEvaluation(1, 1).Status());
		EXPECT_EQ(EDebugConsoleModelStatus::SequenceExhausted, model.SubmitReplInput(1, "second", "second").Status());
		const auto snapshot = model.Snapshot();
		ASSERT_EQ(1U, snapshot.history.size());
		EXPECT_EQ(1U, snapshot.history.front().sequence);
		EXPECT_EQ(2U, snapshot.nextEvaluationRequestId);
		EXPECT_EQ(0U, snapshot.nextHistorySequence);
	}
	{
		const DebugConsoleLimits limits{
			.maximumEvaluationRequestId = 1,
			.maximumHistorySequence = 2,
		};
		CDebugConsoleModel model(limits);
		ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(1).Status());
		ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.SubmitReplInput(1, "first", "first").Status());
		ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.CompleteEvaluation(1, 1).Status());
		EXPECT_EQ(EDebugConsoleModelStatus::SequenceExhausted, model.SubmitReplInput(1, "second", "second").Status());
		EXPECT_EQ(0U, model.Snapshot().nextEvaluationRequestId);
	}
}

TEST(DebugConsoleModel, RecordsEveryExplicitEvaluationTerminalExactlyOnce)
{
	CDebugConsoleModel model;
	ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(11).Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.SubmitReplInput(11, "complete", "a").Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.SubmitReplInput(11, "fail", "b").Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.SubmitReplInput(11, "cancel", "c").Status());
	EXPECT_EQ(EDebugConsoleModelStatus::Accepted, model.CompleteEvaluation(11, 1, "value").Status());
	EXPECT_EQ(EDebugConsoleModelStatus::Accepted, model.FailEvaluation(11, 2, "bad expression").Status());
	EXPECT_EQ(EDebugConsoleModelStatus::Accepted, model.CancelEvaluation(11, 3, "user cancel").Status());
	EXPECT_EQ(EDebugConsoleModelStatus::AlreadyTerminal, model.CompleteEvaluation(11, 1).Status());
	EXPECT_EQ(EDebugConsoleModelStatus::UnknownRequest, model.CancelEvaluation(11, 99).Status());
	const auto snapshot = model.Snapshot();
	ASSERT_EQ(3U, snapshot.completedEvaluations.size());
	EXPECT_EQ(EDebugConsoleEvaluationTerminal::Completed, snapshot.completedEvaluations[0].terminal);
	EXPECT_EQ(EDebugConsoleEvaluationTerminal::Failed, snapshot.completedEvaluations[1].terminal);
	EXPECT_EQ(EDebugConsoleEvaluationTerminal::Cancelled, snapshot.completedEvaluations[2].terminal);
	EXPECT_EQ("bad expression", snapshot.completedEvaluations[1].detail);
}

TEST(DebugConsoleModel, ExpiresOnlyCallerSelectedDeadlines)
{
	CDebugConsoleModel model;
	ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(2).Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.SubmitReplInput(2, "a", "a", 9).Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.SubmitReplInput(2, "b", "b", 10).Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.SubmitReplInput(2, "c", "c").Status());
	const auto staleExpiry = model.ExpireEvaluations(1, 99);
	EXPECT_EQ(EDebugConsoleModelStatus::StaleGeneration, staleExpiry.Status());
	EXPECT_EQ(0U, staleExpiry.ExpiredCount());
	const auto firstExpiry = model.ExpireEvaluations(2, 9, "deadline");
	EXPECT_EQ(EDebugConsoleModelStatus::Accepted, firstExpiry.Status());
	EXPECT_EQ(1U, firstExpiry.ExpiredCount());
	const auto secondExpiry = model.ExpireEvaluations(2, 10);
	EXPECT_EQ(EDebugConsoleModelStatus::Accepted, secondExpiry.Status());
	EXPECT_EQ(1U, secondExpiry.ExpiredCount());
	const auto snapshot = model.Snapshot();
	ASSERT_EQ(1U, snapshot.pendingEvaluations.size());
	EXPECT_EQ("c", snapshot.pendingEvaluations[0].expression);
	ASSERT_EQ(2U, snapshot.completedEvaluations.size());
	EXPECT_EQ(EDebugConsoleEvaluationTerminal::Expired, snapshot.completedEvaluations[0].terminal);
	EXPECT_EQ("deadline", snapshot.completedEvaluations[0].detail);
}

TEST(DebugConsoleModel, BoundsCompletedRecordsAndOperationRetentionTogether)
{
	const DebugConsoleLimits limits{
		.maximumCompletedEvaluations = 1,
	};
	CDebugConsoleModel model(limits);
	ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(1).Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.SubmitReplInput(1, "a", "one").Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.CompleteEvaluation(1, 1).Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.SubmitReplInput(1, "b", "two").Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.CompleteEvaluation(1, 2).Status());
	EXPECT_EQ(EDebugConsoleModelStatus::Accepted, model.SubmitReplInput(1, "a", "new").Status());
	const auto snapshot = model.Snapshot();
	ASSERT_EQ(1U, snapshot.completedEvaluations.size());
	EXPECT_EQ("b", snapshot.completedEvaluations[0].operationId);
	EXPECT_EQ(1U, snapshot.droppedCompletedEvaluationCount);
}

TEST(DebugConsoleModel, StopWhileCopyingListenerCompletesAfterItsCommittedBatch)
{
	class StopOnCopy final {
	public:
		StopOnCopy(CDebugConsoleModel& model, std::optional<DebugConsoleModelResult>& result,
			std::vector<EDebugConsoleNotificationKind>& seen) noexcept
			: m_model(model), m_result(result), m_seen(seen) {}
		StopOnCopy(StopOnCopy&&) noexcept = default;
		StopOnCopy(const StopOnCopy& source)
			: StopOnCopy(source.m_model, source.m_result, source.m_seen)
		{
			if (!m_result) m_result = m_model.Stop();
		}
		void operator()(const DebugConsoleNotification& notification) const { m_seen.push_back(notification.kind); }
	private:
		CDebugConsoleModel& m_model;
		std::optional<DebugConsoleModelResult>& m_result;
		std::vector<EDebugConsoleNotificationKind>& m_seen;
	};

	CDebugConsoleModel model;
	ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(1).Status());
	std::optional<DebugConsoleModelResult> result;
	std::vector<EDebugConsoleNotificationKind> seen;
	auto subscription = model.Observe(StopOnCopy(model, result, seen));
	ASSERT_TRUE(subscription);
	EXPECT_EQ(EDebugConsoleModelStatus::Accepted, model.AppendOutput(1, EDebugConsoleOutputCategory::Console, "done").Status());
	ASSERT_TRUE(result);
	EXPECT_EQ(EDebugConsoleModelStatus::StopNotificationDrainDeferred, result->Status());
	EXPECT_EQ(EDebugConsoleModelStatus::Stopped, model.Stop().Status());
	EXPECT_EQ(std::vector<EDebugConsoleNotificationKind>({
		EDebugConsoleNotificationKind::OutputAppended, EDebugConsoleNotificationKind::Stopped }), seen);
	EXPECT_EQ(0u, model.Snapshot().droppedNotificationCount);
}

TEST(DebugConsoleModel, DroppedListenerCopyKeepsEvaluationAndReplay)
{
	class RefuseCopy final {
	public:
		RefuseCopy() = default;
		RefuseCopy(RefuseCopy&&) noexcept = default;
		RefuseCopy(const RefuseCopy&) { throw std::runtime_error("cannot copy observer"); }
		void operator()(const DebugConsoleNotification&) const { ADD_FAILURE(); }
	};

	CDebugConsoleModel model;
	ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(1).Status());
	auto failing = model.Observe(RefuseCopy{});
	ASSERT_TRUE(failing);
	const auto submitted = model.SubmitReplInput(1, "operation", "value", 42);
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, submitted.Status());
	const auto replay = model.SubmitReplInput(1, "operation", "value", 42);
	ASSERT_EQ(EDebugConsoleModelStatus::Replayed, replay.Status());
	EXPECT_EQ(submitted.RequestId(), replay.RequestId());
	EXPECT_EQ(1U, model.Snapshot().droppedNotificationCount);
	ASSERT_EQ(1U, model.ExpireEvaluations(1, 42).ExpiredCount());
	const auto snapshot = model.Snapshot();
	EXPECT_TRUE(snapshot.pendingEvaluations.empty());
	EXPECT_EQ(1U, snapshot.history.size());
	ASSERT_EQ(1U, snapshot.completedEvaluations.size());
	EXPECT_EQ(EDebugConsoleEvaluationTerminal::Expired, snapshot.completedEvaluations.front().terminal);
	EXPECT_EQ(2U, snapshot.droppedNotificationCount);
	failing.reset();
	EXPECT_EQ(EDebugConsoleModelStatus::SessionDisposed, model.DisposeSession(1).Status());
	EXPECT_EQ(2U, model.Snapshot().droppedNotificationCount);
}

TEST(DebugConsoleModel, DisposeAndStopCancelPendingAndFenceFurtherWork)
{
	CDebugConsoleModel model;
	std::vector<EDebugConsoleNotificationKind> notifications;
	auto listener = model.Observe([&](const DebugConsoleNotification& notification) { notifications.push_back(notification.kind); });
	ASSERT_TRUE(listener);
	ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(3).Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.SubmitReplInput(3, "a", "a").Status());
	ASSERT_EQ(EDebugConsoleModelStatus::SessionDisposed, model.DisposeSession(3).Status());
	ASSERT_EQ(1U, model.Snapshot().completedEvaluations.size());
	EXPECT_EQ(EDebugConsoleEvaluationTerminal::Cancelled, model.Snapshot().completedEvaluations[0].terminal);
	ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(4).Status());
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.SubmitReplInput(4, "b", "b").Status());
	EXPECT_EQ(EDebugConsoleModelStatus::Stopped, model.Stop().Status());
	EXPECT_TRUE(model.Snapshot().stopped);
	EXPECT_FALSE(model.Snapshot().activeSessionGeneration);
	EXPECT_NE(notifications.end(), std::find(notifications.begin(), notifications.end(), EDebugConsoleNotificationKind::Stopped));
	EXPECT_EQ(EDebugConsoleModelStatus::Stopped, model.AppendOutput(4, EDebugConsoleOutputCategory::Console, "late").Status());
	EXPECT_EQ(EDebugConsoleModelStatus::Stopped, model.StartSession(5).Status());
}

TEST(DebugConsoleModel, DestructorFinalizesWithoutDispatchingBorrowedListeners)
{
	std::size_t notifications{};
	DebugConsoleSubscription registration;
	{
		CDebugConsoleModel model;
		ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(1).Status());
		registration = model.Observe([&notifications](const auto&) { ++notifications; });
		ASSERT_TRUE(registration);
	}
	registration.reset();
	EXPECT_EQ(0U, notifications);
}

TEST(DebugConsoleModel, StopReleasesCapturedStateOutsideLock)
{
	class Capture final {
	public:
		Capture(CDebugConsoleModel& owner, DebugConsoleModelResult& observed) noexcept
			: m_owner(owner), m_observed(observed) {}
		~Capture() { m_observed = m_owner.Stop(); }
	private:
		CDebugConsoleModel& m_owner;
		DebugConsoleModelResult& m_observed;
	};

	CDebugConsoleModel model;
	ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(1).Status());
	DebugConsoleModelResult reentrant;
	auto captured = std::make_shared<Capture>(model, reentrant);
	std::weak_ptr<Capture> lifetime = captured;
	auto registration = model.Observe([captured](const auto&) { (void)captured; });
	ASSERT_TRUE(registration);
	captured.reset();
	EXPECT_FALSE(lifetime.expired());
	EXPECT_EQ(EDebugConsoleModelStatus::Stopped, model.Stop().Status());
	EXPECT_TRUE(lifetime.expired());
	EXPECT_EQ(EDebugConsoleModelStatus::StopNotificationDrainDeferred, reentrant.Status());
}

TEST(DebugConsoleModel, ResetAffectsNextBatchAndFreesCapacity)
{
	const DebugConsoleLimits limits{
		.maximumSubscriptions = 2,
	};
	CDebugConsoleModel model(limits);
	ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(1).Status());
	std::vector<std::uint64_t> original;
	std::vector<std::uint64_t> replacement;
	DebugConsoleSubscription second;
	DebugConsoleSubscription next;
	auto first = model.Observe([&](const auto& notice) {
		if (notice.transcriptSequence != 1) return;
		ASSERT_EQ(EDebugConsoleModelStatus::Accepted,
			model.AppendOutput(1, EDebugConsoleOutputCategory::Console, "queued").Status());
		second.reset();
		next = model.Observe([&](const auto& item) {
			if (item.transcriptSequence) replacement.push_back(*item.transcriptSequence);
		});
	});
	ASSERT_TRUE(first);
	second = model.Observe([&](const auto& item) {
		if (item.transcriptSequence) original.push_back(*item.transcriptSequence);
	});
	ASSERT_TRUE(second);
	EXPECT_FALSE(model.Observe([](const auto&) {}));
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted,
		model.AppendOutput(1, EDebugConsoleOutputCategory::Console, "first").Status());
	ASSERT_TRUE(next);
	EXPECT_EQ(std::vector<std::uint64_t>{ 1 }, original);
	EXPECT_EQ(std::vector<std::uint64_t>{ 2 }, replacement);
	EXPECT_EQ(EDebugConsoleModelStatus::Stopped, model.Stop().Status());
	EXPECT_FALSE(model.Observe([](const auto&) {}));
}

TEST(DebugConsoleModel, DeliversListenersOutsideLocksWithReentrancyAndExceptionContainment)
{
	std::vector<EDebugConsoleNotificationKind> received;
	bool appendedReentrant{};
	CDebugConsoleModel model;
	ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(1).Status());
	auto listener = model.Observe([&](const DebugConsoleNotification& notification) {
		received.push_back(notification.kind);
		if (notification.kind == EDebugConsoleNotificationKind::OutputAppended && !appendedReentrant) {
			appendedReentrant = true;
			EXPECT_EQ(EDebugConsoleModelStatus::Accepted, model.AppendOutput(1, EDebugConsoleOutputCategory::Console, "reentrant").Status());
		}
	});
	ASSERT_TRUE(listener);
	auto throwing = model.Observe([](const DebugConsoleNotification&) { throw std::runtime_error("host callback"); });
	ASSERT_TRUE(throwing);
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.AppendOutput(1, EDebugConsoleOutputCategory::Console, "first").Status());
	const auto snapshot = model.Snapshot();
	ASSERT_EQ(2U, snapshot.transcript.size());
	EXPECT_EQ("first", snapshot.transcript[0].text);
	EXPECT_EQ("reentrant", snapshot.transcript[1].text);
	EXPECT_GE(received.size(), 2U);
	EXPECT_EQ(EDebugConsoleModelStatus::Stopped, model.Stop().Status());
}

TEST(DebugConsoleModel, BoundsReentrantNotificationQueueAndSubscriptions)
{
	const DebugConsoleLimits limits{
		.maximumPendingNotifications = 1,
		.maximumSubscriptions = 1,
	};
	CDebugConsoleModel model(limits);
	ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(1).Status());
	auto listener = model.Observe([&](const DebugConsoleNotification& notification) {
		if (notification.kind == EDebugConsoleNotificationKind::OutputAppended && notification.transcriptSequence && *notification.transcriptSequence == 1) {
			ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.AppendOutput(1, EDebugConsoleOutputCategory::Console, "two").Status());
			ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.AppendOutput(1, EDebugConsoleOutputCategory::Console, "three").Status());
		}
	});
	ASSERT_TRUE(listener);
	EXPECT_FALSE(model.Observe([](const DebugConsoleNotification&) {}));
	ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.AppendOutput(1, EDebugConsoleOutputCategory::Console, "one").Status());
	EXPECT_EQ(1U, model.Snapshot().droppedNotificationCount);
	EXPECT_EQ(EDebugConsoleModelStatus::Stopped, model.Stop().Status());
}

TEST(DebugConsoleModel, StopWaitsForCrossThreadCallbackAndDefersReentrantStopToItsDispatcher)
{
	{
		CDebugConsoleModel model;
		std::mutex gateMutex;
		std::condition_variable gateCondition;
		bool callbackEntered{};
		bool releaseCallback{};
		bool stopInvoked{};
		bool stopReturned{};
		bool secondStopInvoked{};
		bool secondStopReturned{};
		EDebugConsoleModelStatus appendStatus{ EDebugConsoleModelStatus::InvalidArgument };
		DebugConsoleModelResult stopResult;
		DebugConsoleModelResult secondStopResult;
		ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(1).Status());
		auto listener = model.Observe([&](const DebugConsoleNotification& notification) {
			if (notification.kind != EDebugConsoleNotificationKind::OutputAppended) return;
			std::unique_lock lock(gateMutex);
			callbackEntered = true;
			gateCondition.notify_all();
			gateCondition.wait(lock, [&] { return releaseCallback; });
		});
		ASSERT_TRUE(listener);
		std::thread appendThread([&] {
			appendStatus = model.AppendOutput(1, EDebugConsoleOutputCategory::Console, "block").Status();
		});
		{
			std::unique_lock lock(gateMutex);
			gateCondition.wait(lock, [&] { return callbackEntered; });
		}
		std::thread stopThread([&] {
			{
				std::lock_guard lock(gateMutex);
				stopInvoked = true;
			}
			gateCondition.notify_all();
			const auto result = model.Stop();
			{
				std::lock_guard lock(gateMutex);
				stopResult = result;
				stopReturned = true;
			}
			gateCondition.notify_all();
		});
		{
			std::unique_lock lock(gateMutex);
			gateCondition.wait(lock, [&] { return stopInvoked; });
			EXPECT_FALSE(gateCondition.wait_for(lock, std::chrono::milliseconds(50), [&] { return stopReturned; }));
		}
		EXPECT_TRUE(model.Snapshot().stopped);
		std::thread secondStopThread([&] {
			{
				std::lock_guard lock(gateMutex);
				secondStopInvoked = true;
			}
			gateCondition.notify_all();
			const auto result = model.Stop();
			{
				std::lock_guard lock(gateMutex);
				secondStopResult = result;
				secondStopReturned = true;
			}
			gateCondition.notify_all();
		});
		{
			std::unique_lock lock(gateMutex);
			gateCondition.wait(lock, [&] { return secondStopInvoked; });
			EXPECT_FALSE(gateCondition.wait_for(lock, std::chrono::milliseconds(50), [&] { return secondStopReturned; }));
		}
		{
			std::lock_guard lock(gateMutex);
			releaseCallback = true;
		}
		gateCondition.notify_all();
		appendThread.join();
		stopThread.join();
		secondStopThread.join();
		EXPECT_EQ(EDebugConsoleModelStatus::Accepted, appendStatus);
		EXPECT_EQ(EDebugConsoleModelStatus::Stopped, stopResult.Status());
		EXPECT_EQ(EDebugConsoleModelStatus::Stopped, secondStopResult.Status());
	}
	{
		CDebugConsoleModel model;
		EDebugConsoleModelStatus reentrantStopStatus{ EDebugConsoleModelStatus::InvalidArgument };
		ASSERT_EQ(EDebugConsoleModelStatus::SessionStarted, model.StartSession(1).Status());
		auto listener = model.Observe([&](const DebugConsoleNotification& notification) {
			if (notification.kind == EDebugConsoleNotificationKind::OutputAppended) reentrantStopStatus = model.Stop().Status();
		});
		ASSERT_TRUE(listener);
		ASSERT_EQ(EDebugConsoleModelStatus::Accepted, model.AppendOutput(1, EDebugConsoleOutputCategory::Console, "reentrant stop").Status());
		EXPECT_EQ(EDebugConsoleModelStatus::StopNotificationDrainDeferred, reentrantStopStatus);
		EXPECT_TRUE(model.Snapshot().stopped);
	}
}

} // namespace
