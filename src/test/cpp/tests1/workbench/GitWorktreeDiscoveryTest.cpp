/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "cxx/FileHandle.hpp"

#include "workbench/worktree/GitWorktreeDiscoverySource.h"
#include "workbench/worktree/GitWorktreePorcelainParser.h"

#include <gtest/gtest.h>

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workbench::worktree {
namespace {

using namespace std::chrono_literals;

constexpr std::string_view kHeadA = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
constexpr std::string_view kHeadB = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";

void AddField(std::string& output, std::string_view field)
{
	output.append(field);
	output.push_back('\0');
}

void EndRecord(std::string& output)
{
	output.push_back('\0');
}

void AddBranchRecord(std::string& output, std::string_view path,
	std::string_view head, std::string_view branch,
	std::initializer_list<std::string_view> extra = {})
{
	AddField(output, std::string("worktree ") + std::string(path));
	AddField(output, std::string("HEAD ") + std::string(head));
	AddField(output, std::string("branch refs/heads/") + std::string(branch));
	for (const auto field : extra) AddField(output, field);
	EndRecord(output);
}

void AddDetachedRecord(std::string& output, std::string_view path,
	std::string_view head, std::initializer_list<std::string_view> extra = {})
{
	AddField(output, std::string("worktree ") + std::string(path));
	AddField(output, std::string("HEAD ") + std::string(head));
	AddField(output, "detached");
	for (const auto field : extra) AddField(output, field);
	EndRecord(output);
}

void AddBareRecord(std::string& output, std::string_view path,
	std::initializer_list<std::string_view> extra = {})
{
	AddField(output, std::string("worktree ") + std::string(path));
	AddField(output, "bare");
	for (const auto field : extra) AddField(output, field);
	EndRecord(output);
}

GitWorktreeParseResult Parse(const std::string& output,
	const GitWorktreeParserLimits& limits = {})
{
	return ParseGitWorktreePorcelainZ(std::span<const std::uint8_t>(
		reinterpret_cast<const std::uint8_t*>(output.data()), output.size()), limits);
}

GitWorktreeCommandResult Success(std::string output)
{
	return { EGitWorktreeCommandStatus::Succeeded, 0, std::vector<std::uint8_t>(output.begin(), output.end()) };
}

GitWorktreeCommandResult Command(EGitWorktreeCommandStatus status,
	int exitCode = -1, std::string error = {})
{
	return { status, exitCode, {}, std::move(error) };
}

std::string OneMainRecord()
{
	std::string output;
	AddBranchRecord(output, "C:/repo", kHeadA, "main");
	return output;
}

class FakeJitter final : public IGitWorktreeRetryJitterSource {
public:
	explicit FakeJitter(std::vector<std::uint32_t> values = {}) : m_values(std::move(values)) {}

	std::uint32_t Next(std::uint32_t maximumInclusive) noexcept override
	{
		m_maximums.push_back(maximumInclusive);
		if (m_index >= m_values.size()) return 0;
		return (std::min)(m_values[m_index++], maximumInclusive);
	}

	[[nodiscard]] const std::vector<std::uint32_t>& Maximums() const noexcept { return m_maximums; }

private:
	std::vector<std::uint32_t> m_maximums;
	std::vector<std::uint32_t> m_values;
	std::size_t m_index = 0;
};

//! Tests wait on named transitions without taking ownership of the worker events.
class TestEvent final {
public:
	[[nodiscard]] DWORD Wait(DWORD timeout) const noexcept { return ::WaitForSingleObject(m_event.get(), timeout); }
	void Signal() const noexcept { (void)::SetEvent(m_event.get()); }

private:
	cxx::ResourceHolder<&::CloseHandle> m_event{ ::CreateEventW(nullptr, TRUE, FALSE, nullptr) };
};

class FakeRunner final : public IGitWorktreeListRunner {
public:
	struct Action final {
		const GitWorktreeCommandResult result;
		const bool waitForCancellation = false;
		const bool holdAfterCancellation = false;
		const bool throwException = false;
		const bool throwBadAlloc = false;
	};

	explicit FakeRunner(std::vector<Action> actions) : m_actions(std::move(actions)) {}

	[[nodiscard]] DWORD WaitForEntry() const noexcept { return m_entered.Wait(1000); }
	[[nodiscard]] DWORD WaitForCancellation() const noexcept { return m_cancellationObserved.Wait(1000); }
	[[nodiscard]] DWORD WaitForCompletion() const noexcept { return m_completed.Wait(1000); }
	void Release() const noexcept { m_release.Signal(); }
	void OnRun(std::function<void()> callback)
	{
		std::lock_guard lock(m_mutex);
		m_onRun.swap(callback);
	}
	[[nodiscard]] std::vector<GitWorktreeListRequest> Requests()
	{
		std::lock_guard lock(m_mutex);
		return m_requests;
	}

	GitWorktreeCommandResult RunListPorcelainZ(const GitWorktreeListRequest& request,
		HANDLE cancellation) override
	{
		const int active = ++activeCalls;
		int observed = maximumActive.load();
		while (active > observed && !maximumActive.compare_exchange_weak(observed, active)) {}
		const std::size_t index = calls.fetch_add(1);
		std::function<void()> callback;
		{
			std::lock_guard lock(m_mutex);
			m_requests.push_back(request);
			callback = m_onRun;
		}
		const Action missing{ Command(EGitWorktreeCommandStatus::InvalidRequest) };
		const auto& action = index < m_actions.size() ? m_actions[index] : missing;
		auto result = action.result;
		m_entered.Signal();
		if (callback) callback();
		if (action.throwException) {
			--activeCalls;
			throw std::runtime_error("injected runner failure");
		}
		if (action.waitForCancellation) {
			const DWORD wait = ::WaitForSingleObject(cancellation, 2000);
			if (wait == WAIT_OBJECT_0) {
				m_cancellationObserved.Signal();
				if (action.holdAfterCancellation) (void)m_release.Wait(2000);
			}
			result = wait == WAIT_OBJECT_0
				? Command(EGitWorktreeCommandStatus::Cancelled)
				: Command(EGitWorktreeCommandStatus::TimedOut);
		}
		if (action.throwBadAlloc) {
			--activeCalls;
			throw std::bad_alloc();
		}
		--activeCalls;
		++completions;
		m_completed.Signal();
		return result;
	}

	[[nodiscard]] std::size_t Calls() const noexcept { return calls.load(); }
	[[nodiscard]] std::size_t Completions() const noexcept { return completions.load(); }
	[[nodiscard]] int ActiveCalls() const noexcept { return activeCalls.load(); }
	[[nodiscard]] int MaximumActive() const noexcept { return maximumActive.load(); }

private:
	TestEvent m_entered;
	TestEvent m_cancellationObserved;
	TestEvent m_release;
	TestEvent m_completed;
	std::function<void()> m_onRun;
	std::atomic<std::size_t> calls{ 0 };
	std::atomic<std::size_t> completions{ 0 };
	std::atomic<int> activeCalls{ 0 };
	std::atomic<int> maximumActive{ 0 };
	std::vector<GitWorktreeListRequest> m_requests;
	std::mutex m_mutex;
	const std::vector<Action> m_actions;
};

class FakeDiscoveryRuntime final : public IGitWorktreeDiscoveryRuntime {
public:
	void BlockNextJoin() noexcept { blockNextJoin.store(true); }
	void FailStaging(EGitWorktreeDiscoveryStagingPoint point) noexcept { failStagingPoint.store(static_cast<int>(point) + 1); }
	void FailCreate(int call) noexcept { failCreateCall.store(call); }
	void FailStart() noexcept { failNextStart.store(true); }
	void RejectStart() noexcept { returnEmptyWorker.store(true); }
	[[nodiscard]] int CreateCalls() const noexcept { return createCalls.load(); }
	[[nodiscard]] int StartCalls() const noexcept { return startCalls.load(); }
	[[nodiscard]] int JoinCalls() const noexcept { return joinCalls.load(); }
	[[nodiscard]] DWORD WaitForJoin() const noexcept { return m_joinEntered.Wait(1000); }
	void ReleaseJoin() const noexcept { m_releaseJoin.Signal(); }

	bool FailStagingAt(EGitWorktreeDiscoveryStagingPoint point) noexcept override
	{
		const int expected = static_cast<int>(point) + 1;
		if (failStagingPoint.load() != expected) return false;
		failStagingPoint.store(0);
		return true;
	}

	HANDLE CreateManualResetEvent() noexcept override
	{
		const int call = ++createCalls;
		if (failCreateCall.load() == call) {
			failCreateCall.store(0);
			return nullptr;
		}
		return ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
	}

	std::unique_ptr<Worker> StartWorker(std::function<void()> worker) override
	{
		++startCalls;
		if (failNextStart.exchange(false)) throw std::runtime_error("injected worker start failure");
		if (returnEmptyWorker.exchange(false)) return {};
		return std::make_unique<Worker>(std::move(worker));
	}

	void JoinWorker(Worker& worker) noexcept override
	{
		++joinCalls;
		if (blockNextJoin.exchange(false)) {
			m_joinEntered.Signal();
			(void)m_releaseJoin.Wait(2000);
		}
		worker.Join();
	}

private:
	TestEvent m_joinEntered;
	TestEvent m_releaseJoin;
	std::atomic<int> createCalls{ 0 };
	std::atomic<int> startCalls{ 0 };
	std::atomic<int> joinCalls{ 0 };
	std::atomic<int> failCreateCall{ 0 };
	std::atomic<int> failStagingPoint{ 0 };
	std::atomic<bool> failNextStart{ false };
	std::atomic<bool> returnEmptyWorker{ false };
	std::atomic<bool> blockNextJoin{ false };
};

GitWorktreeDiscoveryLimits OneAttemptLimits()
{
	return { .retry = { .maximumAttempts = 1, .initialDelay = 0ms, .maximumDelay = 0ms, .maximumJitter = 0ms } };
}

TEST(GitWorktreePorcelainParser, ParsesMainAndLinkedWorktrees)
{
	std::string output;
	AddBranchRecord(output, "C:/repo", kHeadA, "main");
	AddBranchRecord(output, "C:/repo-linked", kHeadB, "feature/linked");
	const auto parsed = Parse(output);
	ASSERT_TRUE(parsed.Succeeded()) << parsed.Diagnostic();
	ASSERT_EQ(2U, parsed.Records().size());
	EXPECT_EQ(L"C:\\repo", parsed.Records()[0].Path());
	EXPECT_EQ("refs/heads/main", parsed.Records()[0].Branch());
	EXPECT_EQ(L"C:\\repo-linked", parsed.Records()[1].Path());
	EXPECT_EQ("refs/heads/feature/linked", parsed.Records()[1].Branch());
}

TEST(GitWorktreePorcelainParser, RejectsMalformedTruncatedUnknownAndDuplicateFields)
{
	std::string missingHead;
	AddField(missingHead, "worktree C:/repo");
	AddField(missingHead, "branch refs/heads/main");
	EndRecord(missingHead);
	EXPECT_EQ(EGitWorktreeParseStatus::MalformedRecord, Parse(missingHead).Status());

	std::string truncated = OneMainRecord();
	truncated.pop_back();
	const auto partial = Parse(truncated);
	EXPECT_EQ(EGitWorktreeParseStatus::MalformedRecord, partial.Status());
	EXPECT_EQ(truncated.size(), partial.ByteOffset());
	EXPECT_TRUE(partial.Records().empty());

	std::string unknown;
	AddBranchRecord(unknown, "C:/repo", kHeadA, "main", { "future-field value" });
	EXPECT_EQ(EGitWorktreeParseStatus::UnknownField, Parse(unknown).Status());

	std::string duplicate;
	AddField(duplicate, "worktree C:/repo");
	AddField(duplicate, std::string("HEAD ") + std::string(kHeadA));
	AddField(duplicate, std::string("HEAD ") + std::string(kHeadA));
	AddField(duplicate, "detached");
	EndRecord(duplicate);
	EXPECT_EQ(EGitWorktreeParseStatus::DuplicateField, Parse(duplicate).Status());
}

TEST(GitWorktreePorcelainParser, RejectsOversizedInputFieldRecordFieldCountAndRecordCount)
{
	const auto valid = OneMainRecord();
	EXPECT_EQ(EGitWorktreeParseStatus::InputLimitExceeded, Parse(valid, { .maximumInputBytes = valid.size() - 1 }).Status());

	EXPECT_EQ(EGitWorktreeParseStatus::FieldLimitExceeded, Parse(valid, { .maximumFieldBytes = 10 }).Status());

	EXPECT_EQ(EGitWorktreeParseStatus::RecordLimitExceeded, Parse(valid, { .maximumRecordBytes = valid.size() - 2 }).Status());

	EXPECT_EQ(EGitWorktreeParseStatus::FieldCountLimitExceeded, Parse(valid, { .maximumFieldsPerRecord = 2 }).Status());

	std::string two;
	AddBranchRecord(two, "C:/repo", kHeadA, "main");
	AddDetachedRecord(two, "C:/linked", kHeadB);
	EXPECT_EQ(EGitWorktreeParseStatus::RecordLimitExceeded, Parse(two, { .maximumRecords = 1 }).Status());
}

TEST(GitWorktreePorcelainParser, ParsesDetachedLockedAndPrunableStates)
{
	std::string output;
	AddDetachedRecord(output, "C:/detached", kHeadA, { "locked reason text", "prunable stale metadata" });
	const auto parsed = Parse(output);
	ASSERT_TRUE(parsed.Succeeded()) << parsed.Diagnostic();
	ASSERT_EQ(1U, parsed.Records().size());
	EXPECT_TRUE(parsed.Records()[0].Detached());
	EXPECT_FALSE(parsed.Records()[0].Branch().has_value());
	EXPECT_TRUE(parsed.Records()[0].Locked());
	ASSERT_TRUE(parsed.Records()[0].LockReason());
	EXPECT_EQ("reason text", *parsed.Records()[0].LockReason());
	EXPECT_TRUE(parsed.Records()[0].Prunable());
	ASSERT_TRUE(parsed.Records()[0].PruneReason());
	EXPECT_EQ("stale metadata", *parsed.Records()[0].PruneReason());
}

TEST(GitWorktreePorcelainParser, ParsesBareWorktreeWithoutCheckoutFields)
{
	std::string output;
	AddBareRecord(output, "C:/bare-repository", { "locked maintenance" });
	const auto parsed = Parse(output);
	ASSERT_TRUE(parsed.Succeeded()) << parsed.Diagnostic();
	ASSERT_EQ(1U, parsed.Records().size());
	EXPECT_TRUE(parsed.Records()[0].Bare());
	EXPECT_TRUE(parsed.Records()[0].Head().empty());
	EXPECT_FALSE(parsed.Records()[0].Branch().has_value());
	EXPECT_FALSE(parsed.Records()[0].Detached());
	EXPECT_TRUE(parsed.Records()[0].Locked());
	ASSERT_TRUE(parsed.Records()[0].LockReason());
	EXPECT_EQ("maintenance", *parsed.Records()[0].LockReason());
}

TEST(GitWorktreePorcelainParser, NormalizesSeparatorsDotSegmentsDriveCaseAndTrailingSeparator)
{
	std::string output;
	AddBranchRecord(output, "c:\\Root\\one\\..\\TWO\\.\\", kHeadA, "main");
	const auto parsed = Parse(output);
	ASSERT_TRUE(parsed.Succeeded()) << parsed.Diagnostic();
	ASSERT_EQ(1U, parsed.Records().size());
	EXPECT_EQ(L"C:\\Root\\TWO", parsed.Records()[0].Path());
	EXPECT_EQ(L"c:\\root\\two", parsed.Records()[0].Identity());
}

TEST(GitWorktreePorcelainParser, DeduplicatesCaseAliasedWindowsPathsInFirstSeenOrder)
{
	std::string output;
	AddBranchRecord(output, "C:/Repo/linked", kHeadA, "main");
	AddBranchRecord(output, "c:\\repo\\.\\LINKED\\", kHeadA, "main");
	const auto parsed = Parse(output);
	ASSERT_TRUE(parsed.Succeeded()) << parsed.Diagnostic();
	ASSERT_EQ(1U, parsed.Records().size());
	EXPECT_EQ(L"C:\\Repo\\linked", parsed.Records()[0].Path());
}

TEST(GitWorktreePorcelainParser, ConflictingCaseAliasFailsClosed)
{
	std::string output;
	AddBranchRecord(output, "C:/Repo/linked", kHeadA, "main");
	AddBranchRecord(output, "c:/repo/LINKED", kHeadB, "main");
	const auto conflict = Parse(output);
	EXPECT_EQ(EGitWorktreeParseStatus::AmbiguousIdentity, conflict.Status());
	EXPECT_TRUE(conflict.Records().empty());

	std::string flags;
	AddBranchRecord(flags, "C:/Repo/linked", kHeadA, "main");
	AddBranchRecord(flags, "c:/repo/LINKED", kHeadA, "main", { "locked" });
	const auto lockConflict = Parse(flags);
	EXPECT_EQ(EGitWorktreeParseStatus::AmbiguousIdentity, lockConflict.Status());
	EXPECT_TRUE(lockConflict.Records().empty());
}

TEST(GitWorktreePorcelainParser, RejectsInvalidUtf8DevicePathsAmbiguousComponentsAndHead)
{
	std::string invalidUtf8 = "worktree C:/repo/";
	invalidUtf8.push_back(static_cast<char>(0xff));
	invalidUtf8.push_back('\0');
	AddField(invalidUtf8, std::string("HEAD ") + std::string(kHeadA));
	AddField(invalidUtf8, "detached");
	EndRecord(invalidUtf8);
	EXPECT_EQ(EGitWorktreeParseStatus::InvalidUtf8, Parse(invalidUtf8).Status());

	std::string device;
	AddDetachedRecord(device, "\\\\?\\C:\\repo", kHeadA);
	EXPECT_EQ(EGitWorktreeParseStatus::InvalidPath, Parse(device).Status());

	std::string ambiguous;
	AddDetachedRecord(ambiguous, "C:/repo./linked", kHeadA);
	EXPECT_EQ(EGitWorktreeParseStatus::InvalidPath, Parse(ambiguous).Status());

	std::string badHead;
	AddDetachedRecord(badHead, "C:/repo", "1234");
	EXPECT_EQ(EGitWorktreeParseStatus::InvalidHead, Parse(badHead).Status());

	std::string emptyBranch;
	AddBranchRecord(emptyBranch, "C:/repo", kHeadA, "");
	EXPECT_EQ(EGitWorktreeParseStatus::MalformedRecord, Parse(emptyBranch).Status());

	std::string invalidBranch;
	AddBranchRecord(invalidBranch, "C:/repo", kHeadA, "topic..name");
	EXPECT_EQ(EGitWorktreeParseStatus::MalformedRecord, Parse(invalidBranch).Status());
}

TEST(GitWorktreePorcelainParser, NormalizesUncRootAndUnicodeIdentityAliases)
{
	const auto unc = NormalizeWindowsWorktreePath(L"\\\\Server\\Share\\folder\\..\\");
	ASSERT_TRUE(unc.has_value());
	EXPECT_EQ(L"\\\\Server\\Share", unc->first);
	EXPECT_EQ(L"\\\\server\\share", unc->second);

	const auto composed = NormalizeWindowsWorktreePath(L"C:\\caf\u00e9");
	const auto decomposed = NormalizeWindowsWorktreePath(L"c:/cafe\u0301/.");
	ASSERT_TRUE(composed.has_value());
	ASSERT_TRUE(decomposed.has_value());
	EXPECT_EQ(composed->second, decomposed->second);
}

TEST(GitWorktreeDiscoverySource, SuccessfulRefreshPropagatesTypedRecordsAndRequestBounds)
{
	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{ { Success(OneMainRecord()) } });
	auto jitter = std::make_shared<FakeJitter>();
	GitWorktreeDiscoverySource source(runner, jitter, OneAttemptLimits());
	const auto refresh = source.Refresh(L"C:\\repo");
	EXPECT_EQ(EGitWorktreeRefreshAdmission::Started, refresh.Admission());
	const auto result = refresh.Completion().get();
	ASSERT_TRUE(result.Succeeded()) << result.Diagnostic();
	ASSERT_EQ(1U, result.Records().size());
	EXPECT_EQ(1U, result.Attempts());
	EXPECT_EQ(EGitWorktreeCancelStatus::NoInFlight, source.CancelCurrent());
	const auto requests = runner->Requests();
	ASSERT_EQ(1U, requests.size());
	EXPECT_EQ(L"C:\\repo", requests[0].repositoryPath);
	EXPECT_EQ(OneAttemptLimits().maximumOutputBytes, requests[0].maximumOutputBytes);
	EXPECT_EQ(EGitWorktreeStopStatus::Stopped, source.Stop());
}

TEST(GitWorktreeDiscoverySource, NonzeroExitAndBoundedStderrAreObservable)
{
	const GitWorktreeDiscoveryLimits limits{ .maximumDiagnosticBytes = 8, .retry = OneAttemptLimits().retry };
	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{ {
		Command(EGitWorktreeCommandStatus::Failed, 128, "fatal: repository unavailable") } });
	GitWorktreeDiscoverySource source(runner, std::make_shared<FakeJitter>(), limits);
	const auto result = source.Refresh(L"C:\\repo").Completion().get();
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::CommandFailed, result.Outcome());
	EXPECT_EQ(128, result.ExitCode());
	EXPECT_EQ("fatal: r", result.Diagnostic());
	EXPECT_EQ(1U, result.Attempts());
}

