/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "pch.h"

#include <gtest/gtest.h>

#include "workbench/tasks/TaskExecutionService.h"

#include <memory>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using workbench::tasks::ETaskExecutionKind;
using workbench::tasks::ETaskExecutionOperationReason;
using workbench::tasks::ETaskExecutionOperationStatus;
using workbench::tasks::ETaskExecutionRunState;
using workbench::tasks::ETaskExecutionSessionCloseKind;
using workbench::tasks::ETaskSessionExitKind;
using workbench::tasks::ITaskExecutionSession;
using workbench::tasks::ITaskExecutionSessionFactory;
using workbench::tasks::TaskConfigurationDefinition;
using workbench::tasks::TaskExecutionOperation;
using workbench::tasks::TaskExecutionOperationResult;
using workbench::tasks::TaskExecutionRunMutationRequest;
using workbench::tasks::TaskExecutionService;
using workbench::tasks::TaskExecutionServiceLimits;
using workbench::tasks::TaskExecutionSessionCallbacks;
using workbench::tasks::TaskExecutionSessionCloseResult;
using workbench::tasks::TaskExecutionSessionStartResult;
using workbench::tasks::TaskExecutionStartRequest;
using workbench::tasks::TaskExecutionSubscription;
using workbench::tasks::TaskSessionExit;
using workbench::tasks::TaskTerminalLaunchRequest;

static_assert(!std::is_copy_constructible_v<TaskExecutionService>);
static_assert(!std::is_copy_assignable_v<TaskExecutionService>);
static_assert(!std::is_move_constructible_v<TaskExecutionService>);
static_assert(!std::is_move_assignable_v<TaskExecutionService>);

//! An adapter can outlive the service's reference to its session. Retain
//! the callback target in tests that explicitly deliver a late host exit.
class FakeSessionState final {
public:
	FakeSessionState(TaskExecutionSessionCallbacks value, TaskExecutionSessionStartResult outcome)
		: callbacks(std::move(value)), startResult(std::move(outcome)) {}

	void Exit(ETaskSessionExitKind kind, std::uint32_t exitCode = 0, std::wstring diagnostic = {})
	{
		callbacks.exited({ kind, exitCode, std::move(diagnostic) });
	}

	void OnStart(std::function<void()> hook) { onStart = std::move(hook); }
	void OnWaitForClose(std::function<void(std::chrono::steady_clock::time_point)> hook)
	{
		onWaitForClose = std::move(hook);
	}
	void ExitOnClose(TaskSessionExit outcome) { exitOnClose.emplace(std::move(outcome)); }
	void SetCloseOutcome(TaskExecutionSessionCloseResult outcome) { closeResult = std::move(outcome); }

	[[nodiscard]] const TaskTerminalLaunchRequest* Launch() const noexcept { return launch ? &*launch : nullptr; }
	[[nodiscard]] unsigned int CancelRequests() const noexcept { return cancelRequests; }
	[[nodiscard]] unsigned int CloseRequests() const noexcept { return closeRequests; }
	[[nodiscard]] unsigned int CloseWaits() const noexcept { return closeWaits; }

private:
	friend class FakeSession;

	const TaskExecutionSessionCallbacks callbacks;
	const TaskExecutionSessionStartResult startResult;
	std::optional<TaskTerminalLaunchRequest> launch;
	unsigned int cancelRequests{};
	unsigned int closeRequests{};
	unsigned int closeWaits{};
	TaskExecutionSessionCloseResult closeResult = TaskExecutionSessionCloseResult::Closed();
	std::optional<TaskSessionExit> exitOnClose;
	std::function<void(std::chrono::steady_clock::time_point)> onWaitForClose;
	std::function<void()> onStart;
};

class FakeSession final : public ITaskExecutionSession {
public:
	explicit FakeSession(std::shared_ptr<FakeSessionState> state) : m_state(std::move(state)) {}

	TaskExecutionSessionStartResult Start(const TaskTerminalLaunchRequest& request) override
	{
		m_state->launch.emplace(request);
		if (m_state->onStart) m_state->onStart();
		return m_state->startResult;
	}
	void RequestCancel() noexcept override { ++m_state->cancelRequests; }
	void BeginClose() noexcept override
	{
		++m_state->closeRequests;
		if (m_state->exitOnClose) m_state->callbacks.exited(*m_state->exitOnClose);
	}
	TaskExecutionSessionCloseResult WaitForClose(const std::chrono::steady_clock::time_point deadline) noexcept override
	{
		++m_state->closeWaits;
		if (m_state->onWaitForClose) m_state->onWaitForClose(deadline);
		return m_state->closeResult;
	}

private:
	const std::shared_ptr<FakeSessionState> m_state;
};

class FakeFactory final : public ITaskExecutionSessionFactory {
	using Recorded = std::shared_ptr<FakeSessionState>;
public:
	std::unique_ptr<ITaskExecutionSession> Create(const TaskExecutionSessionCallbacks& callbacks) override
	{
		++m_createCount;
		if (!m_available) return {};
		auto state = std::make_shared<FakeSessionState>(callbacks, m_startResult);
		if (m_onCreate) m_onCreate(state);
		auto session = std::make_unique<FakeSession>(state);
		m_states.push_back(std::move(state));
		if (m_createExit) callbacks.exited(*m_createExit);
		return session;
	}

	void RefuseCreation() noexcept { m_available = false; }
	void OnCreate(std::function<void(const Recorded&)> hook) { m_onCreate = std::move(hook); }
	void ExitOnCreate(TaskSessionExit outcome) { m_createExit.emplace(std::move(outcome)); }
	void SetStartOutcome(TaskExecutionSessionStartResult outcome) { m_startResult = std::move(outcome); }

	[[nodiscard]] unsigned int CreateCount() const noexcept { return m_createCount; }
	[[nodiscard]] Recorded Last() const noexcept { return m_states.empty() ? nullptr : m_states.back(); }
	[[nodiscard]] const std::vector<Recorded>& Sessions() const noexcept { return m_states; }

private:
	bool m_available = true;
	TaskExecutionSessionStartResult m_startResult = TaskExecutionSessionStartResult::Success();
	std::optional<TaskSessionExit> m_createExit;
	unsigned int m_createCount{};
	std::vector<Recorded> m_states;
	std::function<void(const Recorded&)> m_onCreate;
};

