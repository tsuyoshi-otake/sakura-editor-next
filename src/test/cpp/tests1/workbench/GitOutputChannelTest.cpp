/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <algorithm>
#include <iterator>
#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "workbench/output/IOutputService.h"
#include "workbench/output/OutputService.h"
#include "workbench/scm/CScmWorkbenchTool.h"
#include "workbench/scm/GitOutputChannel.h"
#include "workbench/scm/GitStatusRefresh.h"
#include "workbench/scm/SourceControlService.h"

using namespace workbench::scm;
using namespace workbench::output;

namespace {

[[nodiscard]] GitExecutionResult Ok(std::string_view standardError = {})
{
	return { EGitExecutionStatus::Succeeded, 0, {}, std::string(standardError) };
}

const OutputChannelSnapshot* FindGitChannel(const OutputServiceSnapshot& snapshot)
{
	const auto found = std::ranges::find(snapshot.Channels(), kGitOutputChannelId, &OutputChannelSnapshot::channelId);
	return found == snapshot.Channels().end() ? nullptr : &*found;
}

class FakeOutputProvider final : public IOutputService {
public:
	explicit FakeOutputProvider(std::size_t& calls) : snapshotCallCount(calls) {}

	OutputOperationResult CreateChannel(const OutputCreateChannelRequest& request) override
	{
		createRequests.push_back(request);
		return { EOutputOperationStatus::Succeeded, EOutputOperationReason::None, ++revision };
	}

	OutputOperationResult AppendOutput(const OutputTextMutationRequest&) override
	{
		return UnsupportedResult();
	}

	OutputOperationResult ReplaceOutput(const OutputTextMutationRequest&) override
	{
		return UnsupportedResult();
	}

	OutputOperationResult AppendLog(const OutputLogMutationRequest& request) override
	{
		appendLogRequests.push_back(request);
		return { EOutputOperationStatus::Succeeded, EOutputOperationReason::None, ++revision };
	}

	OutputOperationResult Clear(const OutputChannelMutationRequest&) override
	{
		return UnsupportedResult();
	}

	OutputOperationResult Show(const OutputShowChannelRequest&) override
	{
		return UnsupportedResult();
	}

	OutputOperationResult Hide(const OutputChannelMutationRequest&) override
	{
		return UnsupportedResult();
	}

	OutputOperationResult Dispose(const OutputChannelMutationRequest&) override
	{
		return UnsupportedResult();
	}

	OutputOperationResult DisposeOwner(const OutputDisposeOwnerRequest&) override
	{
		return UnsupportedResult();
	}

	OutputOperationResult Stop() noexcept override
	{
		stopped = true;
		OutputOperationResult result;
		result.status = EOutputOperationStatus::Succeeded;
		result.revision = ++revision;
		return result;
	}

	OutputProviderHealthSnapshot Health() const noexcept override
	{
		OutputProviderHealthSnapshot health;
		health.kind = EOutputProviderKind::Cpp;
		health.factoryStatus = EOutputProviderFactoryStatus::Created;
		health.lifecycle = stopped
			? EOutputProviderLifecycle::Stopped
			: EOutputProviderLifecycle::Ready;
		health.initializationStage = EOutputProviderInitializationStage::Ready;
		health.compiledIn = true;
		health.available = !stopped;
		health.counters.initializationAttempts = 1;
		health.counters.snapshotCalls = snapshotCallCount;
		health.currentRevision = revision;
		return health;
	}

	OutputServiceSnapshot Snapshot() const override
	{
		++snapshotCallCount;
		std::vector<OutputChannelSnapshot> channels;
		channels.reserve(createRequests.size());
		for (const auto& create : createRequests) {
			std::vector<OutputLogEntry> log;
			for (const auto& append : appendLogRequests) {
				if (create.kind != EOutputChannelKind::Log || append.channelId != create.channelId
					|| append.owner != create.owner) continue;
				std::ranges::copy(append.entries, std::back_inserter(log));
			}
			channels.emplace_back(create.channelId, create.label, create.owner, create.kind,
				create.metadata, false, false, std::uint64_t{}, std::string{}, std::move(log), std::string{});
		}
		return { revision, stopped, 0, {}, std::move(channels) };
	}