TEST(GitWorktreeDiscoverySource, TimeoutIsAnExplicitTerminalOutcome)
{
	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{ {
		Command(EGitWorktreeCommandStatus::TimedOut) } });
	GitWorktreeDiscoverySource source(runner, std::make_shared<FakeJitter>(), OneAttemptLimits());
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::TimedOut,
		source.Refresh(L"C:\\repo").Completion().get().Outcome());
}

TEST(GitWorktreeDiscoverySource, OversizedRunnerOutputFailsBeforeParsing)
{
	const GitWorktreeDiscoveryLimits limits{
		.maximumOutputBytes = 32, .parser = { .maximumInputBytes = 32, .maximumRecordBytes = 32, .maximumFieldBytes = 32 },
		.retry = OneAttemptLimits().retry,
	};
	auto oversized = Success(std::string(33, 'x'));
	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{ { std::move(oversized) } });
	GitWorktreeDiscoverySource source(runner, std::make_shared<FakeJitter>(), limits);
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::OutputLimitExceeded,
		source.Refresh(L"C:\\repo").Completion().get().Outcome());
}

TEST(GitWorktreeDiscoverySource, MalformedCommandOutputMapsToTypedParseFailureWithoutRetry)
{
	std::string malformed = OneMainRecord();
	malformed.pop_back();
	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{ { Success(malformed) } });
	GitWorktreeDiscoverySource source(runner, std::make_shared<FakeJitter>(), {});
	const auto result = source.Refresh(L"C:\\repo").Completion().get();
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::ParseFailed, result.Outcome());
	EXPECT_EQ(EGitWorktreeParseStatus::MalformedRecord, result.ParseStatus());
	EXPECT_EQ(1U, runner->Calls());
}