class BlockingGate final {
public:
	void Enter()
	{
		std::unique_lock lock(m_mutex);
		m_entered = true;
		m_condition.notify_all();
		m_condition.wait(lock, [this] { return m_released; });
	}
	[[nodiscard]] bool WaitUntilEntered()
	{
		std::unique_lock lock(m_mutex);
		return m_condition.wait_for(lock, std::chrono::seconds(1), [this] { return m_entered; });
	}
	void Release()
	{
		std::lock_guard lock(m_mutex);
		m_released = true;
		m_condition.notify_all();
	}

private:
	std::mutex m_mutex;
	std::condition_variable m_condition;
	bool m_entered{};
	bool m_released{};
};

TaskConfigurationDefinition Runnable(const ETaskExecutionKind kind = ETaskExecutionKind::Process)
{
	TaskConfigurationDefinition::Builder task(L"compile");
	task.Command(kind, kind == ETaskExecutionKind::Shell ? L"build --fast" : L"C:\\Tools\\ninja.exe",
		{ L"-C", L"", L"out folder" });
	task.Options(L"C:\\Work\\project");
	return std::move(task).Build();
}

TaskExecutionStartRequest StartRequest(std::string operation, TaskConfigurationDefinition definition = Runnable())
{
	return { { std::move(operation), std::nullopt }, std::move(definition), { 140, 45 } };
}

TEST(TaskExecutionService, StartsProcessAndShellWithoutCommandLineConcatenation)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory);

	const auto process = service.Start(StartRequest("task.process"));
	ASSERT_EQ(ETaskExecutionOperationStatus::Started, process.Status());
	ASSERT_TRUE(process.RunId());
	ASSERT_NE(nullptr, factory->Last());
	ASSERT_TRUE(factory->Last()->Launch());
	EXPECT_EQ(ETaskExecutionKind::Process, factory->Last()->Launch()->executionKind);
	EXPECT_EQ(L"C:\\Tools\\ninja.exe", factory->Last()->Launch()->terminalLaunchOptions.ExecutablePath());
	EXPECT_EQ((std::vector<std::wstring> { L"-C", L"", L"out folder" }), factory->Last()->Launch()->terminalLaunchOptions.Arguments());
	EXPECT_EQ(L"C:\\Work\\project", factory->Last()->Launch()->terminalLaunchOptions.WorkingDirectory());
	EXPECT_EQ(140U, factory->Last()->Launch()->terminalLaunchOptions.InitialSize().Columns());
	factory->Last()->Exit(ETaskSessionExitKind::Exited, 0);

	const auto shell = service.Start(StartRequest("task.shell", Runnable(ETaskExecutionKind::Shell)));
	ASSERT_TRUE(shell.Succeeded());
	ASSERT_TRUE(factory->Last()->Launch());
	EXPECT_EQ(ETaskExecutionKind::Shell, factory->Last()->Launch()->executionKind);
	EXPECT_TRUE(factory->Last()->Launch()->terminalLaunchOptions.ExecutablePath().empty());
	EXPECT_TRUE(factory->Last()->Launch()->terminalLaunchOptions.Arguments().empty());
	EXPECT_EQ(L"build --fast", factory->Last()->Launch()->shellCommand);
	EXPECT_EQ((std::vector<std::wstring> { L"-C", L"", L"out folder" }), factory->Last()->Launch()->shellArguments);
}

TEST(TaskExecutionService, ResolvesFolderLaunchTokensAndRelativeDirectoryForBothTaskKinds)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory);
	const auto folder = platform::uri::Uri::Parse(L"file:///C:/Work/project");
	ASSERT_TRUE(folder);
	for (const auto kind : { ETaskExecutionKind::Process, ETaskExecutionKind::Shell }) {
		TaskConfigurationDefinition::Builder draft(L"compile");
		draft.BindSource(std::nullopt, *folder.Value());
		draft.Command(kind, L"${workspaceFolder}\\build.exe", { L"${workspaceFolder}:x:${workspaceFolder}", L"" });
		draft.Options(L"build\\debug", { { L"SRC", L"${workspaceFolder}\\src" } });
		const auto task = std::move(draft).Build();
		const bool shell = kind == ETaskExecutionKind::Shell;
		ASSERT_TRUE(service.Start(StartRequest(shell ? "task.shell" : "task.process", task)).Succeeded());
		ASSERT_TRUE(factory->Last()->Launch());
		const auto& launch = *factory->Last()->Launch();
		const auto& options = launch.terminalLaunchOptions;
		EXPECT_EQ(L"C:\\Work\\project\\build\\debug", options.WorkingDirectory());
		EXPECT_EQ(shell, launch.shellCommandIsPath);
		EXPECT_EQ(L"C:\\Work\\project\\build.exe", shell ? launch.shellCommand : options.ExecutablePath());
		EXPECT_EQ((std::vector<std::wstring>{ L"C:\\Work\\project:x:C:\\Work\\project", L"" }),
			shell ? launch.shellArguments : options.Arguments());
		ASSERT_EQ(1U, options.EnvironmentOverrides().size());
		EXPECT_EQ(L"SRC", options.EnvironmentOverrides().front().Name());
		EXPECT_EQ(L"C:\\Work\\project\\src", options.EnvironmentOverrides().front().Value().value_or(L""));
		factory->Last()->Exit(ETaskSessionExitKind::Exited, 0);
	}
}