	OutputSubscription Observe(OutputServiceListener) override
	{
		return {};
	}

	[[nodiscard]] const std::vector<OutputCreateChannelRequest>& CreateRequests() const noexcept { return createRequests; }
	[[nodiscard]] const std::vector<OutputLogMutationRequest>& AppendLogRequests() const noexcept { return appendLogRequests; }

private:
	std::uint64_t revision{ 1 };
	bool stopped{};
	std::size_t& snapshotCallCount;
	std::vector<OutputCreateChannelRequest> createRequests;
	std::vector<OutputLogMutationRequest> appendLogRequests;

	static OutputOperationResult UnsupportedResult() noexcept
	{
		return {
			.status = EOutputOperationStatus::Rejected,
			.reason = EOutputOperationReason::None,
		};
	}
};

} // namespace

TEST(GitOutputChannel, IdAndLabelMatchUpstreamsBuiltInGitChannel)
{
	// Verified against microsoft/vscode's extensions/git/src/main.ts, which
	// creates the channel with window.createOutputChannel('Git', { log: true }).
	EXPECT_EQ("git", std::string(kGitOutputChannelId));
	EXPECT_EQ("Git", std::string(kGitOutputChannelLabel));
}

TEST(GitOutputChannel, EnsureCreatesALogChannelOnceAndIsIdempotentAcrossDifferentOperationIds)
{
	OutputService service;
	const OutputOwner owner{ "workbench.scm.git", 1 };

	const auto first = EnsureGitOutputChannel(service, owner, "create-1");
	ASSERT_TRUE(first.Succeeded());

	const auto snapshotAfterFirst = service.Snapshot();
	const auto* channel = FindGitChannel(snapshotAfterFirst);
	ASSERT_NE(nullptr, channel);
	EXPECT_EQ(EOutputChannelKind::Log, channel->kind);
	EXPECT_EQ(std::string(kGitOutputChannelLabel), channel->label);

	// A second Ensure call with a *different* operationId must still report
	// success (the channel already exists) rather than surfacing the raw
	// OutputService::CreateChannel Conflict/InvalidChannelId a naive replay-only
	// implementation would produce.
	const auto second = EnsureGitOutputChannel(service, owner, "create-2");
	EXPECT_TRUE(second.Succeeded());
	EXPECT_EQ(snapshotAfterFirst.Revision(), service.Snapshot().Revision());
}

TEST(GitOutputChannel, ConsumerUsesProviderSnapshotCreateAndAppendLogWithoutConcreteService)
{
	std::size_t snapshotCalls{};
	FakeOutputProvider service(snapshotCalls);
	const OutputOwner owner{ "workbench.scm.git", 1 };

	const auto created = EnsureGitOutputChannel(service, owner, "create");
	ASSERT_TRUE(created.Succeeded());
	ASSERT_EQ(1U, snapshotCalls);
	ASSERT_EQ(1U, service.CreateRequests().size());
	EXPECT_EQ(std::string(kGitOutputChannelId), service.CreateRequests()[0].channelId);
	EXPECT_EQ(EOutputChannelKind::Log, service.CreateRequests()[0].kind);

	std::vector<OutputLogEntry> entries;
	entries.push_back({ .level = EOutputLogLevel::Info, .message = "> git status [1ms]" });
	const auto appended = AppendGitOutputLogEntries(service, owner, "append", entries);
	ASSERT_TRUE(appended.Succeeded());
	ASSERT_EQ(1U, service.AppendLogRequests().size());
	EXPECT_EQ(std::string(kGitOutputChannelId), service.AppendLogRequests()[0].channelId);

	const auto snapshot = service.Snapshot();
	EXPECT_EQ(2U, snapshotCalls);
	const auto* channel = FindGitChannel(snapshot);
	ASSERT_NE(nullptr, channel);
	ASSERT_EQ(1U, channel->logEntries.size());
	EXPECT_EQ(entries[0].message, channel->logEntries[0].message);
}

