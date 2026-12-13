/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "pch.h"

#include <gtest/gtest.h>

#include "terminal/DefaultTerminalLaunchProfileService.h"
#include "terminal/runtime/TerminalRuntimeService.h"
#include "terminal/window/CTerminalTool.h"
#include "terminal/window/TerminalTabManager.h"
#include "workbench/commands/CommandArgumentsJson.h"
#include "workbench/output/OutputService.h"
#include "workbench/tasks/RuntimeTaskTerminalSessionFactory.h"
#include "workbench/tasks/TaskProblemCollector.h"
#include "workbench/tasks/TaskTerminalSessionFactory.h"

#include <chrono>
#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace {

using workbench::tasks::CTaskTerminalSessionFactory;
using workbench::tasks::ETaskExecutionKind;
using workbench::tasks::ETaskSessionExitKind;
using workbench::tasks::ITaskExecutionSession;
using workbench::tasks::ITaskShellLaunchPolicy;
using workbench::tasks::PowerShellTaskShellLaunchPolicy;
using workbench::tasks::TaskExecutionSessionCallbacks;
using workbench::tasks::TaskShellLaunchResult;
using workbench::tasks::TaskTerminalLaunchRequest;
using workbench::tasks::TerminalSessionCreator;

struct RecordingBackendState final {
	std::mutex mutex;
	std::condition_variable readable;
	bool holdOutput{};
	terminal::TerminalLaunchOptions launch;
	terminal::TerminalStartResult startResult = terminal::TerminalStartResult::Success();
	terminal::TerminalBackendReadStatus readStatus = terminal::TerminalBackendReadStatus::EndOfFile;
	std::uint32_t readError{};
	std::vector<std::uint8_t> output;
	terminal::TerminalBackendExitResult exit{ terminal::TerminalBackendExitStatus::Exited, 0, 0 };
	unsigned int gracefulCloseRequests{};
	unsigned int forcedCloseRequests{};
	unsigned int closeRequests{};
};

class RecordingBackend final : public terminal::ITerminalBackend {
public:
	explicit RecordingBackend(std::shared_ptr<RecordingBackendState> state) : m_state(std::move(state)) {}

	terminal::TerminalStartResult Start(const terminal::TerminalLaunchOptions& options) override
	{
		std::lock_guard lock(m_state->mutex);
		m_state->launch = options;
		return m_state->startResult;
	}
	terminal::TerminalBackendReadResult ReadOutput(std::span<std::uint8_t> destination, std::chrono::milliseconds timeout) override
	{
		std::unique_lock lock(m_state->mutex);
		if (m_state->holdOutput && !m_state->readable.wait_for(lock, timeout, [&] { return !m_state->holdOutput; })) {
			return { terminal::TerminalBackendReadStatus::Timeout, 0, 0 };
		}
		if (!m_state->output.empty()) {
			const auto count = std::min(destination.size(), m_state->output.size());
			std::copy_n(m_state->output.begin(), count, destination.begin());
			m_state->output.erase(m_state->output.begin(), m_state->output.begin() + static_cast<std::ptrdiff_t>(count));
			return { terminal::TerminalBackendReadStatus::Data, count, 0 };
		}
		return { m_state->readStatus, 0, m_state->readError };
	}
	terminal::TerminalBackendWriteResult WriteInput(std::span<const std::uint8_t> source) override
	{
		return { terminal::TerminalBackendWriteStatus::Completed, source.size(), 0 };
	}
	terminal::TerminalBackendOperationResult Resize(terminal::TerminalSize) override { return { true, 0 }; }
	void RequestGracefulClose() noexcept override
	{
		std::lock_guard lock(m_state->mutex);
		++m_state->gracefulCloseRequests;
		m_state->holdOutput = false;
		m_state->readable.notify_all();
		m_state->readStatus = terminal::TerminalBackendReadStatus::EndOfFile;
	}
	terminal::TerminalBackendExitResult WaitForExit(std::chrono::milliseconds) noexcept override
	{
		std::lock_guard lock(m_state->mutex);
		return m_state->exit;
	}
	void ForceTerminate() noexcept override
	{
		std::lock_guard lock(m_state->mutex);
		++m_state->forcedCloseRequests;
		m_state->holdOutput = false;
		m_state->readable.notify_all();
		m_state->readStatus = terminal::TerminalBackendReadStatus::EndOfFile;
	}
	void Close() noexcept override
	{
		std::lock_guard lock(m_state->mutex);
		++m_state->closeRequests;
	}

private:
	std::shared_ptr<RecordingBackendState> m_state;
};

class FakeProfiles final : public terminal::ITerminalProfileProvider {
public:
	terminal::PowerShellDiscoveryResult DiscoverProfiles() override { return discovery; }
	void InvalidateProfileCache() noexcept override {}
	terminal::PowerShellDiscoveryResult discovery;
};

class RejectingPolicy final : public ITaskShellLaunchPolicy {
public:
	TaskShellLaunchResult Resolve(std::wstring_view, std::span<const std::wstring>, std::wstring_view, terminal::TerminalSize, bool) override
	{
		return TaskShellLaunchResult::Failure(912, L"policy rejected request");
	}
};

struct CompletionCapture final {
	void Receive(workbench::tasks::TaskSessionExit value)
	{
		std::lock_guard lock(mutex);
		exits.emplace_back(std::move(value));
		condition.notify_all();
	}
	bool WaitFor(std::size_t count)
	{
		std::unique_lock lock(mutex);
		return condition.wait_for(lock, std::chrono::seconds(2), [&] { return exits.size() >= count; });
	}

	std::vector<workbench::tasks::TaskSessionExit> Snapshot()
	{
		std::lock_guard lock(mutex);
		return exits;
	}

private:
	std::mutex mutex;
	std::condition_variable condition;
	std::vector<workbench::tasks::TaskSessionExit> exits;
};

TerminalSessionCreator MakeCreator(const std::shared_ptr<RecordingBackendState>& state)
{
	return [state](terminal::TerminalSessionCallbacks callbacks) {
		return std::make_unique<terminal::CTerminalSession>(std::make_unique<RecordingBackend>(state), std::move(callbacks));
	};
}