TEST(TaskExecutionService, LinuxFolderExpansionPreservesPosixTokensAndEnvironmentCase)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory);
	const std::wstring root = L"/home/O'Brien \u685c/$(literal) ${kept}";
	const auto folder = platform::uri::Uri::FromComponents(L"vscode-remote", L"ssh-remote+Demo",
		root, std::nullopt, std::nullopt, true);
	const auto source = platform::uri::Uri::FromComponents(L"vscode-remote", L"ssh-remote+Demo",
		root + L"/.vscode/tasks.json", std::nullopt, std::nullopt, true);
	ASSERT_TRUE(folder);
	ASSERT_TRUE(source);
	for (auto kind : { ETaskExecutionKind::Process, ETaskExecutionKind::Shell }) {
		TaskConfigurationDefinition::Builder draft(L"compile");
		draft.BindSource(source.Value(), folder.Value(), 41, 7);
		draft.Command(kind, L"${workspaceFolder}/build script",
			{ L"", L"--root=${workspaceFolder}", L"${workspaceFolder}/src" });
		draft.Options(L"./out dir", { { L"Mode", L"${workspaceFolder}" }, { L"mode", L"another" } });
		const auto task = std::move(draft).Build();
		const bool shell = kind == ETaskExecutionKind::Shell;
		ASSERT_TRUE(service.Start(StartRequest(shell ? "linux.shell" : "linux.process", task)).Succeeded());
		ASSERT_TRUE(factory->Last() && factory->Last()->Launch());
		const auto& request = *factory->Last()->Launch();
		ASSERT_TRUE(request.remoteScope);
		EXPECT_EQ(41u, request.remoteScope->Generation());
		EXPECT_EQ(L"ssh-remote+Demo", request.remoteScope->Folder().Authority());
		const auto& options = request.terminalLaunchOptions;
		EXPECT_EQ(root + L"/out dir", options.WorkingDirectory());
		EXPECT_EQ(root + L"/build script", shell ? request.shellCommand : options.ExecutablePath());
		EXPECT_EQ(shell, request.shellCommandIsPath);
		EXPECT_EQ((std::vector<std::wstring>{ L"", L"--root=" + root, root + L"/src" }),
			shell ? request.shellArguments : options.Arguments());
		ASSERT_EQ(2u, options.EnvironmentOverrides().size());
		EXPECT_EQ(L"Mode", options.EnvironmentOverrides()[0].Name());
		EXPECT_EQ(root, options.EnvironmentOverrides()[0].Value().value_or(L""));
		EXPECT_EQ(L"mode", options.EnvironmentOverrides()[1].Name());
		EXPECT_EQ(L"another", options.EnvironmentOverrides()[1].Value().value_or(L""));
		factory->Last()->Exit(ETaskSessionExitKind::Exited);
	}
}

TEST(TaskExecutionService, LinuxAuthoritySourceAndDirectoryAreValidatedBeforeReservingARun)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory);
	const auto folder = platform::uri::Uri::Parse(L"vscode-remote://wsl+Demo/home/Repo").ToOptional();
	const auto source = platform::uri::Uri::Parse(L"vscode-remote://wsl+Demo/home/Repo/.vscode/tasks.json").ToOptional();
	ASSERT_TRUE(folder && source);
	TaskConfigurationDefinition::Builder base(L"compile");
	base.BindSource(source, folder, 6);
	base.Command(ETaskExecutionKind::Shell, L"${workspaceFolder}/build");
	const auto reject = [&](TaskConfigurationDefinition::Builder draft) {
		EXPECT_EQ(ETaskExecutionOperationReason::UnsupportedTask,
			service.Start(StartRequest("linux.invalid", std::move(draft).Build())).Reason());
	};
	for (const auto* invalid : { L"vscode-remote://wsl+demo/home/Repo/.vscode/tasks.json",
		L"vscode-remote://ssh-remote+Demo/home/Repo/.vscode/tasks.json",
		L"vscode-remote://wsl+Demo/home/repo/.vscode/tasks.json",
		L"vscode-remote://wsl+Demo/home/Repo/.vscode/tasks.json?alias",
		L"vscode-remote://wsl+Demo/home/Repo/other.json", L"file:///C:/work/.vscode/tasks.json" }) {
		auto task = base;
		const auto invalidSource = platform::uri::Uri::Parse(invalid).ToOptional();
		ASSERT_TRUE(invalidSource);
		task.BindSource(invalidSource, folder, 6);
		reject(std::move(task));
	}
	for (const auto* invalid : { L"../outside", L"/home/Repository", L"C:\\local", L"${input:other}" }) {
		auto task = base;
		task.Options(invalid);
		reject(std::move(task));
	}
	auto stale = base;
	stale.BindSource(source, folder, 0);
	reject(std::move(stale));
	auto missingFolder = base;
	missingFolder.BindSource(source, std::nullopt, 6);
	reject(std::move(missingFolder));
	auto missingSource = base;
	missingSource.BindSource(std::nullopt, folder, 6);
	reject(std::move(missingSource));
	for (const auto* command : { L"echo ${workspaceFolder}", L"${workspaceFolder}\\build.exe" }) {
		auto task = base;
		task.Command(ETaskExecutionKind::Shell, command);
		reject(std::move(task));
	}
	auto invalidOptions = base;
	invalidOptions.Options(std::nullopt, { { L"ENV", L"${env:HOME}" } });
	reject(std::move(invalidOptions));
	EXPECT_EQ(0u, factory->CreateCount());
	EXPECT_TRUE(service.Snapshot().runs.empty());
}

TEST(TaskExecutionService, LinuxRootUsesOneSeparatorAndReplayIncludesTheConnectionEpoch)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory);
	const auto folder = platform::uri::Uri::Parse(L"vscode-remote://wsl+Ubuntu/").ToOptional();
	const auto source = platform::uri::Uri::Parse(L"vscode-remote://wsl+Ubuntu/.vscode/tasks.json").ToOptional();
	const auto atRevision = [&](std::uint64_t generation, std::uint64_t revision) {
		TaskConfigurationDefinition::Builder draft(L"compile");
		draft.BindSource(source, folder, generation, revision);
		draft.Command(ETaskExecutionKind::Process, L"${workspaceFolder}/usr/bin/printf", { L"${workspaceFolder}" });
		return std::move(draft).Build();
	};
	const auto task = atRevision(11, 4);
	ASSERT_TRUE(service.Start(StartRequest("linux.root", task)).Succeeded());
	ASSERT_TRUE(factory->Last() && factory->Last()->Launch());
	const auto& options = factory->Last()->Launch()->terminalLaunchOptions;
	EXPECT_EQ(L"/usr/bin/printf", options.ExecutablePath());
	EXPECT_EQ(L"/", options.WorkingDirectory());
	EXPECT_EQ((std::vector<std::wstring>{ L"/" }), options.Arguments());
	EXPECT_EQ(ETaskExecutionOperationStatus::Replayed, service.Start(StartRequest("linux.root", task)).Status());
	EXPECT_EQ(ETaskExecutionOperationReason::OperationIdConflict, service.Start(StartRequest("linux.root", atRevision(12, 4))).Reason());
	EXPECT_EQ(ETaskExecutionOperationReason::OperationIdConflict, service.Start(StartRequest("linux.root", atRevision(11, 5))).Reason());
	EXPECT_EQ(1u, factory->CreateCount());
	factory->Last()->Exit(ETaskSessionExitKind::Exited);
}

