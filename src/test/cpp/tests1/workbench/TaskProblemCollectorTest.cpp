/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "pch.h"

#include <algorithm>
#include <gtest/gtest.h>

#include "workbench/output/OutputService.h"
#include "workbench/problems/MarkerService.h"
#include "workbench/tasks/TaskExecutionService.h"
#include "workbench/tasks/TaskProblemCollector.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace workbench::tasks {
namespace {

using workbench::output::EOutputChannelKind;
using workbench::output::OutputService;
using workbench::problems::MarkerService;
using workbench::problems::ProblemsSnapshotQuery;

platform::uri::Uri WindowsPath(const wchar_t* value)
{
	auto parsed = platform::uri::Uri::FromWindowsPath(value);
	EXPECT_TRUE(parsed);
	return std::move(parsed).TakeValue();
}

platform::uri::Uri TasksArtifact(const wchar_t* windowsFolder)
{
	std::wstring text = WindowsPath(windowsFolder).ToString() + L"/.vscode/tasks.json";
	auto parsed = platform::uri::Uri::Parse(text);
	EXPECT_TRUE(parsed);
	return std::move(parsed).TakeValue();
}

class FakeSessionState final {
public:
	explicit FakeSessionState(TaskExecutionSessionCallbacks value) : callbacks(std::move(value)) {}