TEST(GitWorktreeDiscoverySource, CancellationCompletesOnceAndReleasesTheRunner)
{
	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{ {
		Command(EGitWorktreeCommandStatus::Succeeded), true } });
	GitWorktreeDiscoverySource source(runner, std::make_shared<FakeJitter>(), OneAttemptLimits());
	const auto refresh = source.Refresh(L"C:\\repo");
	ASSERT_EQ(WAIT_OBJECT_0, runner->WaitForEntry());
	EXPECT_EQ(EGitWorktreeCancelStatus::CancellationRequested, source.CancelCurrent());
	const auto result = refresh.Completion().get();
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::Cancelled, result.Outcome());
	EXPECT_EQ(1U, runner->Calls());
	EXPECT_EQ(1U, runner->Completions());
	EXPECT_EQ(0, runner->ActiveCalls());
	EXPECT_EQ(EGitWorktreeCancelStatus::NoInFlight, source.CancelCurrent());
}

TEST(GitWorktreeDiscoverySource, CancellationFinalizationSurvivesInjectedAllocationFailure)
{
	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{ {
		Success(OneMainRecord()), false, false, false, true } });
	GitWorktreeDiscoverySource source(runner, std::make_shared<FakeJitter>(), OneAttemptLimits());
	EGitWorktreeCancelStatus callbackStatus = EGitWorktreeCancelStatus::NoInFlight;
	runner->OnRun([&] { callbackStatus = source.CancelCurrent(); });

	const auto refresh = source.Refresh(L"C:\\repo");
	auto sharedCompletion = refresh.Completion();
	const auto& result = refresh.Completion().get();
	EXPECT_EQ(EGitWorktreeCancelStatus::CancellationRequested, callbackStatus);
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::Cancelled, result.Outcome());
	EXPECT_EQ(refresh.OperationId(), result.OperationId());
	EXPECT_EQ(1U, result.Attempts());
	EXPECT_TRUE(result.Records().empty());
	EXPECT_FALSE(result.ParseStatus().has_value());
	EXPECT_TRUE(result.Diagnostic().empty());
	EXPECT_EQ(-1, result.ExitCode());
	ASSERT_EQ(std::future_status::ready, sharedCompletion.wait_for(0ms));
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::Cancelled, sharedCompletion.get().Outcome());
	EXPECT_EQ(0, runner->ActiveCalls());
	EXPECT_EQ(EGitWorktreeCancelStatus::NoInFlight, source.CancelCurrent());
	EXPECT_EQ(EGitWorktreeStopStatus::Stopped, source.Stop());
	EXPECT_EQ(EGitWorktreeStopStatus::AlreadyStopped, source.Stop());
}