TEST(TaskExecutionService, RejectsUnresolvedOrOversizedLaunchDataBeforeReservingARun)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory);
	TaskConfigurationDefinition::Builder base(Runnable());
	base.Options(L"${workspaceFolder}");
	const auto reject = [&](std::string operation, TaskConfigurationDefinition::Builder task) {
		EXPECT_EQ(ETaskExecutionOperationReason::UnsupportedTask,
			service.Start(StartRequest(std::move(operation), std::move(task).Build())).Reason());
	};
	reject("folder.absent", base);
	const auto folder = platform::uri::Uri::Parse(L"file:///C:/Work/long-workspace-directory");
	ASSERT_TRUE(folder);
	base.BindSource(std::nullopt, *folder.Value());
	auto unknown = base;
	unknown.Options(L"${workspaceFolder}", { { L"VALUE", L"${input:unsupported}" } });
	reject("variable.unknown", std::move(unknown));
	auto oversized = base;
	oversized.Command(ETaskExecutionKind::Process, Runnable().Command(),
		{ std::wstring(4075, L'x') + L"${workspaceFolder}" });
	reject("variable.oversize", std::move(oversized));
	base.Command(ETaskExecutionKind::Shell, L"echo ${workspaceFolder}");
	reject("shell.source", std::move(base));
	EXPECT_EQ(0U, factory->CreateCount());
	EXPECT_TRUE(service.Snapshot().runs.empty());
}

TEST(TaskExecutionService, RejectsUnsupportedAndInvalidDefinitionsBeforeFactoryCreation)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory);
	TaskConfigurationDefinition::Builder unsupported(Runnable());
	unsupported.MarkBackground();
	const auto rejectedUnsupported = service.Start(StartRequest("task.unsupported", std::move(unsupported).Build()));
	EXPECT_EQ(ETaskExecutionOperationStatus::Rejected, rejectedUnsupported.Status());
	EXPECT_EQ(ETaskExecutionOperationReason::UnsupportedTask, rejectedUnsupported.Reason());

	TaskConfigurationDefinition::Builder invalid(Runnable());
	invalid.Command(ETaskExecutionKind::Process, {}, Runnable().Arguments());
	const auto rejectedInvalid = service.Start(StartRequest("task.invalid", std::move(invalid).Build()));
	EXPECT_EQ(ETaskExecutionOperationReason::InvalidTask, rejectedInvalid.Reason());
	EXPECT_EQ(0U, factory->CreateCount());
}

TEST(TaskExecutionService, ReplaysExactStartAndFencesConflictingOperationIdentity)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory);
	const auto first = service.Start(StartRequest("task.one"));
	ASSERT_TRUE(first.RunId());
	const auto replay = service.Start(StartRequest("task.one"));
	EXPECT_EQ(ETaskExecutionOperationStatus::Replayed, replay.Status());
	EXPECT_EQ(first.RunId(), replay.RunId());
	EXPECT_EQ(1U, factory->CreateCount());

	const auto same = Runnable();
	TaskConfigurationDefinition::Builder changed(same);
	changed.Command(same.ExecutionKind(), L"C:\\Tools\\different.exe", same.Arguments());
	const auto conflict = service.Start(StartRequest("task.one", std::move(changed).Build()));
	EXPECT_EQ(ETaskExecutionOperationStatus::Conflict, conflict.Status());
	EXPECT_EQ(ETaskExecutionOperationReason::OperationIdConflict, conflict.Reason());
	TaskConfigurationDefinition::Builder environment(same);
	environment.Options(same.WorkingDirectory(), { { L"MODE", L"debug" } });
	EXPECT_EQ(ETaskExecutionOperationReason::OperationIdConflict,
		service.Start(StartRequest("task.one", std::move(environment).Build())).Reason());
	const auto folder = platform::uri::Uri::Parse(L"file:///C:/other");
	ASSERT_TRUE(folder);
	TaskConfigurationDefinition::Builder location(same);
	location.BindSource(std::nullopt, *folder.Value());
	EXPECT_EQ(ETaskExecutionOperationReason::OperationIdConflict,
		service.Start(StartRequest("task.one", std::move(location).Build())).Reason());
	EXPECT_EQ(1U, factory->CreateCount());
}

TEST(TaskExecutionService, EnforcesActiveLimitAndCancellationReleasesCapacityOnTerminalCallback)
{
	const TaskExecutionServiceLimits requested{ 0, 0, 0, 0, 0, std::chrono::milliseconds(-1) };
	const auto effective = requested.Effective();
	EXPECT_EQ(0U, requested.maximumActiveRuns);
	EXPECT_EQ(1U, effective.maximumActiveRuns);
	EXPECT_EQ(1U, effective.maximumRetainedRuns);
	EXPECT_EQ(1U, effective.maximumSubscriptions);
	EXPECT_EQ(1U, effective.maximumRememberedOperations);
	EXPECT_EQ(1U, effective.maximumPendingNotifications);
	EXPECT_EQ(std::chrono::milliseconds::zero(), effective.sessionCloseTimeout);
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory, TaskExecutionServiceLimits { 1, 8, 8, 8, 8, std::chrono::seconds(1) });
	const auto first = service.Start(StartRequest("task.first"));
	ASSERT_TRUE(first.RunId());
	const auto firstSession = factory->Last();
	const auto limited = service.Start(StartRequest("task.second"));
	EXPECT_EQ(ETaskExecutionOperationReason::MaximumActiveRuns, limited.Reason());

	ASSERT_TRUE(service.Cancel({ { "task.cancel", std::nullopt }, *first.RunId() }).Succeeded());
	EXPECT_EQ(1U, firstSession->CancelRequests());
	EXPECT_EQ(ETaskExecutionRunState::Cancelling, service.Snapshot().runs.front().state);
	firstSession->Exit(ETaskSessionExitKind::Cancelled, 9, L"cancelled");
	EXPECT_EQ(ETaskExecutionRunState::Cancelled, service.Snapshot().runs.front().state);
	EXPECT_TRUE(service.Start(StartRequest("task.third")).Succeeded());
}