TaskTerminalLaunchRequest ProcessRequest()
{
	TaskTerminalLaunchRequest request;
	request.executionKind = ETaskExecutionKind::Process;
	request.terminalLaunchOptions.executablePath = L"C:\\tools\\runner.exe";
	request.terminalLaunchOptions.arguments = { L"", L"with space", L"a'b", L"C:\\tail\\" };
	request.terminalLaunchOptions.workingDirectory = L"C:\\work";
	request.terminalLaunchOptions.initialSize = { 101, 41 };
	return request;
}

TaskTerminalLaunchRequest ShellRequest()
{
	TaskTerminalLaunchRequest request;
	request.executionKind = ETaskExecutionKind::Shell;
	request.shellCommand = L"Write-Output";
	request.shellArguments = { L"", L"with space", L"a'b", L"C:\\tail\\" };
	request.terminalLaunchOptions.workingDirectory = L"C:\\work";
	request.terminalLaunchOptions.initialSize = { 101, 41 };
	return request;
}

TEST(PowerShellTaskShellLaunchPolicy, PreservesCommandFragmentAndQuotesEveryArgumentToken)
{
	FakeProfiles profiles;
	profiles.discovery.defaultCandidate = terminal::TerminalProfile{ L"C:\\Program Files\\PowerShell\\pwsh.exe" };
	PowerShellTaskShellLaunchPolicy policy(profiles);
	const std::vector<std::wstring> arguments{ L"", L"with space", L"a'b", L"C:\\tail\\" };
	const auto result = policy.Resolve(L"Write-Output", arguments, L"C:\\work", { 101, 41 });

	ASSERT_TRUE(result.succeeded);
	EXPECT_EQ(L"C:\\Program Files\\PowerShell\\pwsh.exe", result.options.executablePath);
	EXPECT_EQ((std::vector<std::wstring>{ L"-NoLogo", L"-Command", L"Write-Output '' 'with space' 'a''b' 'C:\\tail\\'" }), result.options.arguments);
	EXPECT_EQ(L"C:\\work", result.options.workingDirectory);
	EXPECT_EQ(101, result.options.initialSize.columns);
	EXPECT_EQ(41, result.options.initialSize.rows);

	const auto path = policy.Resolve(L"C:\\a b'c\\x.ps1", arguments, L"C:\\work", { 101, 41 }, true);
	ASSERT_TRUE(path.succeeded);
	EXPECT_EQ((std::vector<std::wstring>{ L"-NoLogo", L"-Command",
		L"& 'C:\\a b''c\\x.ps1' '' 'with space' 'a''b' 'C:\\tail\\'" }), path.options.arguments);
}

TEST(PowerShellTaskShellLaunchPolicy, RejectsNulAndMissingProfile)
{
	FakeProfiles profiles;
	PowerShellTaskShellLaunchPolicy policy(profiles);
	EXPECT_FALSE(policy.Resolve(L"echo", {}, L"C:\\work", { 80, 24 }).succeeded);
	profiles.discovery.defaultCandidate = terminal::TerminalProfile{ L"pwsh.exe" };
	EXPECT_FALSE(policy.Resolve(std::wstring(L"echo\0bad", 8), {}, L"C:\\work", { 80, 24 }).succeeded);
}

TEST(CTaskTerminalSessionFactory, ProcessLaunchPreservesExecutableAndArgumentTokens)
{
	auto state = std::make_shared<RecordingBackendState>();
	state->exit.exitCode = 23;
	CompletionCapture capture;
	CTaskTerminalSessionFactory factory({}, MakeCreator(state));
	auto session = factory.Create(TaskExecutionSessionCallbacks{ [&](auto value) { capture.Receive(std::move(value)); } });

	ASSERT_TRUE(session->Start(ProcessRequest()).succeeded);
	ASSERT_TRUE(capture.WaitFor(1));
	{
		std::lock_guard lock(state->mutex);
		EXPECT_EQ(L"C:\\tools\\runner.exe", state->launch.executablePath);
		EXPECT_EQ((std::vector<std::wstring>{ L"", L"with space", L"a'b", L"C:\\tail\\" }), state->launch.arguments);
		EXPECT_EQ(L"C:\\work", state->launch.workingDirectory);
	}
	const auto observed = capture.Snapshot();
	ASSERT_EQ(1U, observed.size());
	EXPECT_EQ(ETaskSessionExitKind::Exited, observed.front().kind);
	EXPECT_EQ(23, observed.front().exitCode);
}

TEST(CTaskTerminalSessionFactory, LinuxProcessUsesOnlyTheDedicatedTaskBackendAndChildOverrides)
{
	using namespace workbench::tasks;
	const auto folder = platform::uri::Uri::Parse(L"vscode-remote://ssh-remote+Demo/home/Repo");
	ASSERT_TRUE(folder);
	auto state = std::make_shared<RecordingBackendState>();
	unsigned dedicated = 0;
	unsigned local = 0;
	terminal::TerminalRuntimeServiceDependencies dependencies;
	dependencies.createSession = [&](terminal::TerminalSessionCallbacks callbacks) {
		++local;
		return MakeCreator(state)(std::move(callbacks));
	};
	dependencies.createTaskSession = [&](terminal::TerminalInstanceId id, terminal::TerminalSessionCallbacks callbacks) {
		EXPECT_TRUE(id.IsValid());
		++dedicated;
		return MakeCreator(state)(std::move(callbacks));
	};
	dependencies.resolveLaunch = [&](terminal::TerminalSize, std::wstring_view) {
		++local;
		return ProcessRequest().terminalLaunchOptions;
	};
	dependencies.decorateLaunch = [&](const auto&, auto& options) {
		++local;
		options.prependPathDirectories.emplace_back(L"C:\\shim");
	};
	const auto runtime = std::make_shared<terminal::CTerminalRuntimeService>(std::move(dependencies));
	const auto factory = CreateRemoteRuntimeTaskTerminalSessionFactory(runtime, *folder.value, 42);
	ASSERT_TRUE(factory);
	auto request = ProcessRequest();
	request.remoteScope = TaskRemoteScope{ *folder.value, 42 };
	auto& options = request.terminalLaunchOptions;
	options.executablePath = L"./tools/run";
	options.workingDirectory = L"/home/Repo/out";
	options.arguments = { L"", L"with space", L"a'b", L"$(literal)" };
	options.environmentOverrides = { { L"Mode", L"A" }, { L"mode", L"B" } };
	const auto capture = std::make_shared<CompletionCapture>();
	auto run = factory->Create({ [capture](auto exit) { capture->Receive(std::move(exit)); } });
	const auto started = run->Start(request);
	ASSERT_TRUE(started.succeeded);
	ASSERT_TRUE(started.terminalInstanceId.IsValid());
	ASSERT_TRUE(capture->WaitFor(1));
	EXPECT_EQ(1u, dedicated);
	EXPECT_EQ(0u, local);
	{
		const std::lock_guard lock(state->mutex);
		EXPECT_EQ(options.executablePath, state->launch.executablePath);
		EXPECT_EQ(options.arguments, state->launch.arguments);
		EXPECT_EQ(options.workingDirectory, state->launch.workingDirectory);
		EXPECT_TRUE(state->launch.prependPathDirectories.empty());
		ASSERT_EQ(2u, state->launch.environmentOverrides.size());
		EXPECT_EQ(L"Mode", state->launch.environmentOverrides[0].name);
		EXPECT_EQ(L"A", state->launch.environmentOverrides[0].value.value_or(L""));
		EXPECT_EQ(L"mode", state->launch.environmentOverrides[1].name);
		EXPECT_EQ(L"B", state->launch.environmentOverrides[1].value.value_or(L""));
	}
}