TEST(GitWorktreeDiscoverySource, StopDuringInFlightPublishesStoppedAndJoinsBeforeReturning)
{
	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{ {
		Command(EGitWorktreeCommandStatus::Succeeded), true } });
	GitWorktreeDiscoverySource source(runner, std::make_shared<FakeJitter>(), OneAttemptLimits());
	const auto refresh = source.Refresh(L"C:\\repo");
	ASSERT_EQ(WAIT_OBJECT_0, runner->WaitForEntry());
	EXPECT_EQ(EGitWorktreeStopStatus::Stopped, source.Stop());
	EXPECT_EQ(0, runner->ActiveCalls());
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::Stopped, refresh.Completion().get().Outcome());
	const auto rejected = source.Refresh(L"C:\\repo");
	EXPECT_EQ(EGitWorktreeRefreshAdmission::RejectedStopped, rejected.Admission());
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::Stopped, rejected.Completion().get().Outcome());
	EXPECT_EQ(EGitWorktreeStopStatus::AlreadyStopped, source.Stop());
}

TEST(GitWorktreeDiscoverySource, ConcurrentStopCallersWaitForJoinAndTerminalCompletion)
{
	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{ {
		Command(EGitWorktreeCommandStatus::Succeeded), true, true } });
	GitWorktreeDiscoverySource source(runner, std::make_shared<FakeJitter>(), OneAttemptLimits());
	const auto refresh = source.Refresh(L"C:\\repo");
	ASSERT_EQ(WAIT_OBJECT_0, runner->WaitForEntry());

	std::atomic<bool> firstReturned{ false };
	std::atomic<bool> firstObservedTerminal{ false };
	EGitWorktreeStopStatus firstStatus{};
	std::thread firstStop([&] {
		firstStatus = source.Stop();
		firstObservedTerminal.store(refresh.Completion().wait_for(0ms) == std::future_status::ready);
		firstReturned.store(true);
	});
	EXPECT_EQ(WAIT_OBJECT_0, runner->WaitForCancellation());

	std::atomic<bool> releaseReached{ false };
	std::atomic<bool> firstReturnedBeforeRelease{ false };
	std::thread releaser([&] {
		::Sleep(50);
		firstReturnedBeforeRelease.store(firstReturned.load());
		releaseReached.store(true);
		runner->Release();
	});
	const auto secondStatus = source.Stop();
	const bool secondObservedTerminal = refresh.Completion().wait_for(0ms) == std::future_status::ready;
	releaser.join();
	firstStop.join();

	EXPECT_TRUE(releaseReached.load());
	EXPECT_FALSE(firstReturnedBeforeRelease.load());
	EXPECT_TRUE(firstObservedTerminal.load());
	EXPECT_TRUE(secondObservedTerminal);
	EXPECT_EQ(EGitWorktreeStopStatus::Stopped, firstStatus);
	EXPECT_EQ(EGitWorktreeStopStatus::AlreadyStopped, secondStatus);
	ASSERT_EQ(std::future_status::ready, refresh.Completion().wait_for(0ms));
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::Stopped, refresh.Completion().get().Outcome());
	EXPECT_EQ(0, runner->ActiveCalls());
}