TEST(TaskExecutionService, ReportsStartFailureExitAndCloseWithExplicitTerminalStates)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory);
	const auto start = service.Start(StartRequest("task.fail"));
	ASSERT_TRUE(start.RunId());
	factory->Last()->Exit(ETaskSessionExitKind::Failed, 17, L"adapter failed");
	ASSERT_EQ(ETaskExecutionRunState::Failed, service.Snapshot().runs.front().state);
	EXPECT_EQ(17U, service.Snapshot().runs.front().exitCode);

	const auto second = service.Start(StartRequest("task.close"));
	ASSERT_TRUE(second.RunId());
	const auto secondSession = factory->Last();
	EXPECT_TRUE(service.Close({ { "task.close.operation", std::nullopt }, *second.RunId() }).Succeeded());
	EXPECT_EQ(1U, secondSession->CloseRequests());
	const auto snapshot = service.Snapshot();
	ASSERT_EQ(2U, snapshot.runs.size());
	EXPECT_EQ(ETaskExecutionRunState::Closed, snapshot.runs[1].state);
	EXPECT_EQ(1U, secondSession->CloseWaits());
}

TEST(TaskExecutionService, CloseSurfacesTimeoutAndHostFailureInsteadOfClaimingTerminalSuccess)
{
	auto timeoutFactory = std::make_shared<FakeFactory>();
	TaskExecutionService timeoutService(timeoutFactory, TaskExecutionServiceLimits { 16, 16, 16, 16, 16, std::chrono::milliseconds(5) });
	const auto timeoutStart = timeoutService.Start(StartRequest("task.close.timeout"));
	ASSERT_TRUE(timeoutStart.RunId());
	timeoutFactory->Last()->SetCloseOutcome(TaskExecutionSessionCloseResult::TimedOut(L"close deadline elapsed"));
	const auto timedOut = timeoutService.Close({ { "task.close.timeout.operation", std::nullopt }, *timeoutStart.RunId() });
	EXPECT_EQ(ETaskExecutionOperationStatus::Rejected, timedOut.Status());
	EXPECT_EQ(ETaskExecutionOperationReason::SessionCloseTimedOut, timedOut.Reason());
	EXPECT_EQ(ETaskExecutionRunState::Failed, timeoutService.Snapshot().runs.front().state);
	EXPECT_EQ(L"close deadline elapsed", timeoutService.Snapshot().runs.front().diagnostic);

	auto hostFactory = std::make_shared<FakeFactory>();
	TaskExecutionService hostService(hostFactory);
	const auto hostStart = hostService.Start(StartRequest("task.close.host.failure"));
	ASSERT_TRUE(hostStart.RunId());
	hostFactory->Last()->SetCloseOutcome(TaskExecutionSessionCloseResult::HostFailure(1722, L"terminal host disconnected"));
	const auto hostFailure = hostService.Close({ { "task.close.host.failure.operation", std::nullopt }, *hostStart.RunId() });
	EXPECT_EQ(ETaskExecutionOperationStatus::Rejected, hostFailure.Status());
	EXPECT_EQ(ETaskExecutionOperationReason::SessionCloseHostFailure, hostFailure.Reason());
	EXPECT_EQ(1722U, hostFailure.ErrorCode());
	EXPECT_EQ(L"terminal host disconnected", hostService.Snapshot().runs.front().diagnostic);
}

TEST(TaskExecutionService, StopFansOutBeforeWaitAndSharesOneAbsoluteDeadline)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory, TaskExecutionServiceLimits { 16, 16, 16, 16, 16, std::chrono::seconds(1) });
	ASSERT_TRUE(service.Start(StartRequest("task.stop.one")).RunId());
	ASSERT_TRUE(service.Start(StartRequest("task.stop.two")).RunId());
	ASSERT_EQ(2U, factory->Sessions().size());
	std::optional<std::chrono::steady_clock::time_point> firstDeadline;
	factory->Sessions()[0]->OnWaitForClose([&](const auto deadline) {
		EXPECT_EQ(1U, factory->Sessions()[1]->CloseRequests()) << "Stop must begin every close before its first wait";
		firstDeadline = deadline;
	});
	factory->Sessions()[1]->OnWaitForClose([&](const auto deadline) {
		ASSERT_TRUE(firstDeadline);
		EXPECT_EQ(*firstDeadline, deadline) << "every stop wait must share one deadline";
	});

	EXPECT_TRUE(service.Stop().Succeeded());
	for (const auto& state : factory->Sessions()) {
		EXPECT_EQ(1U, state->CloseRequests());
		EXPECT_EQ(1U, state->CloseWaits());
	}
	const auto snapshot = service.Snapshot();
	EXPECT_TRUE(snapshot.stopped);
	ASSERT_EQ(2U, snapshot.runs.size());
	EXPECT_EQ(ETaskExecutionRunState::Closed, snapshot.runs[0].state);
	EXPECT_EQ(ETaskExecutionRunState::Closed, snapshot.runs[1].state);
}

TEST(TaskExecutionService, StopRejectsWhenAJoinedSessionTimesOut)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory, TaskExecutionServiceLimits { 16, 16, 16, 16, 16, std::chrono::milliseconds(5) });
	ASSERT_TRUE(service.Start(StartRequest("task.stop.timeout")).RunId());
	factory->Last()->SetCloseOutcome(TaskExecutionSessionCloseResult::TimedOut(L"shutdown join timed out"));

	const auto stopped = service.Stop();
	EXPECT_EQ(ETaskExecutionOperationStatus::Rejected, stopped.Status());
	EXPECT_EQ(ETaskExecutionOperationReason::SessionCloseTimedOut, stopped.Reason());
	EXPECT_TRUE(service.Snapshot().stopped);
	ASSERT_EQ(1U, service.Snapshot().runs.size());
	EXPECT_EQ(ETaskExecutionRunState::Failed, service.Snapshot().runs.front().state);
	EXPECT_EQ(L"shutdown join timed out", service.Snapshot().runs.front().diagnostic);
}

TEST(TaskExecutionService, StopWaitsForBlockedFactoryOwnershipBeforeReturning)
{
	auto factory = std::make_shared<FakeFactory>();
	BlockingGate factoryGate;
	factory->OnCreate([&factoryGate](const auto&) { factoryGate.Enter(); });
	TaskExecutionService service(factory, TaskExecutionServiceLimits { 16, 16, 16, 16, 16, std::chrono::seconds(1) });
	auto startFuture = std::async(std::launch::async, [&] { return service.Start(StartRequest("task.stop.blocked.factory")); });
	if (!factoryGate.WaitUntilEntered()) {
		factoryGate.Release();
		(void)startFuture.get();
		FAIL() << "factory did not enter the deterministic blocking point";
		return;
	}
	auto stopFuture = std::async(std::launch::async, [&] { return service.Stop(); });
	EXPECT_EQ(std::future_status::timeout, stopFuture.wait_for(std::chrono::milliseconds(25)));
	factoryGate.Release();
	EXPECT_TRUE(stopFuture.get().Succeeded());
	EXPECT_EQ(ETaskExecutionOperationStatus::Stopped, startFuture.get().Status());
	ASSERT_NE(nullptr, factory->Last());
	EXPECT_EQ(1U, factory->Last()->CloseRequests());
	EXPECT_EQ(1U, factory->Last()->CloseWaits());
	EXPECT_TRUE(service.Snapshot().stopped);
	EXPECT_EQ(ETaskExecutionRunState::Closed, service.Snapshot().runs.front().state);
}

