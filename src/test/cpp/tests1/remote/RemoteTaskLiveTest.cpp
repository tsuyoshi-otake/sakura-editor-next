/*! @file
 * @brief F10 real process and Bash tasks, diagnostics and cancellation.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "RemoteLiveFixture.h"

#include "remote/files/RemoteFiles.h"
#include "remote/identity/RemoteIdentity.h"
#include "remote/tasks/RemoteTaskWorkspace.h"
#include "remote/terminal/RemoteTerminalBackend.h"
#include "terminal/presentation/CTerminalTool.h"

#include <gtest/gtest.h>
#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>

namespace {
using namespace remote;
using namespace remote::test;
using namespace std::chrono_literals;
using namespace workbench::tasks;

std::string TaskLog(RemoteTaskWorkspace& tasks)
{
	const auto log = tasks.Output().Snapshot();
	const auto& channels = log.Channels();
	const auto found = std::ranges::find_if(channels,
		[](const auto& channel) { return channel.channelId == "tasks"; });
	return found == channels.end() ? std::string{} : found->text;
}

struct TaskConnection final {
	explicit TaskConnection(std::wstring config)
		: session([config] { return config.empty() ? CreateRemoteProcess() : CreateRemoteTestProcess(config); }) {}
	~TaskConnection()
	{
		tool.Close();
		files.Shutdown();
		session.Disconnect();
		EXPECT_TRUE(Until(session, [&] { return session.Snapshot().state != RemoteSessionState::Closing; }, 35s));
		EXPECT_TRUE(session.Snapshot().localCleanupConfirmed);
	}

	RemoteSession session{};
	RemoteFiles files{ session };
	std::vector<std::shared_ptr<RemoteTerminalStatus>> statuses{};
	terminal::CTerminalTool tool{};
};

void LiveTasks(RemoteKind kind)
{
	const bool ssh = kind == RemoteKind::Ssh;
	const auto folder = FixtureVariable(L"SAKURA_REMOTE_TEST_TASK_FOLDER");
	const auto target = FixtureVariable(ssh ? L"SAKURA_REMOTE_TEST_SSH_HOST" : L"SAKURA_REMOTE_TEST_WSL_DISTRO");
	const auto config = ssh ? FixtureVariable(L"SAKURA_REMOTE_TEST_SSH_CONFIG") : std::wstring();
	if (target.empty() || folder.empty()) GTEST_SKIP() << "Set the isolated tasks fixture and transport to opt in";
	ASSERT_TRUE(folder.ends_with(L"/senext-tasks-fixture"));
	TaskConnection connection(config);
	auto& session = connection.session;
	auto& tool = connection.tool;
	const RemoteConnectionOptions options{ kind, target, folder };
	ASSERT_TRUE(session.Connect(options));
	ASSERT_TRUE(Until(session, [&] { return session.IsConnected(); }, 35s));
	const auto bound = session.Snapshot();
	ASSERT_TRUE(tool.BindRemoteWorkspace(bound, {}, [&](const auto& snapshot, auto status) {
		connection.statuses.push_back(status);
		return CreateRemoteTaskBackend(snapshot, status, [config] { return CreateRemoteTerminalProcess(config); });
	}));
	RemoteTaskWorkspace tasks(session, connection.files, tool.RemoteTaskRuntime(bound.epoch));
	ASSERT_TRUE(tasks.Ready());
	auto error = std::make_shared<std::optional<std::wstring>>();
	tasks.Load([error](auto code) { *error = std::move(code); });
	ASSERT_TRUE(Until(session, [&] { return error->has_value(); }, 15s));
	ASSERT_EQ(L"", **error);
	const auto build = tasks.Select(L"build");
	const auto test = tasks.Select(L"test");
	const auto all = tasks.Select(L"");
	ASSERT_TRUE(build.runDirectly && test.runDirectly);
	ASSERT_EQ(1U, build.candidates.size());
	ASSERT_EQ(1U, test.candidates.size());
	ASSERT_EQ(3U, all.candidates.size());
	const auto& process = build.candidates.front();
	EXPECT_EQ(L"/usr/bin/python3", process.Command());
	EXPECT_EQ(bound.epoch, process.Generation());
	const auto start = [&](const auto& selected, std::string operation, bool consent, const std::wstring& expected) {
		error->reset();
		tasks.Start(selected, std::move(operation), [consent](const auto&) { return consent; },
			[error](auto code, const auto& result) {
				if (code.empty()) {
					EXPECT_TRUE(result.Succeeded());
					EXPECT_TRUE(result.TerminalId().IsValid());
				} else {
					EXPECT_FALSE(result.Succeeded());
					EXPECT_FALSE(result.TerminalId().IsValid());
				}
				*error = std::move(code);
			});
		ASSERT_TRUE(Until(session, [&] { return error->has_value(); }, 15s));
		ASSERT_EQ(expected, **error);
	};
	ASSERT_NO_FATAL_FAILURE(start(process, "deny", false, L"cancelled"));
	TaskConfigurationDefinition::Builder alternate(process);
	alternate.Command(process.ExecutionKind(), L"/bin/false", process.Arguments());
	const auto stale = std::move(alternate).Build();
	ASSERT_NO_FATAL_FAILURE(start(stale, "stale", true, L"conflict"));
	ASSERT_TRUE(connection.statuses.empty());

	const auto exitWith = [&](std::size_t count, std::uint32_t code) {
		ASSERT_TRUE(Until(session, [&] {
			const auto snapshot = tasks.Snapshot();
			return snapshot.runs.size() == count && IsTerminalTaskRunState(snapshot.runs.back().state);
		}, 35s)) << TaskLog(tasks);
		const auto snapshot = tasks.Snapshot();
		EXPECT_EQ(ETaskExecutionRunState::Exited, snapshot.runs.back().state) << TaskLog(tasks);
		EXPECT_EQ(code, snapshot.runs.back().exitCode) << TaskLog(tasks);
	};
	ASSERT_NO_FATAL_FAILURE(start(process, "build", true, L""));
	ASSERT_NO_FATAL_FAILURE(exitWith(1, 7));
	// A terminal run snapshot can precede the observer's marker publication.
	ASSERT_TRUE(Until(session, [&] { return !tasks.Markers().Snapshot().Resources().empty(); }, 5s)) << TaskLog(tasks);
	ASSERT_NE(std::string::npos, TaskLog(tasks).find("senext-build-failure")) << TaskLog(tasks);
	const auto diagnostics = tasks.Markers().Snapshot();
	ASSERT_EQ(1U, diagnostics.Resources().size());
	const auto& source = diagnostics.Resources().front();
	ASSERT_EQ(1U, source.Markers().size());
	EXPECT_EQ(1U, source.Markers().front().Range().startLine);
	EXPECT_EQ(2U, source.Markers().front().Range().startColumn);
	const auto relative = RemoteWorkspaceRelativePath(options, source.Resource().ToString());
	ASSERT_EQ(std::optional<std::wstring>(L"source/Case.c"), relative);
	auto content = std::make_shared<std::optional<RemoteContent>>();
	(void)connection.files.Read(*relative, std::nullopt, 4096, [content](auto file) { *content = std::move(file); });
	ASSERT_TRUE(Until(session, [&] { return content->has_value(); }, 15s));
	ASSERT_TRUE((*content)->Succeeded());
	const auto& bytes = (*content)->bytes;
	EXPECT_NE(std::string::npos, std::string(bytes.begin(), bytes.end()).find("upper_case"));

	ASSERT_NO_FATAL_FAILURE(start(test.candidates.front(), "test", true, L""));
	ASSERT_NO_FATAL_FAILURE(exitWith(2, 0));
	EXPECT_TRUE(Until(session, [&] { return TaskLog(tasks).find("senext-test-ok") != std::string::npos; }, 5s))
		<< TaskLog(tasks);
	const auto interrupt = std::ranges::find(all.candidates, L"Linux interrupt", &TaskConfigurationDefinition::Label);
	ASSERT_NE(all.candidates.end(), interrupt);
	ASSERT_NO_FATAL_FAILURE(start(*interrupt, "interrupt", true, L""));
	ASSERT_TRUE(Until(session, [&] { return TaskLog(tasks).find("senext-interrupt-ready") != std::string::npos; }, 35s));
	tasks.Disconnect();
	tool.DisconnectRemoteWorkspace();
	EXPECT_FALSE(tasks.Ready());
	EXPECT_TRUE(tasks.Snapshot().stopped);
	ASSERT_NO_FATAL_FAILURE(start(process, "after-disconnect", true, L"disconnected"));
	ASSERT_EQ(3U, connection.statuses.size());
	for (const auto& status : connection.statuses) {
		EXPECT_TRUE(Until(session, [&] { return status->localCleanupConfirmed.load(); }, 10s));
		EXPECT_TRUE(status->stopConfirmed.load());
	}
	ASSERT_TRUE(tool.BindRemoteWorkspace(bound));
	RemoteTaskWorkspace next(session, connection.files, tool.RemoteTaskRuntime(bound.epoch));
	EXPECT_TRUE(next.Ready());
	EXPECT_TRUE(next.Markers().Snapshot().Resources().empty());
	EXPECT_TRUE(TaskLog(next).empty());
	EXPECT_TRUE(next.Select(L"").candidates.empty());
}
TEST(RemoteTaskLiveTest, Wsl) { LiveTasks(RemoteKind::Wsl); }
TEST(RemoteTaskLiveTest, Ssh) { LiveTasks(RemoteKind::Ssh); }
} // namespace