TEST(GitWorktreeDiscoverySource, StopFromRunnerCallbackAvoidsSelfJoin)
{
	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{ {
		Success(OneMainRecord()), false, false, false, true } });
	GitWorktreeDiscoverySource source(runner, std::make_shared<FakeJitter>(), OneAttemptLimits());
	EGitWorktreeStopStatus callbackStatus{};
	runner->OnRun([&] { callbackStatus = source.Stop(); });

	const auto refresh = source.Refresh(L"C:\\repo");
	const auto& result = refresh.Completion().get();
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::Stopped, result.Outcome());
	EXPECT_EQ(1U, result.Attempts());
	EXPECT_TRUE(result.Diagnostic().empty());
	EXPECT_EQ(EGitWorktreeStopStatus::StopRequestedFromWorker, callbackStatus);
	// Worker-origin Stop only requests cancellation.  The first external
	// caller owns the terminal cleanup and therefore reports Stopped.
	EXPECT_EQ(EGitWorktreeStopStatus::Stopped, source.Stop());
	EXPECT_EQ(EGitWorktreeStopStatus::AlreadyStopped, source.Stop());
}

TEST(GitWorktreeDiscoverySource, RefreshReapAndStopShareOneQuiescenceBarrier)
{
	auto runner = std::make_shared<FakeRunner>(
		std::vector<FakeRunner::Action>{ { Success(OneMainRecord()) } });
	auto runtime = std::make_shared<FakeDiscoveryRuntime>();
	auto source = std::make_unique<GitWorktreeDiscoverySource>(
		runner, std::make_shared<FakeJitter>(), OneAttemptLimits(), runtime);
	const auto first = source->Refresh(L"C:\\repo");
	ASSERT_EQ(EGitWorktreeDiscoveryOutcome::Succeeded, first.Completion().get().Outcome());
	ASSERT_EQ(EGitWorktreeCancelStatus::NoInFlight, source->CancelCurrent());

	runtime->BlockNextJoin();
	std::optional<GitWorktreeRefresh> refreshDuringReap;
	std::thread reaper([&] { refreshDuringReap = source->Refresh(L"C:\\repo"); });
	EXPECT_EQ(WAIT_OBJECT_0, runtime->WaitForJoin());

	std::atomic<bool> stopReturned{ false };
	EGitWorktreeStopStatus stopStatus{};
	std::thread stopper([&] {
		stopStatus = source->Stop();
		stopReturned.store(true);
	});
	bool stopRequestObserved = false;
	for (int attempt = 0; attempt < 1000; ++attempt) {
		if (source->IsStopped()) {
			stopRequestObserved = true;
			break;
		}
		::Sleep(1);
	}
	const bool stopReturnedBeforeRelease = stopReturned.load();
	runtime->ReleaseJoin();
	stopper.join();
	reaper.join();
	source.reset();

	EXPECT_TRUE(stopRequestObserved);
	EXPECT_FALSE(stopReturnedBeforeRelease);
	EXPECT_EQ(EGitWorktreeStopStatus::Stopped, stopStatus);
	ASSERT_TRUE(refreshDuringReap.has_value());
	EXPECT_EQ(EGitWorktreeRefreshAdmission::RejectedStopped, refreshDuringReap->Admission());
	ASSERT_EQ(std::future_status::ready, refreshDuringReap->Completion().wait_for(0ms));
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::Stopped, refreshDuringReap->Completion().get().Outcome());
	EXPECT_EQ(1U, runner->Calls());
	EXPECT_EQ(0, runner->ActiveCalls());
	EXPECT_EQ(1, runtime->JoinCalls());
}

TEST(GitWorktreeDiscoverySource, ConcurrentRefreshesDeduplicateOneInFlightOperation)
{
	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{ {
		Command(EGitWorktreeCommandStatus::Succeeded), true } });
	GitWorktreeDiscoverySource source(runner, std::make_shared<FakeJitter>(), OneAttemptLimits());
	HANDLE start = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
	ASSERT_NE(nullptr, start);
	std::vector<GitWorktreeRefresh> refreshes(16);
	std::vector<std::thread> callers;
	for (std::size_t index = 0; index < refreshes.size(); ++index) {
		callers.emplace_back([&, index] {
			(void)::WaitForSingleObject(start, 1000);
			refreshes[index] = source.Refresh(index % 2 == 0 ? L"c:/REPO/." : L"C:\\repo\\");
		});
	}
	(void)::SetEvent(start);
	EXPECT_EQ(WAIT_OBJECT_0, runner->WaitForEntry());
	for (auto& caller : callers) caller.join();
	::CloseHandle(start);

	const auto started = std::find_if(refreshes.begin(), refreshes.end(), [](const auto& refresh) {
		return refresh.Admission() == EGitWorktreeRefreshAdmission::Started;
	});
	ASSERT_NE(refreshes.end(), started);
	EXPECT_EQ(1U, std::count_if(refreshes.begin(), refreshes.end(), [](const auto& refresh) {
		return refresh.Admission() == EGitWorktreeRefreshAdmission::Started;
	}));
	EXPECT_EQ(15U, std::count_if(refreshes.begin(), refreshes.end(), [](const auto& refresh) {
		return refresh.Admission() == EGitWorktreeRefreshAdmission::JoinedInFlight;
	}));
	for (const auto& refresh : refreshes) EXPECT_EQ(started->OperationId(), refresh.OperationId());
	EXPECT_EQ(EGitWorktreeCancelStatus::CancellationRequested, source.CancelCurrent());
	for (const auto& refresh : refreshes) {
		EXPECT_EQ(EGitWorktreeDiscoveryOutcome::Cancelled, refresh.Completion().get().Outcome());
	}
	EXPECT_EQ(1U, runner->Calls());
	EXPECT_EQ(1, runner->MaximumActive());
}