TEST(TaskExecutionService, StopWaitsForBlockedSessionStartAndClosesItsPublishedSession)
{
	auto factory = std::make_shared<FakeFactory>();
	BlockingGate startGate;
	factory->OnCreate([&startGate](const auto& state) {
		state->OnStart([&startGate] { startGate.Enter(); });
	});
	TaskExecutionService service(factory, TaskExecutionServiceLimits { 16, 16, 16, 16, 16, std::chrono::seconds(1) });
	auto startFuture = std::async(std::launch::async, [&] { return service.Start(StartRequest("task.stop.blocked.start")); });
	if (!startGate.WaitUntilEntered()) {
		startGate.Release();
		(void)startFuture.get();
		FAIL() << "session Start did not enter the deterministic blocking point";
		return;
	}
	auto stopFuture = std::async(std::launch::async, [&] { return service.Stop(); });
	EXPECT_EQ(std::future_status::timeout, stopFuture.wait_for(std::chrono::milliseconds(25)));
	startGate.Release();
	EXPECT_TRUE(stopFuture.get().Succeeded());
	EXPECT_TRUE(startFuture.get().Succeeded());
	ASSERT_NE(nullptr, factory->Last());
	EXPECT_EQ(1U, factory->Last()->CloseRequests());
	EXPECT_EQ(1U, factory->Last()->CloseWaits());
	EXPECT_EQ(ETaskExecutionRunState::Closed, service.Snapshot().runs.front().state);
}

TEST(TaskExecutionService, ConcurrentStopsJoinTheSameCompletionAndListenerReentryIsDeferred)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory, TaskExecutionServiceLimits { 16, 16, 16, 16, 16, std::chrono::seconds(1) });
	ASSERT_TRUE(service.Start(StartRequest("task.stop.concurrent")).RunId());
	BlockingGate closeGate;
	factory->Last()->OnWaitForClose([&closeGate](const auto) { closeGate.Enter(); });
	std::optional<TaskExecutionOperationResult> reentrant;
	const auto subscription = service.Observe([&](const auto& change) {
		if (change.state == ETaskExecutionRunState::Closing) reentrant = service.Stop();
	});
	ASSERT_TRUE(subscription);

	auto firstStop = std::async(std::launch::async, [&] { return service.Stop(); });
	if (!closeGate.WaitUntilEntered()) {
		closeGate.Release();
		(void)firstStop.get();
		FAIL() << "first Stop did not reach the deterministic close wait";
		return;
	}
	auto secondStop = std::async(std::launch::async, [&] { return service.Stop(); });
	EXPECT_EQ(std::future_status::timeout, secondStop.wait_for(std::chrono::milliseconds(25)));
	closeGate.Release();
	const auto first = firstStop.get();
	const auto second = secondStop.get();
	EXPECT_EQ(first.Status(), second.Status());
	EXPECT_EQ(first.Reason(), second.Reason());
	EXPECT_EQ(first.Revision(), second.Revision());
	ASSERT_TRUE(reentrant);
	EXPECT_EQ(ETaskExecutionOperationStatus::Deferred, reentrant->Status());
	EXPECT_EQ(ETaskExecutionOperationReason::StopInProgress, reentrant->Reason());
}

TEST(TaskExecutionService, ActiveNotificationCallbackDefersStopUntilDispatcherReturns)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory);
	std::optional<TaskExecutionOperationResult> callbackResult;
	const auto subscription = service.Observe([&](const auto& change) {
		if (change.state == ETaskExecutionRunState::Starting) callbackResult = service.Stop();
	});
	ASSERT_TRUE(subscription);

	const auto started = service.Start(StartRequest("task.stop.from.active.callback"));
	EXPECT_TRUE(started.Succeeded() || started.Status() == ETaskExecutionOperationStatus::Stopped);
	ASSERT_TRUE(callbackResult);
	EXPECT_EQ(ETaskExecutionOperationStatus::Deferred, callbackResult->Status());
	EXPECT_EQ(ETaskExecutionOperationReason::StopInProgress, callbackResult->Reason());
	EXPECT_TRUE(service.Snapshot().stopped);
	ASSERT_NE(nullptr, factory->Last());
	EXPECT_EQ(1U, factory->Last()->CloseRequests());
	EXPECT_EQ(1U, factory->Last()->CloseWaits());
}

TEST(TaskExecutionService, CancelNotificationCallbackDefersStopUntilCancellationDispatchCompletes)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory);
	const auto started = service.Start(StartRequest("task.stop.from.cancel.callback"));
	ASSERT_TRUE(started.RunId());
	const auto state = factory->Last();
	std::optional<TaskExecutionOperationResult> callbackResult;
	const auto subscription = service.Observe([&](const auto& change) {
		if (change.state == ETaskExecutionRunState::Cancelling) callbackResult = service.Stop();
	});
	ASSERT_TRUE(subscription);

	EXPECT_TRUE(service.Cancel({ { "task.stop.from.cancel", std::nullopt }, *started.RunId() }).Succeeded());
	ASSERT_TRUE(callbackResult);
	EXPECT_EQ(ETaskExecutionOperationStatus::Deferred, callbackResult->Status());
	EXPECT_EQ(ETaskExecutionOperationReason::StopInProgress, callbackResult->Reason());
	EXPECT_EQ(1U, state->CancelRequests());
	EXPECT_TRUE(service.Snapshot().stopped);
	EXPECT_EQ(1U, state->CloseRequests());
	EXPECT_EQ(1U, state->CloseWaits());
}