TEST(GitOutputChannel, AppendBeforeChannelCreationIsChannelNotFound)
{
	OutputService service;
	const OutputOwner owner{ "workbench.scm.git", 1 };

	std::vector<OutputLogEntry> entries;
	entries.push_back({ .level = EOutputLogLevel::Info, .message = "> git status" });

	const auto result = AppendGitOutputLogEntries(service, owner, "append-1", entries);
	EXPECT_EQ(EOutputOperationStatus::NotApplicable, result.status);
	EXPECT_EQ(EOutputOperationReason::ChannelNotFound, result.reason);
}

TEST(GitOutputChannel, AppendAfterEnsureUpdatesGenerationAndRespectsExpectedRevision)
{
	OutputService service;
	const OutputOwner owner{ "workbench.scm.git", 1 };
	ASSERT_TRUE(EnsureGitOutputChannel(service, owner, "create").Succeeded());
	const auto beforeAppend = service.Snapshot();

	std::vector<OutputLogEntry> entries;
	entries.push_back({ .level = EOutputLogLevel::Info, .message = "> git status [1ms]" });
	const auto appended = AppendGitOutputLogEntries(service, owner, "append", entries, beforeAppend.Revision());
	ASSERT_TRUE(appended.Succeeded());

	// The snapshot is returned by value, so it must outlive the pointer
	// FindGitChannel hands back.
	const auto snapshot = service.Snapshot();
	const auto* channel = FindGitChannel(snapshot);
	ASSERT_NE(nullptr, channel);
	ASSERT_EQ(1U, channel->logEntries.size());
	EXPECT_EQ("> git status [1ms]", channel->logEntries[0].message);

	// A stale expectedRevision must be rejected, not silently reordered.
	std::vector<OutputLogEntry> more;
	more.push_back({ .level = EOutputLogLevel::Info, .message = "> git status [2ms]" });
	const auto stale = AppendGitOutputLogEntries(service, owner, "append-stale", more, beforeAppend.Revision());
	EXPECT_EQ(EOutputOperationStatus::StaleRevision, stale.status);
}

TEST(GitOutputChannel, AppendRejectsOperationIdCollisionWithDifferentPayloadAndReplaysAnExactRepeat)
{
	OutputService service;
	const OutputOwner owner{ "workbench.scm.git", 1 };
	ASSERT_TRUE(EnsureGitOutputChannel(service, owner, "create").Succeeded());

	std::vector<OutputLogEntry> entries;
	entries.push_back({ .level = EOutputLogLevel::Info, .message = "> git fetch [3ms]" });
	ASSERT_EQ(EOutputOperationStatus::Succeeded, AppendGitOutputLogEntries(service, owner, "op-1", entries).status);

	// Exact replay of the same operationId with the same payload is a no-op Replayed.
	EXPECT_EQ(EOutputOperationStatus::Replayed, AppendGitOutputLogEntries(service, owner, "op-1", entries).status);

	// Same operationId, different payload: Conflict, not a silent second append.
	std::vector<OutputLogEntry> different;
	different.push_back({ .level = EOutputLogLevel::Info, .message = "> git fetch [4ms]" });
	EXPECT_EQ(EOutputOperationStatus::Conflict, AppendGitOutputLogEntries(service, owner, "op-1", different).status);

	// The snapshot is returned by value, so it must outlive the pointer
	// FindGitChannel hands back.
	const auto snapshot = service.Snapshot();
	const auto* channel = FindGitChannel(snapshot);
	ASSERT_NE(nullptr, channel);
	EXPECT_EQ(1U, channel->logEntries.size());
}