	void Emit(std::string_view text)
	{
		callbacks.output(std::span<const std::uint8_t>(
			reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
	}
	void Exit(ETaskSessionExitKind kind, std::uint32_t exitCode = 0, std::wstring diagnostic = {})
	{
		callbacks.exited({ kind, exitCode, std::move(diagnostic) });
	}

	[[nodiscard]] unsigned int CancelRequests() const noexcept { return cancelRequests; }
	[[nodiscard]] unsigned int CloseRequests() const noexcept { return closeRequests; }
	[[nodiscard]] unsigned int CloseWaits() const noexcept { return closeWaits; }

private:
	friend class FakeSession;
	const TaskExecutionSessionCallbacks callbacks;
	unsigned int cancelRequests{};
	unsigned int closeRequests{};
	unsigned int closeWaits{};
};

class FakeSession final : public ITaskExecutionSession {
public:
	explicit FakeSession(std::shared_ptr<FakeSessionState> state) : m_state(std::move(state)) {}

	TaskExecutionSessionStartResult Start(const TaskTerminalLaunchRequest&) override { return TaskExecutionSessionStartResult::Success(); }
	void RequestCancel() noexcept override { ++m_state->cancelRequests; }
	void BeginClose() noexcept override { ++m_state->closeRequests; }
	TaskExecutionSessionCloseResult WaitForClose(std::chrono::steady_clock::time_point) noexcept override
	{
		++m_state->closeWaits;
		return TaskExecutionSessionCloseResult::Closed();
	}

private:
	const std::shared_ptr<FakeSessionState> m_state;
};

class FakeFactory final : public ITaskExecutionSessionFactory {
public:
	std::unique_ptr<ITaskExecutionSession> Create(const TaskExecutionSessionCallbacks& callbacks) override
	{
		auto state = std::make_shared<FakeSessionState>(callbacks);
		auto session = std::make_unique<FakeSession>(state);
		m_last = std::move(state);
		return session;
	}

	[[nodiscard]] std::shared_ptr<FakeSessionState> Last() const { return m_last; }

private:
	std::shared_ptr<FakeSessionState> m_last;
};

TaskConfigurationDefinition MatcherTask(std::wstring label, std::vector<std::wstring> matchers,
	std::optional<platform::uri::Uri> source = TasksArtifact(L"C:\\ws"))
{
	TaskConfigurationDefinition::Builder draft(std::move(label));
	draft.Command(ETaskExecutionKind::Process, L"C:\\Tools\\cl.exe");
	draft.Matchers(std::move(matchers));
	draft.BindSource(std::move(source));
	return std::move(draft).Build();
}

std::string TasksChannelText(const OutputService& output)
{
	const auto snapshot = output.Snapshot();
	const auto& channels = snapshot.Channels();
	const auto found = std::ranges::find_if(channels,
		[](const auto& channel) { return channel.channelId == kTasksOutputChannelId; });
	return found == channels.end() ? std::string{} : found->text;
}

class Harness final {
public:
	Harness() : m_execution(m_factory, {}, MakeTaskRunObserverFactory(m_markers, m_output, book)) {}

	[[nodiscard]] TaskExecutionService& Execution() noexcept { return m_execution; }
	[[nodiscard]] auto LastSession() const { return m_factory->Last(); }
	[[nodiscard]] auto Markers() const { return m_markers.Snapshot(); }
	[[nodiscard]] std::string TasksLog() const { return TasksChannelText(m_output); }

	const std::shared_ptr<CTaskMarkerGenerationBook> book = std::make_shared<CTaskMarkerGenerationBook>();

private:
	const std::shared_ptr<FakeFactory> m_factory = std::make_shared<FakeFactory>();
	MarkerService m_markers;
	OutputService m_output;
	// The service must finish before the observer's output and marker targets.
	TaskExecutionService m_execution;
};

TaskConfigurationDefinition RemoteDefinition(std::vector<std::wstring> matchers = {})
{
	TaskConfigurationDefinition::Builder draft(L"linux-build");
	draft.Command(ETaskExecutionKind::Process, L"/usr/bin/make");
	draft.Matchers(std::move(matchers));
	draft.BindSource(platform::uri::Uri::Parse(L"vscode-remote://ssh-remote+Build/My%20Repo/.vscode/tasks.json").ToOptional(),
		platform::uri::Uri::Parse(L"vscode-remote://ssh-remote+Build/My%20Repo").ToOptional(), 12);
	return std::move(draft).Build();
}

void EmitTaskText(ITaskRunObserver& observer, std::string_view text)
{
	observer.OnOutput({ reinterpret_cast<const std::uint8_t*>(text.data()), text.size() });
}

TEST(TaskProblemCollector, RemoteBindingRequiresTheExactEpochAuthorityFolderAndTaskArtifact)
{
	OutputService output;
	MarkerService markers;
	const auto book = std::make_shared<CTaskMarkerGenerationBook>();
	const auto task = RemoteDefinition({ L"$msCompile" });
	ASSERT_TRUE(task.FolderUri());
	const auto factory = MakeTaskRunObserverFactory(markers, output, book,
		RemoteTaskObservation{ *task.FolderUri(), task.Generation() });
	EXPECT_FALSE(MakeTaskRunObserverFactory(markers, output, book)(1, task));
	EXPECT_FALSE(factory(2, MatcherTask(L"local", { L"$msCompile" })));
	const auto rebind = [&](std::optional<platform::uri::Uri> source, std::optional<platform::uri::Uri> folder,
		std::uint64_t generation) {
		TaskConfigurationDefinition::Builder draft(task);
		draft.BindSource(std::move(source), std::move(folder), generation, task.Revision());
		return std::move(draft).Build();
	};
	EXPECT_FALSE(factory(3, rebind(task.SourceUri(), task.FolderUri(), task.Generation() + 1)));
	EXPECT_FALSE(factory(4, rebind(task.SourceUri(), std::nullopt, task.Generation())));
	const auto otherSource = platform::uri::Uri::Parse(L"vscode-remote://ssh-remote+build/My%20Repo/.vscode/tasks.json").ToOptional();
	EXPECT_FALSE(factory(5, rebind(otherSource, task.FolderUri(), task.Generation())));
	const auto otherFolder = platform::uri::Uri::Parse(L"vscode-remote://ssh-remote+build/My%20Repo").ToOptional();
	EXPECT_FALSE(factory(6, rebind(otherSource, otherFolder, task.Generation())));
	const auto queried = platform::uri::Uri::Parse(L"vscode-remote://ssh-remote+Build/My%20Repo/.vscode/tasks.json?x").ToOptional();
	EXPECT_FALSE(factory(7, rebind(queried, task.FolderUri(), task.Generation())));
	EXPECT_TRUE(output.Snapshot().Channels().empty());
	EXPECT_TRUE(markers.Snapshot().Resources().empty());
	EXPECT_TRUE(factory(8, task));
}

TEST(TaskProblemCollector, RemoteSplitPtySequencesFeedLiveOutputAndTerminalProblemsOnce)
{
	OutputService output;
	MarkerService markers;
	const auto task = RemoteDefinition({ L"$gcc" });
	ASSERT_TRUE(task.FolderUri());
	const auto factory = MakeTaskRunObserverFactory(markers, output, std::make_shared<CTaskMarkerGenerationBook>(),
		RemoteTaskObservation{ *task.FolderUri(), task.Generation() });
	const auto run = factory(17, task);
	ASSERT_TRUE(run);
	EmitTaskText(*run, "\x1b]0;hidden title\x1b");
	EmitTaskText(*run, "\\\x1b[01;");
	EmitTaskText(*run, "31m./Src/\xe6");
	EmitTaskText(*run, "\x97\xa5 #.c:7:2:\x1b[0m error: \x1b]8;;https://hidden.invalid\a" "broken\x1b]8;;\a\r");
	EmitTaskText(*run, "\n");
	EXPECT_EQ("./Src/\xe6\x97\xa5 #.c:7:2: error: broken\n", TasksChannelText(output));
	EXPECT_TRUE(markers.Snapshot().Resources().empty());
	run->OnTerminal(ETaskExecutionRunState::Exited, 2, {});
	const auto snapshot = markers.Snapshot();
	ASSERT_EQ(1U, snapshot.Resources().size());
	const auto& resource = snapshot.Resources().front();
	EXPECT_EQ(L"vscode-remote://ssh-remote+Build/My%20Repo/Src/%E6%97%A5%20%23.c", resource.Resource().ToString());
	ASSERT_EQ(1U, resource.Markers().size());
	EXPECT_EQ(6U, resource.Markers().front().Range().startLine);
	EXPECT_EQ(1U, resource.Markers().front().Range().startColumn);
	EXPECT_EQ("broken", resource.Markers().front().Message());
	const auto text = TasksChannelText(output);
	EXPECT_NE(std::string::npos, text.find("task #17 'linux-build': exited with code 2"));
	run->OnTerminal(ETaskExecutionRunState::Exited, 0, {});
	EmitTaskText(*run, "late\n");
	EXPECT_EQ(text, TasksChannelText(output));
}

TEST(TaskProblemCollector, RemoteTaskWithoutMatchersStreamsBoundedCleanTextAndFinalFragment)
{
	OutputService output;
	MarkerService markers;
	const auto task = RemoteDefinition();
	ASSERT_TRUE(task.FolderUri());
	const auto factory = MakeTaskRunObserverFactory(markers, output, std::make_shared<CTaskMarkerGenerationBook>(),
		RemoteTaskObservation{ *task.FolderUri(), task.Generation() });
	const auto run = factory(18, task);
	ASSERT_TRUE(run);
	const std::string large = std::string(65535, 'a') + "\xe6\x97\xa5\n";
	EmitTaskText(*run, large);
	EXPECT_EQ(large, TasksChannelText(output));
	EmitTaskText(*run, "last\x1b[0m fragment");
	run->OnTerminal(ETaskExecutionRunState::Cancelled, 130, L"stop\x1b[0m");
	const auto text = TasksChannelText(output);
	EXPECT_NE(std::string::npos, text.find("last fragment\ntask #18 'linux-build': cancelled stop\n"));
	EXPECT_EQ(std::string::npos, text.find("130"));
	EXPECT_EQ(std::string::npos, text.find('\x1b'));
	EXPECT_TRUE(markers.Snapshot().Resources().empty());
}

TEST(TaskProblemCollector, RemoteMalformedAndLateRunsCannotPublishCorruptOrObsoleteResources)
{
	OutputService output;
	MarkerService markers;
	const auto task = RemoteDefinition({ L"$gcc" });
	ASSERT_TRUE(task.FolderUri());
	const auto factory = MakeTaskRunObserverFactory(markers, output, std::make_shared<CTaskMarkerGenerationBook>(),
		RemoteTaskObservation{ *task.FolderUri(), task.Generation() });
	const auto late = factory(19, task);
	const auto clean = factory(20, task);
	ASSERT_TRUE(late && clean);
	EmitTaskText(*late, "old.cpp:1:2: warning: stale\n");
	clean->OnTerminal(ETaskExecutionRunState::Exited, 0, {});
	late->OnTerminal(ETaskExecutionRunState::Exited, 1, {});
	EXPECT_TRUE(markers.Snapshot().Resources().empty());
	const auto invalid = factory(21, task);
	ASSERT_TRUE(invalid);
	EmitTaskText(*invalid, "bad\xff.cpp:2:3: error: malformed\n");
	invalid->OnTerminal(ETaskExecutionRunState::Exited, 1, {});
	EXPECT_TRUE(markers.Snapshot().Resources().empty());
	EXPECT_NE(std::string::npos, TasksChannelText(output).find("InvalidUtf8Line"));
	const auto escaped = factory(22, task);
	ASSERT_TRUE(escaped);
	EmitTaskText(*escaped, "/My Repo2/f.cpp:1:1: error: outside");
	escaped->OnTerminal(ETaskExecutionRunState::Exited, 1, {});
	EXPECT_TRUE(markers.Snapshot().Resources().empty());
	EXPECT_NE(std::string::npos, TasksChannelText(output).find("InvalidFileLocation"));
}

TEST(TaskProblemCollector, TasksOutputChannelIsCreatedOnceAndAppendsLines)
{
	OutputService output;
	ASSERT_TRUE(EnsureTasksOutputChannel(output).Succeeded());
	ASSERT_TRUE(EnsureTasksOutputChannel(output).Succeeded());
	const auto snapshot = output.Snapshot();
	ASSERT_EQ(1U, snapshot.Channels().size());
	const auto& channel = snapshot.Channels().front();
	EXPECT_EQ(std::string(kTasksOutputChannelId), channel.channelId);
	EXPECT_EQ(std::string(kTasksOutputChannelLabel), channel.label);
	EXPECT_EQ(EOutputChannelKind::Output, channel.kind);

	ASSERT_TRUE(AppendTasksOutputLine(output, "first").Succeeded());
	ASSERT_TRUE(AppendTasksOutputLine(output, "second\n").Succeeded());
	EXPECT_EQ("first\nsecond\n", TasksChannelText(output));
}

TEST(TaskProblemCollector, DerivesWorkspaceRootFromTasksArtifactUriOnly)
{
	const auto definition = MatcherTask(L"build", {}, TasksArtifact(L"C:\\ws\\proj"));
	const auto root = DeriveTaskWorkspaceRootUri(definition);
	ASSERT_TRUE(root.has_value());
	EXPECT_EQ(WindowsPath(L"C:\\ws\\proj").ToString(), root->ToString());

	EXPECT_FALSE(DeriveTaskWorkspaceRootUri(MatcherTask(L"build", {}, std::nullopt)).has_value());
	auto other = platform::uri::Uri::Parse(WindowsPath(L"C:\\ws").ToString() + L"/settings.json");
	EXPECT_FALSE(DeriveTaskWorkspaceRootUri(MatcherTask(L"build", {}, std::move(other).TakeValue())).has_value());
}

TEST(TaskProblemCollector, ObserverFactoryDeclinesTasksWithoutSupportedMatchers)
{
	OutputService output;
	MarkerService markers;
	const auto book = std::make_shared<CTaskMarkerGenerationBook>();
	const auto factory = MakeTaskRunObserverFactory(markers, output, book);

	EXPECT_EQ(nullptr, factory(1, MatcherTask(L"plain", {})));
	EXPECT_EQ(nullptr, factory(2, MatcherTask(L"unknown", { L"$doesNotExist" })));
	EXPECT_NE(std::string::npos, TasksChannelText(output).find("not supported"));
	EXPECT_NE(nullptr, factory(3, MatcherTask(L"cl", { L"$msCompile" })));
}

TEST(TaskProblemCollector, RunOutputPopulatesMarkersForMsCompile)
{
	Harness harness;
	const auto started = harness.Execution().Start({ { "run.mscompile", std::nullopt },
		MatcherTask(L"compile", { L"$msCompile" }), {} });
	ASSERT_TRUE(started.Succeeded());
	const auto session = harness.LastSession();
	ASSERT_NE(nullptr, session);
	session->Emit("C:\\ws\\main.cpp(12,5): error C2065: 'identifier': undeclared identifier\r\n");
	session->Exit(ETaskSessionExitKind::Exited, 2);

	const auto snapshot = harness.Markers();
	ASSERT_EQ(1U, snapshot.Resources().size());
	const auto& resource = snapshot.Resources().front();
	EXPECT_EQ(WindowsPath(L"C:\\ws\\main.cpp").ToString(), resource.Resource().ToString());
	EXPECT_EQ("msCompile", resource.Collection().Owner().Id());
	EXPECT_EQ(1U, resource.Collection().Owner().Generation());
	EXPECT_EQ("task.compile", resource.Collection().Id());
	ASSERT_EQ(1U, resource.Markers().size());
	const auto& marker = resource.Markers().front();
	EXPECT_EQ(problems::EMarkerSeverity::Error, marker.Severity());
	EXPECT_EQ(11U, marker.Range().startLine);
	EXPECT_EQ(4U, marker.Range().startColumn);
	EXPECT_EQ("'identifier': undeclared identifier", marker.Message());
	ASSERT_TRUE(marker.Code().has_value());
	EXPECT_EQ("C2065", *marker.Code());
}

TEST(TaskProblemCollector, OutputAcrossChunkBoundariesSplitsAtNewline)
{
	Harness harness;
	const auto started = harness.Execution().Start({ { "run.chunks", std::nullopt },
		MatcherTask(L"compile", { L"$msCompile" }), {} });
	ASSERT_TRUE(started.Succeeded());
	const auto session = harness.LastSession();
	session->Emit("C:\\ws\\main.cpp(12,");
	session->Emit("5): error C2065: 'id': undeclared identifier\r\nrest without newline");
	session->Exit(ETaskSessionExitKind::Exited, 0);

	const auto snapshot = harness.Markers();
	ASSERT_EQ(1U, snapshot.Resources().size());
	ASSERT_EQ(1U, snapshot.Resources().front().Markers().size());
	EXPECT_EQ(11U, snapshot.Resources().front().Markers().front().Range().startLine);
}

TEST(TaskProblemCollector, RerunWithoutMatchesClearsPriorRunMarkers)
{
	Harness harness;
	const auto definition = MatcherTask(L"compile", { L"$msCompile" });

	const auto first = harness.Execution().Start({ { "run.one", std::nullopt }, definition, {} });
	ASSERT_TRUE(first.Succeeded());
	harness.LastSession()->Emit("C:\\ws\\main.cpp(9,1): error C1001: broken\r\n");
	harness.LastSession()->Exit(ETaskSessionExitKind::Exited, 1);
	ASSERT_EQ(1U, harness.Markers().Resources().size());

	const auto rerun = harness.Execution().Start({ { "run.two", std::nullopt }, definition, {} });
	ASSERT_TRUE(rerun.Succeeded());
	harness.LastSession()->Emit("build succeeded\r\n");
	harness.LastSession()->Exit(ETaskSessionExitKind::Exited, 0);
	EXPECT_TRUE(harness.Markers().Resources().empty())
		<< "a clean rerun must remove every marker the previous run delivered";
}

TEST(TaskProblemCollector, RerunDropsResourcesTheNewRunNoLongerReports)
{
	Harness harness;
	const auto definition = MatcherTask(L"compile", { L"$msCompile" });

	const auto first = harness.Execution().Start({ { "run.alpha", std::nullopt }, definition, {} });
	ASSERT_TRUE(first.Succeeded());
	harness.LastSession()->Emit(
		"C:\\ws\\alpha.cpp(3,1): error C1: a\r\nC:\\ws\\beta.cpp(4,2): error C2: b\r\n");
	harness.LastSession()->Exit(ETaskSessionExitKind::Exited, 1);
	ASSERT_EQ(2U, harness.Markers().Resources().size());

	const auto rerun = harness.Execution().Start({ { "run.beta", std::nullopt }, definition, {} });
	ASSERT_TRUE(rerun.Succeeded());
	harness.LastSession()->Emit("C:\\ws\\beta.cpp(4,2): error C2: b\r\n");
	harness.LastSession()->Exit(ETaskSessionExitKind::Exited, 1);

	const auto snapshot = harness.Markers();
	ASSERT_EQ(1U, snapshot.Resources().size());
	EXPECT_EQ(WindowsPath(L"C:\\ws\\beta.cpp").ToString(), snapshot.Resources().front().Resource().ToString());
	EXPECT_EQ(2U, snapshot.Resources().front().Collection().Owner().Generation());
}

TEST(TaskProblemCollector, DelayedOlderRunTerminalCannotOverwriteNewerRunMarkers)
{
	Harness harness;
	const auto definition = MatcherTask(L"compile", { L"$msCompile" });

	// Two runs race: the older run's terminal callback lands after the newer
	// run already adopted its generation. Its replaces must be fenced stale.
	const auto older = harness.Execution().Start({ { "run.older", std::nullopt }, definition, {} });
	ASSERT_TRUE(older.Succeeded());
	const auto olderSession = harness.LastSession();
	const auto newer = harness.Execution().Start({ { "run.newer", std::nullopt }, definition, {} });
	ASSERT_TRUE(newer.Succeeded());
	const auto newerSession = harness.LastSession();

	newerSession->Emit("C:\\ws\\newer.cpp(5,1): error C9: current\r\n");
	newerSession->Exit(ETaskSessionExitKind::Exited, 1);
	olderSession->Emit("C:\\ws\\older.cpp(6,1): error C8: stale\r\n");
	olderSession->Exit(ETaskSessionExitKind::Exited, 1);

	const auto snapshot = harness.Markers();
	ASSERT_EQ(1U, snapshot.Resources().size());
	EXPECT_EQ(WindowsPath(L"C:\\ws\\newer.cpp").ToString(), snapshot.Resources().front().Resource().ToString());
	const auto& owner = snapshot.Resources().front().Collection().Owner();
	EXPECT_EQ(2U, owner.Generation());
	ASSERT_TRUE(harness.book->IsCurrent(owner.Id(), owner.Generation()));
	auto copied = harness.book->Resources(owner.Id());
	ASSERT_EQ(1U, copied.size());
	copied.clear();
	harness.book->Commit(owner.Id(), owner.Generation() - 1, std::move(copied));
	const auto committed = harness.book->Resources(owner.Id());
	ASSERT_EQ(1U, committed.size());
	EXPECT_EQ(snapshot.Resources().front().Resource().ToString(), committed.front().ToString());
}

TEST(TaskProblemCollector, TerminalizedRunObserverIgnoresLateDirectDeliveries)
{
	MarkerService markers;
	OutputService output;
	const auto book = std::make_shared<CTaskMarkerGenerationBook>();
	const auto observerFactory = MakeTaskRunObserverFactory(markers, output, book);
	const auto definition = MatcherTask(L"compile", { L"$msCompile" });

	const auto older = observerFactory(1, definition);
	const auto newer = observerFactory(2, definition);
	ASSERT_NE(nullptr, older);
	ASSERT_NE(nullptr, newer);
	newer->OnTerminal(ETaskExecutionRunState::Exited, 0, {});
	older->OnTerminal(ETaskExecutionRunState::Exited, 0, {});
	EXPECT_TRUE(markers.Snapshot().Resources().empty());

	// A retained older observer that receives late bytes and a repeated
	// terminal call must not write under its already-stale generation.
	const std::string lateBytes = "C:\\ws\\stale.cpp(1,1): error C1: stale\r\n";
	older->OnOutput(std::span<const std::uint8_t>(
		reinterpret_cast<const std::uint8_t*>(lateBytes.data()), lateBytes.size()));
	older->OnTerminal(ETaskExecutionRunState::Exited, 0, {});
	EXPECT_TRUE(markers.Snapshot().Resources().empty());
}

TEST(TaskProblemCollector, RelativeMatcherWithoutWorkspaceRootFailsTypedAndPreservesMarkers)
{
	Harness harness;
	// A workspace-artifact task has no folder to resolve against.
	const auto definition = MatcherTask(L"gcc-task", { L"$gcc" }, std::nullopt);

	const auto started = harness.Execution().Start({ { "run.gcc", std::nullopt }, definition, {} });
	ASSERT_TRUE(started.Succeeded());
	harness.LastSession()->Emit("src/main.cpp:10:5: error: missing semicolon\r\n");
	harness.LastSession()->Exit(ETaskSessionExitKind::Exited, 1);

	EXPECT_TRUE(harness.Markers().Resources().empty());
	EXPECT_NE(std::string::npos, harness.TasksLog().find("MissingWorkspaceRoot"));
}

TEST(TaskProblemCollector, GccOutputResolvesRelativeToTasksFolder)
{
	Harness harness;
	const auto definition = MatcherTask(L"gcc-task", { L"$gcc" });

	const auto started = harness.Execution().Start({ { "run.gcc.relative", std::nullopt }, definition, {} });
	ASSERT_TRUE(started.Succeeded());
	harness.LastSession()->Emit("src/main.cpp:10:5: error: missing semicolon\r\n");
	harness.LastSession()->Exit(ETaskSessionExitKind::Exited, 1);

	const auto snapshot = harness.Markers();
	ASSERT_EQ(1U, snapshot.Resources().size());
	EXPECT_EQ(WindowsPath(L"C:\\ws\\src\\main.cpp").ToString(), snapshot.Resources().front().Resource().ToString());
	EXPECT_EQ("gcc", snapshot.Resources().front().Collection().Owner().Id());
}

TEST(TaskProblemCollector, CancelledAndClosedRunsStillApplyCollectedOutput)
{
	Harness harness;
	const auto definition = MatcherTask(L"compile", { L"$msCompile" });

	const auto cancelled = harness.Execution().Start({ { "run.cancelled", std::nullopt }, definition, {} });
	ASSERT_TRUE(cancelled.Succeeded());
	const auto cancelledSession = harness.LastSession();
	cancelledSession->Emit("C:\\ws\\cancelled.cpp(7,1): error C7: seen\r\n");
	ASSERT_TRUE(harness.Execution().Cancel({ { "run.cancel", std::nullopt }, *cancelled.RunId() }).Succeeded());
	EXPECT_EQ(1U, cancelledSession->CancelRequests());
	cancelledSession->Exit(ETaskSessionExitKind::Cancelled, 130);
	const auto afterCancel = harness.Markers();
	ASSERT_EQ(1U, afterCancel.Resources().size());
	EXPECT_EQ(WindowsPath(L"C:\\ws\\cancelled.cpp").ToString(), afterCancel.Resources().front().Resource().ToString());

	const auto closed = harness.Execution().Start({ { "run.closed", std::nullopt }, definition, {} });
	ASSERT_TRUE(closed.Succeeded());
	harness.LastSession()->Emit("C:\\ws\\closed.cpp(8,2): error C8: seen\r\n");
	const auto closedSession = harness.LastSession();
	ASSERT_TRUE(harness.Execution().Close({ { "run.close", std::nullopt }, *closed.RunId() }).Succeeded());
	EXPECT_EQ(1U, closedSession->CloseRequests());
	EXPECT_EQ(1U, closedSession->CloseWaits());
	const auto snapshot = harness.Markers();
	ASSERT_EQ(1U, snapshot.Resources().size());
	EXPECT_EQ(WindowsPath(L"C:\\ws\\closed.cpp").ToString(), snapshot.Resources().front().Resource().ToString());
	EXPECT_EQ(2U, snapshot.Resources().front().Collection().Owner().Generation());
}

} // namespace
} // namespace workbench::tasks