TEST(TaskExecutionService, CloseNotificationCallbackDefersStopUntilCloseTerminalizes)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory);
	const auto started = service.Start(StartRequest("task.stop.from.close.callback"));
	ASSERT_TRUE(started.RunId());
	const auto state = factory->Last();
	std::optional<TaskExecutionOperationResult> callbackResult;
	const auto subscription = service.Observe([&](const auto& change) {
		if (change.state == ETaskExecutionRunState::Closing) callbackResult = service.Stop();
	});
	ASSERT_TRUE(subscription);

	EXPECT_TRUE(service.Close({ { "task.stop.from.close", std::nullopt }, *started.RunId() }).Succeeded());
	ASSERT_TRUE(callbackResult);
	EXPECT_EQ(ETaskExecutionOperationStatus::Deferred, callbackResult->Status());
	EXPECT_EQ(ETaskExecutionOperationReason::StopInProgress, callbackResult->Reason());
	EXPECT_TRUE(service.Snapshot().stopped);
	EXPECT_EQ(1U, state->CloseRequests());
	EXPECT_EQ(1U, state->CloseWaits());
	EXPECT_EQ(ETaskExecutionRunState::Closed, service.Snapshot().runs.front().state);
}

TEST(TaskExecutionService, SessionCompletionNotificationCallbackDefersStopUntilCompletionDispatchCompletes)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory);
	const auto started = service.Start(StartRequest("task.stop.from.completion.callback"));
	ASSERT_TRUE(started.RunId());
	const auto state = factory->Last();
	std::optional<TaskExecutionOperationResult> callbackResult;
	const auto subscription = service.Observe([&](const auto& change) {
		if (change.state == ETaskExecutionRunState::Exited) callbackResult = service.Stop();
	});
	ASSERT_TRUE(subscription);

	state->Exit(ETaskSessionExitKind::Exited, 0, L"completed");
	ASSERT_TRUE(callbackResult);
	EXPECT_EQ(ETaskExecutionOperationStatus::Deferred, callbackResult->Status());
	EXPECT_EQ(ETaskExecutionOperationReason::StopInProgress, callbackResult->Reason());
	EXPECT_TRUE(service.Snapshot().stopped);
	EXPECT_EQ(0U, state->CloseRequests()) << "the completion callback already guarantees host quiescence";
	EXPECT_EQ(ETaskExecutionRunState::Exited, service.Snapshot().runs.front().state);
}

TEST(TaskExecutionService, CallbackRacingCloseOwnsTheObservedTerminalOutcome)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory);
	const auto started = service.Start(StartRequest("task.close.race"));
	ASSERT_TRUE(started.RunId());
	factory->Last()->ExitOnClose({ ETaskSessionExitKind::Exited, 0, L"exited while close was requested" });

	const auto closed = service.Close({ { "task.close.race.operation", std::nullopt }, *started.RunId() });
	EXPECT_TRUE(closed.Succeeded());
	EXPECT_EQ(1U, factory->Last()->CloseRequests());
	EXPECT_EQ(1U, factory->Last()->CloseWaits());
	ASSERT_EQ(1U, service.Snapshot().runs.size());
	EXPECT_EQ(ETaskExecutionRunState::Exited, service.Snapshot().runs.front().state);
}

TEST(TaskExecutionService, FactoryAndSessionStartFailuresAreTerminalAndNeverReportSuccess)
{
	auto missingFactory = std::make_shared<FakeFactory>();
	missingFactory->RefuseCreation();
	TaskExecutionService missingService(missingFactory);
	const auto missing = missingService.Start(StartRequest("task.missing.factory"));
	EXPECT_EQ(ETaskExecutionOperationStatus::Rejected, missing.Status());
	EXPECT_EQ(ETaskExecutionOperationReason::FactoryUnavailable, missing.Reason());
	EXPECT_FALSE(missing.Succeeded());
	EXPECT_FALSE(missing.Diagnostic().empty());
	ASSERT_EQ(1U, missingService.Snapshot().runs.size());
	EXPECT_EQ(ETaskExecutionRunState::Failed, missingService.Snapshot().runs.front().state);

	auto failingFactory = std::make_shared<FakeFactory>();
	failingFactory->SetStartOutcome(TaskExecutionSessionStartResult::Failure(31, L"spawn denied"));
	TaskExecutionService failingService(failingFactory);
	std::optional<TaskExecutionOperationResult> replayDuringFailure;
	const auto subscription = failingService.Observe([&](const auto& change) {
		if (change.state == ETaskExecutionRunState::Failed) {
			replayDuringFailure = failingService.Start(StartRequest("task.start.failure"));
		}
	});
	ASSERT_TRUE(subscription);
	const auto failed = failingService.Start(StartRequest("task.start.failure"));
	EXPECT_EQ(ETaskExecutionOperationStatus::Rejected, failed.Status());
	EXPECT_EQ(ETaskExecutionOperationReason::SessionStartFailed, failed.Reason());
	EXPECT_FALSE(failed.Succeeded());
	ASSERT_EQ(1U, failingService.Snapshot().runs.size());
	EXPECT_EQ(ETaskExecutionRunState::Failed, failingService.Snapshot().runs.front().state);
	EXPECT_EQ(L"spawn denied", failed.Diagnostic());
	EXPECT_FALSE(failed.TerminalId().IsValid());
	ASSERT_TRUE(replayDuringFailure);
	EXPECT_EQ(ETaskExecutionOperationStatus::Replayed, replayDuringFailure->Status());
	EXPECT_EQ(failed.Reason(), replayDuringFailure->Reason());
	EXPECT_EQ(failed.Diagnostic(), replayDuringFailure->Diagnostic());
	EXPECT_FALSE(replayDuringFailure->Succeeded());
	EXPECT_EQ(1U, failingFactory->CreateCount());

	auto throwing = std::make_shared<FakeFactory>();
	throwing->OnCreate([](const auto& state) {
		state->OnStart([] { throw std::runtime_error("partial host startup"); });
	});
	TaskExecutionService interrupted(throwing, { .maximumActiveRuns = 1 });
	const auto exception = interrupted.Start(StartRequest("task.start.exception"));
	EXPECT_EQ(ETaskExecutionOperationReason::SessionStartFailed, exception.Reason());
	EXPECT_FALSE(exception.Diagnostic().empty());
	ASSERT_TRUE(throwing->Last());
	EXPECT_EQ(1U, throwing->Last()->CloseRequests());
	EXPECT_EQ(1U, throwing->Last()->CloseWaits());
	throwing->Last()->Exit(ETaskSessionExitKind::Exited);
	EXPECT_EQ(ETaskExecutionRunState::Failed, interrupted.Snapshot().runs.front().state);
	const auto replay = interrupted.Start(StartRequest("task.start.exception"));
	EXPECT_EQ(ETaskExecutionOperationStatus::Replayed, replay.Status());
	EXPECT_EQ(exception.Diagnostic(), replay.Diagnostic());
	EXPECT_EQ(1U, throwing->CreateCount());
	throwing->OnCreate([](const auto&) { throw std::runtime_error("factory"); });
	EXPECT_EQ(ETaskExecutionOperationReason::FactoryUnavailable,
		interrupted.Start(StartRequest("task.factory.exception")).Reason());
	throwing->OnCreate({});
	EXPECT_TRUE(interrupted.Start(StartRequest("task.recovered")).Succeeded());
}