TEST(CTaskTerminalSessionFactory, LinuxShellQuotesEachDataWordAndPreservesOnlyStandaloneScriptSource)
{
	using namespace workbench::tasks;
	const std::wstring root = L"/home/O'Brien \u685c/$(literal)";
	const auto folder = platform::uri::Uri::FromComponents(L"vscode-remote", L"wsl+Demo",
		root, std::nullopt, std::nullopt, true);
	ASSERT_TRUE(folder);
	auto state = std::make_shared<RecordingBackendState>();
	terminal::TerminalRuntimeServiceDependencies dependencies;
	dependencies.createTaskSession = [state](terminal::TerminalInstanceId, terminal::TerminalSessionCallbacks callbacks) {
		return MakeCreator(state)(std::move(callbacks));
	};
	const auto runtime = std::make_shared<terminal::CTerminalRuntimeService>(std::move(dependencies));
	const auto factory = CreateRemoteRuntimeTaskTerminalSessionFactory(runtime, *folder.value, 7);
	ASSERT_TRUE(factory);
	const auto check = [&](std::wstring command, bool path, std::vector<std::wstring> args, std::wstring expected) {
		TaskTerminalLaunchRequest request;
		request.remoteScope = TaskRemoteScope{ *folder.value, 7 };
		request.shellCommand = std::move(command);
		request.shellCommandIsPath = path;
		request.shellArguments = std::move(args);
		request.terminalLaunchOptions.workingDirectory = root;
		request.terminalLaunchOptions.environmentOverrides = { { L"ROOT", root } };
		const auto capture = std::make_shared<CompletionCapture>();
		auto run = factory->Create({ [capture](auto exit) { capture->Receive(std::move(exit)); } });
		ASSERT_TRUE(run->Start(request).succeeded);
		ASSERT_TRUE(capture->WaitFor(1));
		const std::lock_guard lock(state->mutex);
		EXPECT_EQ(L"/bin/bash", state->launch.executablePath);
		EXPECT_EQ((std::vector<std::wstring>{ L"-c", std::move(expected) }), state->launch.arguments);
		EXPECT_EQ(root, state->launch.workingDirectory);
		ASSERT_EQ(1u, state->launch.environmentOverrides.size());
		EXPECT_EQ(root, state->launch.environmentOverrides.front().value.value_or(L""));
	};
	check(root + L"/build script", true, { L"", L"it's data", L"$(uncalled)", L"a; echo", L"$HOME" },
		L"'/home/O'\\''Brien \u685c/$(literal)/build script' '' 'it'\\''s data' '$(uncalled)' 'a; echo' '$HOME'");
	check(root + L"/tool", true, {}, L"'/home/O'\\''Brien \u685c/$(literal)/tool'");
	check(L"some tool", false, { L"one arg" }, L"'some tool' 'one arg'");
	check(L"printf '%s' \"$HOME\"", false, {}, L"printf '%s' \"$HOME\"");
}