TEST(GitWorktreeDiscoverySource, DifferentConcurrentRepositoryIsRejectedWithoutSharingCompletion)
{
	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{ {
		Command(EGitWorktreeCommandStatus::Succeeded), true } });
	GitWorktreeDiscoverySource source(runner, std::make_shared<FakeJitter>(), OneAttemptLimits());
	const auto first = source.Refresh(L"C:\\repo");
	ASSERT_EQ(WAIT_OBJECT_0, runner->WaitForEntry());

	const auto different = source.Refresh(L"D:\\other");
	EXPECT_EQ(EGitWorktreeRefreshAdmission::RejectedDifferentRequest, different.Admission());
	EXPECT_EQ(0U, different.OperationId());
	ASSERT_EQ(std::future_status::ready, different.Completion().wait_for(0ms));
	const auto differentResult = different.Completion().get();
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::BusyDifferentRequest, differentResult.Outcome());
	EXPECT_TRUE(differentResult.Records().empty());
	EXPECT_EQ(1U, runner->Calls());

	EXPECT_EQ(EGitWorktreeCancelStatus::CancellationRequested, source.CancelCurrent());
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::Cancelled, first.Completion().get().Outcome());
	EXPECT_EQ(1U, runner->Completions());
	EXPECT_EQ(1, runner->MaximumActive());
}

TEST(GitWorktreeDiscoverySource, RetriesUseBoundedExponentialBackoffAndInjectedJitter)
{
	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{
		{ Command(EGitWorktreeCommandStatus::Failed, 1, "first") },
		{ Command(EGitWorktreeCommandStatus::TimedOut) },
		{ Success(OneMainRecord()) },
	});
	auto jitter = std::make_shared<FakeJitter>(std::vector<std::uint32_t>{ 3, 7 });
	const GitWorktreeDiscoveryLimits limits{
		.retry = { .maximumAttempts = 3, .initialDelay = 10ms, .maximumDelay = 50ms, .maximumJitter = 10ms },
	};
	GitWorktreeDiscoverySource source(runner, jitter, limits);
	const auto result = source.Refresh(L"C:\\repo").Completion().get();
	ASSERT_TRUE(result.Succeeded()) << result.Diagnostic();
	EXPECT_EQ(3U, result.Attempts());
	ASSERT_EQ(2U, result.RetryDelays().size());
	EXPECT_EQ(13ms, result.RetryDelays()[0]);
	EXPECT_EQ(27ms, result.RetryDelays()[1]);
	EXPECT_EQ(3U, runner->Calls());
	EXPECT_EQ((std::vector<std::uint32_t>{ 10, 10 }), jitter->Maximums());
}

TEST(GitWorktreeDiscoverySource, CancellationInterruptsRetryBackoff)
{
	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{
		{ Command(EGitWorktreeCommandStatus::Failed, 1, "retry") },
		{ Success(OneMainRecord()) },
	});
	const GitWorktreeDiscoveryLimits limits{
		.retry = { .maximumAttempts = 2, .initialDelay = 5000ms, .maximumDelay = 5000ms, .maximumJitter = 0ms },
	};
	GitWorktreeDiscoverySource source(runner, std::make_shared<FakeJitter>(), limits);
	const auto refresh = source.Refresh(L"C:\\repo");
	ASSERT_EQ(WAIT_OBJECT_0, runner->WaitForCompletion());
	EXPECT_EQ(EGitWorktreeCancelStatus::CancellationRequested, source.CancelCurrent());
	const auto result = refresh.Completion().get();
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::Cancelled, result.Outcome());
	EXPECT_EQ(1U, result.Attempts());
	EXPECT_EQ(1U, runner->Calls());
}

TEST(GitWorktreeDiscoverySource, RunnerExceptionPreservesAttemptObservability)
{
	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{ {
		Command(EGitWorktreeCommandStatus::Succeeded), false, false, true } });
	GitWorktreeDiscoverySource source(runner, std::make_shared<FakeJitter>(), OneAttemptLimits());
	const auto result = source.Refresh(L"C:\\repo").Completion().get();
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::InternalFailure, result.Outcome());
	EXPECT_EQ(1U, result.Attempts());
	EXPECT_EQ(0, runner->ActiveCalls());
}

TEST(GitWorktreeDiscoverySource, RetryDelaySaturatesAtMaximumWithoutOverflow)
{
	FakeJitter jitter({ 20 });
	const GitWorktreeRetryPolicy policy{ .initialDelay = 40ms, .maximumDelay = 50ms, .maximumJitter = 20ms };
	EXPECT_EQ(50ms, ComputeGitWorktreeRetryDelay(31, policy, jitter));
	EXPECT_TRUE(jitter.Maximums().empty());
}

TEST(GitWorktreeDiscoverySource, InvalidConstructionAndEmptyPathCompleteSynchronously)
{
	GitWorktreeDiscoverySource missingRunner(nullptr, std::make_shared<FakeJitter>(), {});
	const auto rejected = missingRunner.Refresh(L"C:\\repo");
	EXPECT_EQ(EGitWorktreeRefreshAdmission::RejectedInvalidRequest, rejected.Admission());
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::InvalidRequest, rejected.Completion().get().Outcome());

	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{});
	GitWorktreeDiscoverySource emptyPath(runner, std::make_shared<FakeJitter>(), {});
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::InvalidRequest,
		emptyPath.Refresh(L"").Completion().get().Outcome());
	EXPECT_EQ(0U, runner->Calls());
}

TEST(GitWorktreeDiscoverySource, StagingFailuresRemainTypedIdleAndDoNotConsumeOperationId)
{
	for (const auto point : { EGitWorktreeDiscoveryStagingPoint::RepositoryState,
		EGitWorktreeDiscoveryStagingPoint::CompletionPromise,
		EGitWorktreeDiscoveryStagingPoint::CompletionFuture }) {
		auto runner = std::make_shared<FakeRunner>(
			std::vector<FakeRunner::Action>{ { Success(OneMainRecord()) } });
		auto runtime = std::make_shared<FakeDiscoveryRuntime>();
		runtime->FailStaging(point);
		GitWorktreeDiscoverySource source(
			runner, std::make_shared<FakeJitter>(), OneAttemptLimits(), runtime);

		const auto failed = source.Refresh(L"C:\\repo");
		EXPECT_EQ(EGitWorktreeRefreshAdmission::RejectedInternalFailure, failed.Admission());
		EXPECT_EQ(0U, failed.OperationId());
		EXPECT_EQ(EGitWorktreeDiscoveryOutcome::InternalFailure, failed.Completion().get().Outcome());
		EXPECT_EQ(EGitWorktreeCancelStatus::NoInFlight, source.CancelCurrent());
		EXPECT_EQ(0U, runner->Calls());
		EXPECT_EQ(0, runtime->CreateCalls());

		const auto recovered = source.Refresh(L"C:\\repo");
		EXPECT_EQ(EGitWorktreeRefreshAdmission::Started, recovered.Admission());
		EXPECT_EQ(1U, recovered.OperationId());
		EXPECT_EQ(EGitWorktreeDiscoveryOutcome::Succeeded, recovered.Completion().get().Outcome());
	}
}