TEST(TaskExecutionService, SynchronousFactoryCallbackAndEarlyCloseNeverStartReturnedSession)
{
	auto completedFactory = std::make_shared<FakeFactory>();
	completedFactory->ExitOnCreate({ ETaskSessionExitKind::Exited, 0, L"factory completed" });
	TaskExecutionService completedService(completedFactory);
	EXPECT_TRUE(completedService.Start(StartRequest("task.factory.completes")).Succeeded());
	ASSERT_NE(nullptr, completedFactory->Last());
	EXPECT_FALSE(completedFactory->Last()->Launch());
	EXPECT_EQ(1U, completedFactory->Last()->CloseRequests());
	EXPECT_EQ(ETaskExecutionRunState::Exited, completedService.Snapshot().runs.front().state);

	auto closingFactory = std::make_shared<FakeFactory>();
	TaskExecutionService closingService(closingFactory);
	const auto subscription = closingService.Observe([&closingService](const auto& change) {
		if (change.state == ETaskExecutionRunState::Starting) {
			EXPECT_TRUE(closingService.Close({ { "task.early.close", std::nullopt }, change.runId }).Succeeded());
		}
	});
	ASSERT_TRUE(subscription);
	EXPECT_TRUE(closingService.Start(StartRequest("task.closed.before.create")).Succeeded());
	ASSERT_NE(nullptr, closingFactory->Last());
	EXPECT_FALSE(closingFactory->Last()->Launch());
	EXPECT_EQ(1U, closingFactory->Last()->CloseRequests());
	EXPECT_EQ(ETaskExecutionRunState::Closed, closingService.Snapshot().runs.front().state);
}

TEST(TaskExecutionService, ContainsListenerFailuresAndAllowsReentrantCancellationBeforeSessionStart)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionService service(factory, { .maximumSubscriptions = 3 });
	const auto faulting = service.Observe([](const auto&) { throw std::runtime_error("listener"); });
	ASSERT_TRUE(faulting);
	std::vector<ETaskExecutionRunState> observed;
	TaskExecutionSubscription acquired;
	const auto cancelling = service.Observe([&](const auto& change) {
		if (change.state == ETaskExecutionRunState::Starting) {
			acquired.reset();
			EXPECT_FALSE(service.Snapshot().runs.empty());
			EXPECT_EQ(ETaskExecutionOperationStatus::Replayed, service.Start(StartRequest("task.reentrant")).Status());
			EXPECT_TRUE(service.Cancel({ { "task.reentrant.cancel", std::nullopt }, change.runId }).Succeeded());
		}
	});
	ASSERT_TRUE(cancelling);
	acquired = service.Observe([&](const auto& change) { observed.push_back(change.state); });
	ASSERT_TRUE(acquired);
	EXPECT_FALSE(service.Observe([](const auto&) {}));

	const auto started = service.Start(StartRequest("task.reentrant"));
	ASSERT_TRUE(started.RunId());
	// Starting had acquired the whole batch, cancellation was queued after release.
	EXPECT_EQ((std::vector{ ETaskExecutionRunState::Starting }), observed);
	EXPECT_FALSE(acquired);
	ASSERT_NE(nullptr, factory->Last());
	EXPECT_EQ(1U, factory->CreateCount());
	EXPECT_FALSE(factory->Last()->Launch());
	EXPECT_EQ(1U, factory->Last()->CloseRequests());
	ASSERT_EQ(1U, service.Snapshot().runs.size());
	EXPECT_EQ(ETaskExecutionRunState::Cancelled, service.Snapshot().runs.front().state);
}

TEST(TaskExecutionService, StopClosesAllOwnedSessionsRejectsLaterWorkAndAllowsNoNewSubscriptions)
{
	auto factory = std::make_shared<FakeFactory>();
	TaskExecutionSubscription retained;
	TaskExecutionService service(factory);
	EXPECT_FALSE(service.Observe({}));
	const auto started = service.Start(StartRequest("task.stop"));
	ASSERT_TRUE(started.RunId());
	const auto session = factory->Last();
	// A failed copy drops the entire advisory batch. Reentry from that copy
	// must have access to the already committed model without blocking Stop.
	class FailingCopy final {
	public:
		explicit FailingCopy(TaskExecutionService& owner) : m_owner(owner) {}
		FailingCopy(FailingCopy&&) noexcept = default;
		FailingCopy(const FailingCopy& other) : m_owner(other.m_owner)
		{
			EXPECT_TRUE(m_owner.Snapshot().stopped);
			throw std::runtime_error("listener copy");
		}
		void operator()(const workbench::tasks::TaskExecutionServiceChange&) const { ADD_FAILURE(); }
	private:
		TaskExecutionService& m_owner;
	};
	const auto sibling = service.Observe([](const auto&) { ADD_FAILURE() << "partially copied batch"; });
	ASSERT_TRUE(sibling);
	retained = service.Observe(FailingCopy(service));
	ASSERT_TRUE(retained);
	EXPECT_TRUE(service.Stop().Succeeded());
	EXPECT_EQ(2U, service.Snapshot().droppedNotificationCount);
	EXPECT_EQ(1U, session->CloseRequests());
	EXPECT_TRUE(service.Snapshot().stopped);
	EXPECT_EQ(ETaskExecutionRunState::Closed, service.Snapshot().runs.front().state);
	EXPECT_EQ(ETaskExecutionOperationStatus::Stopped, service.Start(StartRequest("task.after.stop")).Status());
	EXPECT_FALSE(service.Observe([](const auto&) {}));
	session->Exit(ETaskSessionExitKind::Exited, 0);
	EXPECT_EQ(ETaskExecutionRunState::Closed, service.Snapshot().runs.front().state);
}

} // namespace