TEST(CTaskTerminalSessionFactory, LinuxAndWindowsFactoriesRejectCrossedScopesAndInvalidPayloads)
{
	using namespace workbench::tasks;
	const auto folder = platform::uri::Uri::Parse(L"vscode-remote://wsl+Demo/home/Repo");
	const auto otherHost = platform::uri::Uri::Parse(L"vscode-remote://wsl+demo/home/Repo");
	const auto otherPath = platform::uri::Uri::Parse(L"vscode-remote://wsl+Demo/home/repo");
	const auto localFolder = platform::uri::Uri::Parse(L"file:///C:/Repo");
	ASSERT_TRUE(folder && otherHost && otherPath && localFolder);
	unsigned created = 0;
	TerminalSessionCreator creator = [&](terminal::TerminalSessionCallbacks callbacks) {
		++created;
		return MakeCreator(std::make_shared<RecordingBackendState>())(std::move(callbacks));
	};
	terminal::TerminalRuntimeServiceDependencies dependencies;
	dependencies.createSession = creator;
	const auto localRuntime = std::make_shared<terminal::CTerminalRuntimeService>(dependencies);
	dependencies.createTaskSession = [&](terminal::TerminalInstanceId, terminal::TerminalSessionCallbacks callbacks) {
		return creator(std::move(callbacks));
	};
	const auto runtime = std::make_shared<terminal::CTerminalRuntimeService>(std::move(dependencies));
	const auto profiles = std::make_shared<terminal::CDefaultTerminalLaunchProfileService>();
	EXPECT_FALSE(CreateRemoteRuntimeTaskTerminalSessionFactory(localRuntime, *folder.value, 7));
	EXPECT_FALSE(CreateRemoteRuntimeTaskTerminalSessionFactory(runtime, *localFolder.value, 7));
	EXPECT_FALSE(CreateRemoteRuntimeTaskTerminalSessionFactory(runtime, *folder.value, 0));
	EXPECT_FALSE(CreateRuntimeTaskTerminalSessionFactory(runtime, profiles));
	const auto local = CreateRuntimeTaskTerminalSessionFactory(localRuntime, profiles);
	const auto factory = CreateRemoteRuntimeTaskTerminalSessionFactory(runtime, *folder.value, 7);
	ASSERT_TRUE(local && factory);
	auto request = ProcessRequest();
	request.remoteScope = TaskRemoteScope{ *folder.value, 7 };
	request.terminalLaunchOptions.executablePath = L"runner";
	request.terminalLaunchOptions.workingDirectory = L"/home/Repo";
	CTaskTerminalSessionFactory conpty({}, creator);
	EXPECT_FALSE(conpty.Create({})->Start(request).succeeded);
	EXPECT_FALSE(local->Create({})->Start(request).succeeded);
	const auto reject = [&](const TaskTerminalLaunchRequest& invalid) {
		EXPECT_FALSE(factory->Create({})->Start(invalid).succeeded);
	};
	reject(ProcessRequest());
	auto invalid = request;
	invalid.remoteScope->generation = 8;
	reject(invalid);
	invalid.remoteScope = TaskRemoteScope{ *otherHost.value, 7 };
	reject(invalid);
	invalid.remoteScope = TaskRemoteScope{ *otherPath.value, 7 };
	reject(invalid);
	invalid = request;
	invalid.terminalLaunchOptions.workingDirectory = L"/home/Repository";
	reject(invalid);
	invalid = request;
	invalid.terminalLaunchOptions.prependPathDirectories = { L"C:\\shim" };
	reject(invalid);
	for (const auto* name : { L"SAKURA_TOKEN", L"harness_id", L"WSLENV", L"WSL_INTEROP" }) {
		invalid = request;
		invalid.terminalLaunchOptions.environmentOverrides = { { name, L"forbidden" } };
		reject(invalid);
	}
	invalid = request;
	invalid.terminalLaunchOptions.environmentOverrides = { { L"PATH", L"" } };
	reject(invalid);
	invalid = request;
	invalid.shellCommand = L"mixed process fields";
	reject(invalid);
	invalid = ShellRequest();
	invalid.remoteScope = request.remoteScope;
	invalid.terminalLaunchOptions.workingDirectory = L"/home/Repo";
	invalid.shellArguments.assign(3, std::wstring(4096, L'\''));
	reject(invalid); // The quoted script exceeds the Linux per-argument byte limit.
	invalid.shellArguments.assign(5, std::wstring(4096, L'\''));
	reject(invalid); // Bounded before serialization.
	EXPECT_EQ(0u, created);
}

TEST(CTaskTerminalSessionFactory, ImmediateWorkerCompletionPreservesSuccessfulStartAndOneTerminalResult)
{
    for (const bool failRead : { false, true }) {
        for (unsigned int iteration = 0; iteration < 128; ++iteration) {
            SCOPED_TRACE(iteration);
            SCOPED_TRACE(failRead);
            auto state = std::make_shared<RecordingBackendState>();
            state->exit.exitCode = 23;
            if (failRead) {
                state->readStatus = terminal::TerminalBackendReadStatus::Failed;
                state->readError = 901;
            }
            CompletionCapture capture;
            CTaskTerminalSessionFactory factory({}, MakeCreator(state));
            auto session = factory.Create({ [&](auto value) { capture.Receive(std::move(value)); } });
            const auto start = session->Start(ProcessRequest());
            EXPECT_TRUE(start.succeeded) << start.errorCode;
            EXPECT_TRUE(capture.WaitFor(1));
            EXPECT_EQ(workbench::tasks::ETaskExecutionSessionCloseKind::Closed,
                session->WaitForClose(std::chrono::steady_clock::now() + std::chrono::seconds(2)).kind);
            {
                const auto observed = capture.Snapshot();
                ASSERT_EQ(1U, observed.size());
                EXPECT_EQ(failRead ? ETaskSessionExitKind::Failed : ETaskSessionExitKind::Exited,
                    observed.front().kind);
                if (!failRead) EXPECT_EQ(23U, observed.front().exitCode);
            }
            {
                std::lock_guard lock(state->mutex);
                EXPECT_EQ(1U, state->closeRequests);
                EXPECT_EQ(ProcessRequest().terminalLaunchOptions.arguments, state->launch.arguments);
            }
        }
    }
}

TEST(CTaskTerminalSessionFactory, ShellUsesPolicyAndDoesNotAllowMixedProcessFields)
{
	FakeProfiles profiles;
	profiles.discovery.defaultCandidate = terminal::TerminalProfile{ L"pwsh.exe" };
	auto state = std::make_shared<RecordingBackendState>();
	auto policy = std::make_shared<PowerShellTaskShellLaunchPolicy>(profiles);
	CTaskTerminalSessionFactory factory(policy, MakeCreator(state));
	CompletionCapture capture;
	auto session = factory.Create(TaskExecutionSessionCallbacks{ [&](auto value) { capture.Receive(std::move(value)); } });
	ASSERT_TRUE(session->Start(ShellRequest()).succeeded);
	ASSERT_TRUE(capture.WaitFor(1));
	{
		std::lock_guard lock(state->mutex);
		EXPECT_EQ(L"pwsh.exe", state->launch.executablePath);
		EXPECT_EQ((std::vector<std::wstring>{ L"-NoLogo", L"-Command", L"Write-Output '' 'with space' 'a''b' 'C:\\tail\\'" }), state->launch.arguments);
	}
	auto mixed = ShellRequest();
	mixed.terminalLaunchOptions.executablePath = L"must-not-pass.exe";
	auto second = factory.Create({});
	EXPECT_FALSE(second->Start(mixed).succeeded);
}