TEST(GitOutputChannel, BuildEntriesAlwaysIncludesTheCommandHeaderAndOmitsStdoutByDefault)
{
	const std::vector<std::wstring> arguments{ L"-C", L"C:\\repo", L"status" };
	const auto entries = BuildGitOutputLogEntries(arguments, std::chrono::milliseconds(42), Ok());

	ASSERT_EQ(1U, entries.size());
	EXPECT_EQ(EOutputLogLevel::Info, entries[0].level);
	EXPECT_EQ("> git -C C:\\repo status [42ms]", entries[0].message);
}

TEST(GitOutputChannel, BuildEntriesAddsAStderrEntryOnlyWhenStderrIsNonEmpty)
{
	const std::vector<std::wstring> arguments{ L"-C", L"C:\\repo", L"fetch" };
	const auto entries = BuildGitOutputLogEntries(arguments, std::chrono::milliseconds(7),
		Ok("fatal: unable to access 'https://example.invalid/': timeout\n"));

	ASSERT_EQ(2U, entries.size());
	EXPECT_EQ("> git -C C:\\repo fetch [7ms]", entries[0].message);
	EXPECT_EQ(EOutputLogLevel::Info, entries[1].level);
	EXPECT_EQ("fatal: unable to access 'https://example.invalid/': timeout", entries[1].message);
}

TEST(GitOutputChannel, BuildEntriesPreservesEmbeddedNewlinesButDropsTrailingBlankLines)
{
	const std::vector<std::wstring> arguments{ L"-C", L"C:\\repo", L"push" };
	const auto entries = BuildGitOutputLogEntries(arguments, std::chrono::milliseconds(9),
		Ok("remote: line one\r\nremote: line two\r\n\r\n\r\n"));

	ASSERT_EQ(2U, entries.size());
	EXPECT_EQ("remote: line one\nremote: line two", entries[1].message);
}

TEST(GitOutputChannel, RunGitLoggedWithoutAServiceBehavesLikeABareRunGitCall)
{
	// An invalid request (empty working directory) returns InvalidRequest
	// without spawning a process, so this exercises the null-sink passthrough
	// path deterministically and without a git.exe dependency.
	const GitExecutionRequest request{
		.arguments = { L"status" },
	};

	GitOutputSink sink; // service == nullptr
	const auto result = RunGitLogged(request, nullptr, sink);
	EXPECT_EQ(EGitExecutionStatus::InvalidRequest, result.Status());
}

TEST(GitOutputChannel, RunGitLoggedSkipsLoggingWhenTheOperationIdFactoryIsExhaustedButStillReturnsTheGitResult)
{
	OutputService service;
	const OutputOwner owner{ "workbench.scm.git", 1 };

	// Invalid: no working directory, no process spawned.
	const GitExecutionRequest request{
		.arguments = { L"status" },
	};

	const GitOutputSink sink{ &service, owner, "create", []() -> std::optional<std::string> { return std::nullopt; } };

	const auto result = RunGitLogged(request, nullptr, sink);
	EXPECT_EQ(EGitExecutionStatus::InvalidRequest, result.Status());

	unsigned int calls = 0;
	const GitOutputSink throwing{ &service, owner, "create", [&]() -> std::optional<std::string> {
		++calls;
		throw std::runtime_error("append id unavailable");
	} };
	const auto completed = RunGitLogged(request, nullptr, throwing, [](const GitExecutionRequest&, HANDLE) {
		return GitExecutionResult{ EGitExecutionStatus::Succeeded, 0 };
	});
	EXPECT_EQ(1u, calls);
	EXPECT_TRUE(completed.Succeeded());
	EXPECT_EQ(0, completed.ExitCode());

	// EnsureGitOutputChannel still runs (it is unconditional), but no log entry
	// is appended because the append-operation-id factory was exhausted.
	// The snapshot is returned by value, so it must outlive the pointer
	// FindGitChannel hands back.
	const auto snapshot = service.Snapshot();
	const auto* channel = FindGitChannel(snapshot);
	ASSERT_NE(nullptr, channel);
	EXPECT_TRUE(channel->logEntries.empty());
}