TEST(GitWorktreeDiscoverySource, ResourceStagingFailuresRollBackBeforePublication)
{
	{
		auto runner = std::make_shared<FakeRunner>(
			std::vector<FakeRunner::Action>{ { Success(OneMainRecord()) } });
		auto runtime = std::make_shared<FakeDiscoveryRuntime>();
		runtime->FailCreate(1);
		GitWorktreeDiscoverySource source(
			runner, std::make_shared<FakeJitter>(), OneAttemptLimits(), runtime);

		const auto failed = source.Refresh(L"C:\\repo");
		EXPECT_EQ(EGitWorktreeRefreshAdmission::RejectedInternalFailure, failed.Admission());
		EXPECT_EQ(0U, failed.OperationId());
		EXPECT_EQ(EGitWorktreeDiscoveryOutcome::InternalFailure, failed.Completion().get().Outcome());
		EXPECT_EQ(EGitWorktreeCancelStatus::NoInFlight, source.CancelCurrent());
		EXPECT_EQ(0U, runner->Calls());
		EXPECT_EQ(1, runtime->CreateCalls());
		EXPECT_EQ(0, runtime->StartCalls());

		const auto recovered = source.Refresh(L"C:\\repo");
		EXPECT_EQ(EGitWorktreeRefreshAdmission::Started, recovered.Admission());
		EXPECT_EQ(1U, recovered.OperationId());
		EXPECT_EQ(EGitWorktreeDiscoveryOutcome::Succeeded, recovered.Completion().get().Outcome());
	}

	{
		auto runner = std::make_shared<FakeRunner>(
			std::vector<FakeRunner::Action>{ { Success(OneMainRecord()) } });
		auto runtime = std::make_shared<FakeDiscoveryRuntime>();
		runtime->FailStart();
		GitWorktreeDiscoverySource source(
			runner, std::make_shared<FakeJitter>(), OneAttemptLimits(), runtime);

		const auto failed = source.Refresh(L"C:\\repo");
		EXPECT_EQ(EGitWorktreeRefreshAdmission::RejectedInternalFailure, failed.Admission());
		EXPECT_EQ(0U, failed.OperationId());
		EXPECT_EQ(EGitWorktreeDiscoveryOutcome::InternalFailure, failed.Completion().get().Outcome());
		EXPECT_EQ(0U, runner->Calls());

		runtime->RejectStart();
		const auto empty = source.Refresh(L"C:\\repo");
		EXPECT_EQ(EGitWorktreeRefreshAdmission::RejectedInternalFailure, empty.Admission());
		EXPECT_EQ(0U, empty.OperationId());
		EXPECT_EQ(EGitWorktreeDiscoveryOutcome::InternalFailure, empty.Completion().get().Outcome());
		EXPECT_EQ(EGitWorktreeCancelStatus::NoInFlight, source.CancelCurrent());
		EXPECT_EQ(0U, runner->Calls());

		const auto recovered = source.Refresh(L"C:\\repo");
		EXPECT_EQ(EGitWorktreeRefreshAdmission::Started, recovered.Admission());
		EXPECT_EQ(1U, recovered.OperationId());
		EXPECT_EQ(EGitWorktreeDiscoveryOutcome::Succeeded, recovered.Completion().get().Outcome());
	}
}

TEST(GitWorktreeDiscoverySource, StartupUsesOnlyCancellationEventAndNoSetEventGate)
{
	auto runner = std::make_shared<FakeRunner>(
		std::vector<FakeRunner::Action>{ { Success(OneMainRecord()) } });
	auto runtime = std::make_shared<FakeDiscoveryRuntime>();
	// A second event creation would fail.  Startup must not need a start gate;
	// the worker's first m_mutex lock is the publication barrier.
	runtime->FailCreate(2);
	GitWorktreeDiscoverySource source(
		runner, std::make_shared<FakeJitter>(), OneAttemptLimits(), runtime);

	const auto refresh = source.Refresh(L"C:\\repo");
	EXPECT_EQ(EGitWorktreeRefreshAdmission::Started, refresh.Admission());
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::Succeeded, refresh.Completion().get().Outcome());
	EXPECT_EQ(1, runtime->CreateCalls());
}

TEST(GitWorktreeDiscoverySource, OverlongRepositoryPathFailsBeforeRunnerAdmission)
{
	std::wstring boundary(kGitWorktreeMaximumRepositoryPathCharacters, L'a');
	boundary[0] = L'C';
	boundary[1] = L':';
	boundary[2] = L'\\';
	EXPECT_TRUE(IsValidGitWorktreeListRequest({ boundary }));
	const GitWorktreeListRequest request{ boundary + L"a" };
	EXPECT_FALSE(IsValidGitWorktreeListRequest(request));
	GitWorktreeListRunner productionRunner;
	EXPECT_EQ(EGitWorktreeCommandStatus::InvalidRequest,
		productionRunner.RunListPorcelainZ(request, nullptr).Status());

	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{});
	GitWorktreeDiscoverySource source(runner, std::make_shared<FakeJitter>(), OneAttemptLimits());
	const auto rejected = source.Refresh(request.repositoryPath);
	EXPECT_EQ(EGitWorktreeRefreshAdmission::RejectedInvalidRequest, rejected.Admission());
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::InvalidRequest, rejected.Completion().get().Outcome());
	EXPECT_EQ(0U, runner->Calls());
}

TEST(GitWorktreeDiscoverySource, DestructorCancelsAndJoinsActiveDiscovery)
{
	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{ {
		Command(EGitWorktreeCommandStatus::Succeeded), true } });
	auto source = std::make_unique<GitWorktreeDiscoverySource>(
		runner, std::make_shared<FakeJitter>(), OneAttemptLimits());
	const auto refresh = source->Refresh(L"C:\\repo");
	ASSERT_EQ(WAIT_OBJECT_0, runner->WaitForEntry());
	source.reset();
	ASSERT_EQ(std::future_status::ready, refresh.Completion().wait_for(0ms));
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::Stopped, refresh.Completion().get().Outcome());
	EXPECT_EQ(0, runner->ActiveCalls());
	EXPECT_EQ(1U, runner->Completions());
}

TEST(GitWorktreeDiscoverySource, DestructorFinalizesAfterInjectedAllocationFailure)
{
	auto runner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{ {
		Command(EGitWorktreeCommandStatus::Succeeded), true, false, false, true } });
	auto source = std::make_unique<GitWorktreeDiscoverySource>(
		runner, std::make_shared<FakeJitter>(), OneAttemptLimits());
	const auto refresh = source->Refresh(L"C:\\repo");
	ASSERT_EQ(WAIT_OBJECT_0, runner->WaitForEntry());
	source.reset();

	ASSERT_EQ(std::future_status::ready, refresh.Completion().wait_for(0ms));
	const auto& result = refresh.Completion().get();
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::Stopped, result.Outcome());
	EXPECT_EQ(1U, result.Attempts());
	EXPECT_TRUE(result.Diagnostic().empty());
	EXPECT_EQ(0, runner->ActiveCalls());
	EXPECT_EQ(0U, runner->Completions());
}