TEST(CTaskTerminalSessionFactory, StartFailureAndPolicyFailureDoNotPublishAnExit)
{
	auto state = std::make_shared<RecordingBackendState>();
	state->startResult = terminal::TerminalStartResult::Failure(700, L"start rejected");
	CompletionCapture capture;
	CTaskTerminalSessionFactory factory({}, MakeCreator(state));
	auto session = factory.Create(TaskExecutionSessionCallbacks{ [&](auto value) { capture.Receive(std::move(value)); } });
	EXPECT_FALSE(session->Start(ProcessRequest()).succeeded);
	EXPECT_FALSE(capture.WaitFor(1));

	CTaskTerminalSessionFactory rejected(std::make_shared<RejectingPolicy>(), MakeCreator(state));
	auto shellSession = rejected.Create(TaskExecutionSessionCallbacks{ [&](auto value) { capture.Receive(std::move(value)); } });
	EXPECT_FALSE(shellSession->Start(ShellRequest()).succeeded);
	EXPECT_FALSE(capture.WaitFor(1));
}

TEST(CTaskTerminalSessionFactory, MapsNaturalCancelFailureAndCloseExactlyOnceAfterQuiescence)
{
	// Natural process exit retains the actual process exit code.
	{
		auto state = std::make_shared<RecordingBackendState>();
		state->exit.exitCode = 42;
		CompletionCapture capture;
		CTaskTerminalSessionFactory factory({}, MakeCreator(state));
		auto session = factory.Create({ [&](auto value) { capture.Receive(std::move(value)); } });
		ASSERT_TRUE(session->Start(ProcessRequest()).succeeded);
		ASSERT_TRUE(capture.WaitFor(1));
		const auto observed = capture.Snapshot();
		ASSERT_EQ(1U, observed.size());
		EXPECT_EQ(ETaskSessionExitKind::Exited, observed.front().kind);
		EXPECT_EQ(42, observed.front().exitCode);
		EXPECT_EQ(workbench::tasks::ETaskExecutionSessionCloseKind::Closed,
			session->WaitForClose(std::chrono::steady_clock::now() + std::chrono::seconds(1)).kind);
		EXPECT_EQ(1U, capture.Snapshot().size());
	}
	// Semantic cancellation wins over the terminal's forced/closed completion kind.
	{
		auto state = std::make_shared<RecordingBackendState>();
		state->readStatus = terminal::TerminalBackendReadStatus::Timeout;
		state->exit.exitCode = 99;
		CompletionCapture capture;
		CTaskTerminalSessionFactory factory({}, MakeCreator(state));
		auto session = factory.Create({ [&](auto value) { capture.Receive(std::move(value)); } });
		ASSERT_TRUE(session->Start(ProcessRequest()).succeeded);
		session->RequestCancel();
		ASSERT_TRUE(capture.WaitFor(1));
		const auto observed = capture.Snapshot();
		ASSERT_EQ(1U, observed.size());
		EXPECT_EQ(ETaskSessionExitKind::Cancelled, observed.front().kind);
		EXPECT_EQ(99, observed.front().exitCode);
		EXPECT_EQ(1U, capture.Snapshot().size());
	}
	// An I/O failure maps to Failed once, and an ordinary close is not cancellation.
	{
		auto state = std::make_shared<RecordingBackendState>();
		state->readStatus = terminal::TerminalBackendReadStatus::Failed;
		state->readError = 901;
		CompletionCapture capture;
		CTaskTerminalSessionFactory factory({}, MakeCreator(state));
		auto session = factory.Create({ [&](auto value) { capture.Receive(std::move(value)); } });
		ASSERT_TRUE(session->Start(ProcessRequest()).succeeded);
		ASSERT_TRUE(capture.WaitFor(1));
		EXPECT_EQ(ETaskSessionExitKind::Failed, capture.Snapshot().front().kind);
		EXPECT_EQ(1U, capture.Snapshot().size());
	}
}

TEST(CTaskTerminalSessionFactory, ExplicitCloseLeavesTerminalStateFinalizationToTaskExecutionService)
{
	auto state = std::make_shared<RecordingBackendState>();
	state->readStatus = terminal::TerminalBackendReadStatus::Timeout;
	state->exit.exitCode = 31;
	CompletionCapture capture;
	CTaskTerminalSessionFactory factory({}, MakeCreator(state));
	auto session = factory.Create({ [&](auto value) { capture.Receive(std::move(value)); } });
	ASSERT_TRUE(session->Start(ProcessRequest()).succeeded);

	session->BeginClose();
	EXPECT_EQ(workbench::tasks::ETaskExecutionSessionCloseKind::Closed,
		session->WaitForClose(std::chrono::steady_clock::now() + std::chrono::seconds(1)).kind);
	const auto observed = capture.Snapshot();
	EXPECT_TRUE(observed.empty());
}

TEST(CTaskTerminalSessionFactoryIntegration, ConPtyProcessPublishesTheRealExitCode)
{
	wchar_t systemDirectory[MAX_PATH]{};
	const UINT length = ::GetSystemDirectoryW(
		systemDirectory, static_cast<UINT>(std::size(systemDirectory)));
	ASSERT_GT(length, 0U);
	ASSERT_LT(length, std::size(systemDirectory));

	auto request = ProcessRequest();
	request.terminalLaunchOptions.executablePath.assign(systemDirectory, length);
	request.terminalLaunchOptions.executablePath += L"\\cmd.exe";
	request.terminalLaunchOptions.arguments = { L"/d", L"/q", L"/c", L"exit /b 37" };
	request.terminalLaunchOptions.workingDirectory.clear();

	CompletionCapture capture;
	CTaskTerminalSessionFactory factory(nullptr);
	auto session = factory.Create({ [&](auto value) { capture.Receive(std::move(value)); } });
	const auto started = session->Start(request);
	ASSERT_TRUE(started.succeeded) << "Create ConPTY task process failed with " << started.errorCode;
	ASSERT_TRUE(capture.WaitFor(1));
	{
		const auto observed = capture.Snapshot();
		ASSERT_EQ(1U, observed.size());
		EXPECT_EQ(ETaskSessionExitKind::Exited, observed.front().kind);
		EXPECT_EQ(37U, observed.front().exitCode);
	}
	EXPECT_EQ(workbench::tasks::ETaskExecutionSessionCloseKind::Closed,
		session->WaitForClose(std::chrono::steady_clock::now() + std::chrono::seconds(1)).kind);
}