TEST(GitOutputChannel, ScmProviderStartCreatesTheGitChannelBeforeAnyCommandRuns)
{
	OutputService output;
	SourceControlService scm;
	CScmWorkbenchTool tool;

	GitOutputSink sink{ &output, { "workbench.scm.git", 1 }, "test-create",
		[]() -> std::optional<std::string> { return std::nullopt; } };
	tool.SetGitOutputSink(std::move(sink));

	// Upstream's Git extension creates its channel at activation
	// (window.createOutputChannel('Git', { log: true })), so it must exist
	// before any git invocation -- not after the first user command.
	EXPECT_EQ(nullptr, FindGitChannel(output.Snapshot()));
	tool.SetSourceControlService(&scm);

	const auto snapshot = output.Snapshot();
	const auto* channel = FindGitChannel(snapshot);
	ASSERT_NE(nullptr, channel);
	EXPECT_EQ(EOutputChannelKind::Log, channel->kind);
	EXPECT_EQ("Git", channel->label);
	EXPECT_EQ("workbench.scm.git", channel->owner.Id());
	EXPECT_TRUE(channel->logEntries.empty());

	tool.Close();
}

TEST(GitOutputChannel, StatusRefreshThroughTheRunnerSeamAppendsTheCommandHeader)
{
	OutputService output;
	const auto nextId = std::make_shared<std::uint64_t>(0);
	const GitOutputSink sink{ &output, { "workbench.scm.git", 1 }, "test-create",
		[nextId]() -> std::optional<std::string> {
			return "test-append-" + std::to_string(++(*nextId));
		} };

	std::vector<std::vector<std::wstring>> seenArguments;
	const GitRunner run = [&seenArguments](const GitExecutionRequest& request, HANDLE) -> GitExecutionResult {
		seenArguments.push_back(request.arguments);
		if (!request.arguments.empty() && request.arguments.front() == L"status") {
			// A `# branch.` record is what marks the output as a repository and
			// lets the refresh run its history leg.
			static const char kStatus[] = "# branch.oid abc0123\0# branch.head main\0";
			return { EGitExecutionStatus::Succeeded, 0, { kStatus, kStatus + sizeof(kStatus) - 1 } };
		}
		return { EGitExecutionStatus::Succeeded, 0 };
	};

	const auto outcome = RunGitStatusRefresh(L"C:\\repo", nullptr, sink, run);
	EXPECT_EQ(EGitExecutionStatus::Succeeded, outcome.execution);
	EXPECT_TRUE(outcome.state.IsRepository());
	EXPECT_TRUE(outcome.historyRead);
	ASSERT_EQ(2u, seenArguments.size());
	EXPECT_EQ(L"status", seenArguments[0].front());
	EXPECT_EQ(L"log", seenArguments[1].front());

	const auto snapshot = output.Snapshot();
	const auto* channel = FindGitChannel(snapshot);
	ASSERT_NE(nullptr, channel);
	// Every spawned process appears once, in run order: status, then the
	// history page -- the same entries the periodic refresh now writes. The
	// logged line is the *effective* argv this runner executes, which includes
	// the passive-read `-c core.fsmonitor=false` pair.
	ASSERT_EQ(2u, channel->logEntries.size());
	EXPECT_TRUE(channel->logEntries[0].message.starts_with(
		"> git -C C:\\repo -c core.fsmonitor=false status --porcelain=v2 --branch -z --untracked-files=normal"));
	EXPECT_TRUE(channel->logEntries[1].message.starts_with(
		"> git -C C:\\repo -c core.fsmonitor=false log --topo-order"));
}