TEST(GitWorktreeDiscoverySource, ProductionLimitCeilingsAcceptBoundaryAndRejectEachOverflow)
{
	enum class Overflow {
		None, Timeout, Output, Diagnostic, Input, Record, Field, Fields, Records, Attempts, InitialDelay, Delay, Jitter,
	};
	const auto boundary = [](Overflow overflow) -> GitWorktreeDiscoveryLimits {
		return {
			.commandTimeoutMilliseconds = kGitWorktreeMaximumCommandTimeoutMilliseconds + (overflow == Overflow::Timeout ? 1u : 0u),
			.maximumOutputBytes = kGitWorktreeMaximumOutputBytes + (overflow == Overflow::Output),
			.maximumDiagnosticBytes = kGitWorktreeMaximumDiagnosticBytes + (overflow == Overflow::Diagnostic),
			.parser = {
				.maximumInputBytes = kGitWorktreeMaximumOutputBytes + (overflow == Overflow::Input),
				.maximumRecordBytes = kGitWorktreeMaximumParserRecordBytes + (overflow == Overflow::Record),
				.maximumFieldBytes = kGitWorktreeMaximumParserFieldBytes + (overflow == Overflow::Field),
				.maximumFieldsPerRecord = kGitWorktreeMaximumParserFieldsPerRecord + (overflow == Overflow::Fields),
				.maximumRecords = kGitWorktreeMaximumParserRecords + (overflow == Overflow::Records),
			},
			.retry = {
				.maximumAttempts = kGitWorktreeMaximumRetryAttempts + (overflow == Overflow::Attempts ? 1u : 0u),
				.initialDelay = kGitWorktreeMaximumRetryDelay + (overflow == Overflow::InitialDelay ? 1ms : 0ms),
				.maximumDelay = kGitWorktreeMaximumRetryDelay + (overflow == Overflow::Delay ? 1ms : 0ms),
				.maximumJitter = kGitWorktreeMaximumRetryDelay + (overflow == Overflow::Jitter ? 1ms : 0ms),
			},
		};
	};
	const auto ceiling = boundary(Overflow::None);
	ASSERT_TRUE(IsValidGitWorktreeDiscoveryLimits(ceiling));
	auto exactRunner = std::make_shared<FakeRunner>(
		std::vector<FakeRunner::Action>{ { Success(OneMainRecord()) } });
	GitWorktreeDiscoverySource exactSource(exactRunner, std::make_shared<FakeJitter>(), ceiling);
	const auto exactRefresh = exactSource.Refresh(L"C:\\repo");
	EXPECT_EQ(EGitWorktreeRefreshAdmission::Started, exactRefresh.Admission());
	EXPECT_EQ(EGitWorktreeDiscoveryOutcome::Succeeded, exactRefresh.Completion().get().Outcome());

	auto rejectedRunner = std::make_shared<FakeRunner>(std::vector<FakeRunner::Action>{});
	for (const auto overflow : { Overflow::Timeout, Overflow::Output, Overflow::Diagnostic,
		Overflow::Input, Overflow::Record, Overflow::Field, Overflow::Fields, Overflow::Records,
		Overflow::Attempts, Overflow::InitialDelay, Overflow::Delay, Overflow::Jitter }) {
		SCOPED_TRACE(static_cast<int>(overflow));
		const auto invalid = boundary(overflow);
		EXPECT_FALSE(IsValidGitWorktreeDiscoveryLimits(invalid));
		GitWorktreeDiscoverySource source(rejectedRunner, std::make_shared<FakeJitter>(), invalid);
		const auto refresh = source.Refresh(L"C:\\repo");
		EXPECT_EQ(EGitWorktreeRefreshAdmission::RejectedInvalidRequest, refresh.Admission());
		EXPECT_EQ(EGitWorktreeDiscoveryOutcome::InvalidRequest, refresh.Completion().get().Outcome());
	}
	EXPECT_EQ(0U, rejectedRunner->Calls());

	const GitWorktreeListRequest request{ L"C:\\repo", kGitWorktreeMaximumCommandTimeoutMilliseconds,
		kGitWorktreeMaximumOutputBytes };
	EXPECT_TRUE(IsValidGitWorktreeListRequest(request));
	EXPECT_FALSE(IsValidGitWorktreeListRequest({ request.repositoryPath,
		request.timeoutMilliseconds + 1, request.maximumOutputBytes }));
	EXPECT_FALSE(IsValidGitWorktreeListRequest({ request.repositoryPath,
		request.timeoutMilliseconds, request.maximumOutputBytes + 1 }));
}

TEST(GitWorktreeListRunner, RejectsOverCeilingRequestBeforeGitExecution)
{
	GitWorktreeListRunner runner;
	const GitWorktreeListRequest tooSlow{ L"C:\\repo", kGitWorktreeMaximumCommandTimeoutMilliseconds + 1,
		kGitWorktreeMaximumOutputBytes };
	EXPECT_EQ(EGitWorktreeCommandStatus::InvalidRequest, runner.RunListPorcelainZ(tooSlow, nullptr).Status());
	const GitWorktreeListRequest tooLarge{ L"C:\\repo", kGitWorktreeMaximumCommandTimeoutMilliseconds,
		kGitWorktreeMaximumOutputBytes + 1 };
	EXPECT_EQ(EGitWorktreeCommandStatus::InvalidRequest, runner.RunListPorcelainZ(tooLarge, nullptr).Status());
}

TEST(GitWorktreeListRunner, RealGitSmokeUsesSupportedReadOnlyNulContract)
{
	wchar_t module[MAX_PATH]{};
	const DWORD length = ::GetModuleFileNameW(nullptr, module, MAX_PATH);
	ASSERT_GT(length, 0U);
	std::wstring directory(module, length);
	const auto separator = directory.find_last_of(L"\\/");
	ASSERT_NE(std::wstring::npos, separator);
	directory.resize(separator);

	auto runner = std::make_shared<GitWorktreeListRunner>();
	const GitWorktreeDiscoveryLimits limits{ .commandTimeoutMilliseconds = 5000, .retry = OneAttemptLimits().retry };
	GitWorktreeDiscoverySource source(runner, std::make_shared<FakeJitter>(), limits);
	const auto result = source.Refresh(directory).Completion().get();
	ASSERT_TRUE(result.Succeeded()) << result.Diagnostic();
	EXPECT_FALSE(result.Records().empty());
	EXPECT_TRUE(std::all_of(result.Records().begin(), result.Records().end(), [](const auto& record) {
		return !record.Path().empty() && !record.Identity().empty();
	}));
}

} // namespace
} // namespace workbench::worktree