std::wstring TaskScreen(const terminal::TerminalModel& model)
{
	std::wstring result;
	for (const auto& row : model.Rows()) {
		for (const auto& cell : row.cells) if (!cell.continuation) result.append(cell.Text());
		result.push_back(L'\n');
	}
	return result;
}

TEST(CTaskTerminalSessionFactory, ProjectsCompletedRunWithoutRelaunchAndCancelsOnlyTheDeletedRerun)
{
	using namespace workbench::tasks;
	using Action = terminal::TerminalTabManager::TaskCompletionAction;
	auto shell = std::make_shared<RecordingBackendState>();
	shell->holdOutput = true;
	auto first = std::make_shared<RecordingBackendState>();
	first->output = { 'f', 'i', 'r', 's', 't' };
	first->exit.exitCode = 37;
	auto rerun = std::make_shared<RecordingBackendState>();
	rerun->holdOutput = true;
	std::vector backends{ shell, first, rerun };
	std::size_t launched = 0;
	CompletionCapture capture;
	std::vector<std::uint8_t> observed;
	terminal::TerminalRuntimeServiceDependencies dependencies;
	dependencies.createSession = [&](terminal::TerminalSessionCallbacks callbacks) {
		return MakeCreator(backends.at(launched++))(std::move(callbacks));
	};
	dependencies.resolveLaunch = [](terminal::TerminalSize, std::wstring_view) {
		return ProcessRequest().terminalLaunchOptions;
	};
	const auto runtime = std::make_shared<terminal::CTerminalRuntimeService>(std::move(dependencies));
	terminal::TerminalTabManager tabs({ .runtimeService = runtime });
	const auto interactive = tabs.AddTab({ 80, 24 }, L"C:\\work");
	ASSERT_TRUE(interactive);
	EXPECT_FALSE(tabs.AttachTaskTab(tabs.ProjectionSnapshot().front().instanceId, L"wrong origin"));
	const auto factory = CreateRuntimeTaskTerminalSessionFactory(runtime, std::make_shared<terminal::CDefaultTerminalLaunchProfileService>());
	auto run = factory->Create({
		[&](auto exit) { capture.Receive(std::move(exit)); },
		[&](auto bytes) { observed.insert(observed.end(), bytes.begin(), bytes.end()); }
	});
	const auto started = run->Start(ProcessRequest());
	ASSERT_TRUE(started.succeeded);
	ASSERT_TRUE(capture.WaitFor(1));
	EXPECT_EQ((std::vector<std::uint8_t>{ 'f', 'i', 'r', 's', 't' }), observed);
	const auto task = tabs.AttachTaskTab(started.terminalInstanceId, L"build", false, false, true);
	ASSERT_TRUE(task);
	EXPECT_EQ(interactive, tabs.ActiveTabId());
	EXPECT_EQ(2U, tabs.TabCount());
	ASSERT_NE(nullptr, tabs.Model(*task));
	EXPECT_EQ(runtime->Model(started.terminalInstanceId), tabs.Model(*task));
	EXPECT_NE(std::wstring::npos, TaskScreen(*tabs.Model(*task)).find(L"first"));
	auto snapshot = tabs.Snapshot().back();
	EXPECT_EQ(L"build", snapshot.taskLabel);
	ASSERT_TRUE(snapshot.taskOutcome);
	EXPECT_EQ(37U, snapshot.taskOutcome->processExitCode);
	EXPECT_TRUE(snapshot.Failed());
	EXPECT_EQ(Action::Reveal, tabs.TakeTaskCompletionAction(snapshot));
	EXPECT_EQ(Action::None, tabs.TakeTaskCompletionAction(snapshot));
	EXPECT_EQ(task, tabs.AttachTaskTab(started.terminalInstanceId, L"build"));
	EXPECT_EQ(task, tabs.ActiveTabId());
	EXPECT_FALSE(tabs.ReconcileTopology().selected);
	EXPECT_FALSE(tabs.RestartTab(*task, { 80, 24 }, L"C:\\work"));
	EXPECT_EQ(2U, launched);

	auto again = factory->Create({ [&](auto exit) { capture.Receive(std::move(exit)); } });
	const auto next = again->Start(ProcessRequest());
	ASSERT_TRUE(next.succeeded);
	const auto second = tabs.AttachTaskTab(next.terminalInstanceId, L"build");
	ASSERT_TRUE(second);
	EXPECT_NE(task, second);
	EXPECT_EQ(second, tabs.ActiveTabId());
	EXPECT_FALSE(terminal::IsTerminalAtFirstPrompt(tabs.Snapshot().back(), L"C:\\work"));
	auto detached = tabs.DetachTabs();
	ASSERT_TRUE(tabs.AttachTabs(std::move(detached)).Succeeded());
	ASSERT_TRUE(tabs.DeleteTab(*second));
	ASSERT_TRUE(capture.WaitFor(2));
	EXPECT_EQ(ETaskSessionExitKind::Cancelled, capture.Snapshot().back().kind);
	EXPECT_EQ(3U, launched);
	EXPECT_EQ(2U, tabs.TabCount());
	EXPECT_EQ(runtime->Model(started.terminalInstanceId), tabs.Model(*task));
	EXPECT_EQ(terminal::TerminalSessionState::Running, tabs.Snapshot().front().state);
}

TEST(CTaskTerminalSessionFactory, CompletedTaskRetainsAllPendingFramesAndDeliversMatcherOutputOnce)
{
	using namespace workbench::tasks;
	using Action = terminal::TerminalTabManager::TaskCompletionAction;
	auto backend = std::make_shared<RecordingBackendState>();
	backend->holdOutput = true;
	// Keep more than one UI frame queued until the session callbacks have gone.
	backend->output.assign(96 * 1024, '\r');
	backend->output.insert(backend->output.end(), { 'l', 'a', 's', 't' });
	const auto expected = backend->output;
	std::vector<std::uint8_t> observed;
	CompletionCapture capture;
	terminal::TerminalRuntimeServiceDependencies dependencies;
	dependencies.createSession = MakeCreator(backend);
	const auto runtime = std::make_shared<terminal::CTerminalRuntimeService>(std::move(dependencies));
	terminal::TerminalTabManager tabs({ .runtimeService = runtime });
	const auto factory = CreateRuntimeTaskTerminalSessionFactory(runtime, std::make_shared<terminal::CDefaultTerminalLaunchProfileService>());
	auto run = factory->Create({
		[&](auto exit) { capture.Receive(std::move(exit)); },
		[&](auto bytes) { observed.insert(observed.end(), bytes.begin(), bytes.end()); }
	});
	const auto started = run->Start(ProcessRequest());
	ASSERT_TRUE(started.succeeded);
	const auto task = tabs.AttachTaskTab(started.terminalInstanceId, L"check", true, true);
	ASSERT_TRUE(task);
	EXPECT_EQ(Action::None, tabs.TakeTaskCompletionAction(tabs.Snapshot().front()));
	{
		std::lock_guard lock(backend->mutex);
		backend->holdOutput = false;
		backend->readable.notify_all();
	}
	ASSERT_TRUE(capture.WaitFor(1));
	EXPECT_EQ(expected, observed);
	std::size_t total = 0;
	for (int frame = 0; frame < 16 && total < expected.size(); ++frame) {
		total += tabs.DrainOutput(*task).bytesDrained;
	}
	EXPECT_EQ(expected.size(), total);
	EXPECT_EQ(0U, tabs.DrainOutput(*task).bytesDrained);
	ASSERT_NE(nullptr, tabs.Model(*task));
	EXPECT_NE(std::wstring::npos, TaskScreen(*tabs.Model(*task)).find(L"last"));
	const auto snapshot = tabs.Snapshot().front();
	ASSERT_TRUE(snapshot.taskOutcome);
	EXPECT_EQ(0U, snapshot.taskOutcome->processExitCode);
	EXPECT_FALSE(snapshot.Failed());
	EXPECT_EQ(Action::Close, tabs.TakeTaskCompletionAction(snapshot));
	EXPECT_EQ(Action::None, tabs.TakeTaskCompletionAction(snapshot));
}

TEST(CTaskTerminalSessionFactory, HiddenTaskProjectsTheSameDiagnosticIntoProblemsAndItsOwnTerminal)
{
	using namespace workbench::tasks;
	const std::string diagnostic = "C:\\ws\\check.cpp(6,1): error C8: compile failed\r\n";
	auto backend = std::make_shared<RecordingBackendState>();
	backend->output.assign(diagnostic.begin(), diagnostic.end());
	backend->holdOutput = true;
	backend->exit.exitCode = 1;
	terminal::TerminalRuntimeServiceDependencies dependencies;
	dependencies.createSession = MakeCreator(backend);
	const auto runtime = std::make_shared<terminal::CTerminalRuntimeService>(std::move(dependencies));
	const auto factory = CreateRuntimeTaskTerminalSessionFactory(runtime, std::make_shared<terminal::CDefaultTerminalLaunchProfileService>());
	terminal::CTerminalTool tool({ .runtimeService = runtime });
	workbench::problems::MarkerService markers;
	workbench::output::OutputService output;
	std::mutex mutex;
	std::condition_variable condition;
	bool finished = false;
	TaskExecutionService service(factory, {}, MakeTaskRunObserverFactory(markers, output,
		std::make_shared<CTaskMarkerGenerationBook>()));
	const auto subscription = service.Subscribe([&](const TaskExecutionServiceChange& change) {
		if (!IsTerminalTaskRunState(change.state)) return;
		std::lock_guard lock(mutex);
		finished = true;
		condition.notify_all();
	});
	ASSERT_TRUE(subscription);
	TaskConfigurationDefinition definition;
	definition.label = L"compile";
	definition.executionKind = ETaskExecutionKind::Process;
	definition.command = L"C:\\tools\\runner.exe";
	definition.problemMatchers = { L"$msCompile" };
	const TaskExecutionStartRequest request{ { "run.check", std::nullopt }, definition, { 80, 24 } };
	const auto started = service.Start(request);
	ASSERT_TRUE(started.Succeeded()) << started.diagnostic;
	const auto task = tool.AttachTaskTerminal(started.terminalInstanceId, definition.label, false);
	ASSERT_TRUE(task);
	EXPECT_EQ(L"compile", tool.ActiveTerminalTitle());
	const auto replay = service.Start(request);
	EXPECT_EQ(ETaskExecutionOperationStatus::Replayed, replay.status);
	EXPECT_EQ(started.terminalInstanceId, replay.terminalInstanceId);
	EXPECT_EQ(task, tool.AttachTaskTerminal(replay.terminalInstanceId, definition.label, false));
	EXPECT_EQ(1U, tool.TabCount());
	{
		std::lock_guard lock(backend->mutex);
		backend->holdOutput = false;
		backend->readable.notify_all();
	}
	{
		std::unique_lock lock(mutex);
		ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds(2), [&] { return finished; }));
	}
	service.Unsubscribe(*subscription);
	const auto problems = markers.Snapshot();
	ASSERT_EQ(1U, problems.resources.size());
	const auto expected = platform::uri::Uri::FromWindowsPath(L"C:\\ws\\check.cpp");
	ASSERT_TRUE(expected);
	EXPECT_EQ(expected.value->ToString(), problems.resources.front().resource.ToString());
	// An HWND-less tool has no message pump. Re-activation drains the pending
	// frame in this test after Problems has already observed the final bytes.
	ASSERT_TRUE(tool.EnsureSessionStarted());
	EXPECT_EQ(L"compile [1]", tool.ActiveTerminalTitle());
	ASSERT_NE(nullptr, runtime->Model(started.terminalInstanceId));
	EXPECT_NE(std::wstring::npos, TaskScreen(*runtime->Model(started.terminalInstanceId)).find(L"compile failed"));
	EXPECT_EQ(1U, tool.TabCount());
	EXPECT_TRUE(service.Stop().Succeeded());
}

TEST(CTaskTerminalSessionFactoryIntegration, FolderTasksReachConPtyWithWorkspaceArgumentsEnvironmentAndWindowsOverrides)
{
	namespace fs = std::filesystem;
	using namespace workbench::tasks;
	using namespace workbench::workspace;

	const auto root = fs::temp_directory_path() / (L"sakura-task-" + std::to_wstring(::GetCurrentProcessId())
		+ L"-" + std::to_wstring(::GetTickCount64()));
	ASSERT_TRUE(fs::create_directory(root));
	struct Cleanup final {
		fs::path path;
		~Cleanup() { std::error_code error; fs::remove_all(path, error); }
	} cleanup{ root };
	const auto project = root / L"project with spaces";
	ASSERT_TRUE(fs::create_directory(project));
	// Only the project contains this script. Its exit code distinguishes a wrong
	// argument, environment or platform override even when cmd.exe starts.
	{
		std::ofstream script(project / L"check.cmd");
		script << "@if /i not \"%~1\"==\"%CD%\" exit /b 11\n"
			"@if /i not \"%TASK_ROOT%\"==\"%CD%\" exit /b 12\n"
			"@if not \"%OS%\"==\"task-override\" exit /b 13\n"
			"@if not defined SystemRoot exit /b 14\n"
			"@echo sakura-task-output\n"
			"@exit /b 37\n";
		script.close();
		ASSERT_TRUE(script);
	}
	const auto folder = platform::uri::Uri::FromWindowsPath(project.native());
	const auto resource = platform::uri::Uri::FromWindowsPath((project / L".vscode" / L"tasks.json").native());
	ASSERT_TRUE(folder);
	ASSERT_TRUE(resource);
	wchar_t systemDirectory[MAX_PATH]{};
	const auto length = ::GetSystemDirectoryW(systemDirectory, static_cast<UINT>(std::size(systemDirectory)));
	ASSERT_GT(length, 0U);
	ASSERT_LT(length, std::size(systemDirectory));
	std::string command;
	workbench::commands::json::AppendQuoted(command, (fs::path(systemDirectory) / L"cmd.exe").native());

	terminal::TerminalRuntimeServiceDependencies dependencies;
	dependencies.defaultWorkingDirectory = root.native();
	dependencies.createSession = [](terminal::TerminalSessionCallbacks callbacks) {
		return std::make_unique<terminal::CTerminalSession>(terminal::CreateConPtyTerminalBackend(), std::move(callbacks));
	};
	const auto runtime = std::make_shared<terminal::CTerminalRuntimeService>(std::move(dependencies));
	const auto factory = CreateRuntimeTaskTerminalSessionFactory(runtime, std::make_shared<terminal::CDefaultTerminalLaunchProfileService>());
	terminal::TerminalTabManager tabs({ .runtimeService = runtime });
	for (const bool explicitCwd : { false, true }) {
		SCOPED_TRACE(explicitCwd);
		std::string json = R"({"version":"2.0.0","tasks":[{"label":"check","type":"process","command":)" + command;
		json += R"(,"args":["/d","/c","exit /b 16"],"options":{)";
		if (explicitCwd) json += R"("cwd":"${workspaceFolder}",)";
		json += R"("env":{"TASK_ROOT":"${workspaceFolder}","os":"task-override"}},
			"windows":{"args":["/d","/q","/v:off","/c",".\\check.cmd","${workspaceFolder}"]}}]})";
		CWorkspaceArtifactDocumentService artifacts;
		ASSERT_TRUE(artifacts.Apply({ EWorkspaceArtifactDocumentKind::Tasks, EWorkspaceArtifactDocumentSource::Folder,
			*folder.value, *resource.value, 1, 1, std::move(json) }).Succeeded());
		CTaskConfigurationCatalog catalog;
		ASSERT_EQ(ETaskConfigurationCatalogStatus::Applied, catalog.Apply(artifacts.Tasks(*folder.value)).status);
		const auto snapshot = catalog.Snapshot();
		ASSERT_EQ(1U, snapshot.definitions.size());
		const auto& definition = snapshot.definitions.front();
		ASSERT_TRUE(definition.IsRunnable());

		std::mutex mutex;
		std::condition_variable condition;
		bool finished = false;
		TaskExecutionService service(factory);
		const auto subscription = service.Subscribe([&](const TaskExecutionServiceChange& change) {
			if (!IsTerminalTaskRunState(change.state)) return;
			std::lock_guard lock(mutex);
			finished = true;
			condition.notify_all();
		});
		ASSERT_TRUE(subscription);
		const auto start = service.Start({ { "check-folder-launch", std::nullopt }, definition, { 80, 24 } });
		ASSERT_TRUE(start.Succeeded()) << start.diagnostic;
		{
			std::unique_lock lock(mutex);
			ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds(5), [&] { return finished; }));
		}
		service.Unsubscribe(*subscription);
		const auto result = service.Snapshot();
		ASSERT_EQ(1U, result.runs.size());
		EXPECT_EQ(ETaskExecutionRunState::Exited, result.runs.front().state) << result.runs.front().diagnostic;
		EXPECT_EQ(37U, result.runs.front().exitCode);
		ASSERT_TRUE(start.terminalInstanceId.IsValid());
		const auto tab = tabs.AttachTaskTab(start.terminalInstanceId, definition.label);
		ASSERT_TRUE(tab);
		ASSERT_NE(nullptr, tabs.Model(*tab));
		EXPECT_NE(std::wstring::npos, TaskScreen(*tabs.Model(*tab)).find(L"sakura-task-output"));
		EXPECT_TRUE(tabs.Snapshot().back().Failed());
		EXPECT_TRUE(service.Stop().Succeeded());
	}
}

TEST(CTaskTerminalSessionFactory, OutputAvailableDrainsBoundedTerminalQueueIntoSink)
{
	auto state = std::make_shared<RecordingBackendState>();
	state->output = { 'o', 'u', 't' };
	state->exit.exitCode = 0;
	std::mutex outputMutex;
	std::vector<std::uint8_t> output;
	CompletionCapture capture;
	CTaskTerminalSessionFactory factory({}, MakeCreator(state), [&](std::span<const std::uint8_t> bytes) {
		std::lock_guard lock(outputMutex);
		output.insert(output.end(), bytes.begin(), bytes.end());
	});
	auto session = factory.Create({ [&](auto value) { capture.Receive(std::move(value)); } });
	ASSERT_TRUE(session->Start(ProcessRequest()).succeeded);
	ASSERT_TRUE(capture.WaitFor(1));
	std::lock_guard lock(outputMutex);
	EXPECT_EQ((std::vector<std::uint8_t>{ 'o', 'u', 't' }), output);
}

} // namespace
