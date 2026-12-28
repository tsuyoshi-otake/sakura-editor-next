/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "pch.h"

#include <array>
#include <gtest/gtest.h>

#include "terminal/DefaultTerminalLaunchProfileService.h"
#include "terminal/runtime/TerminalRuntimeService.h"
#include "terminal/presentation/CTerminalTool.h"
#include "terminal/presentation/TerminalTabManager.h"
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

class RecordingBackendState final {
public:
	explicit RecordingBackendState(std::uint32_t code = 0,
		terminal::TerminalBackendReadStatus status = terminal::TerminalBackendReadStatus::EndOfFile,
		std::uint32_t error = 0)
		: readStatus(status), readError(error), exit{ terminal::TerminalBackendExitStatus::Exited, code, 0 } {}

	void RejectStart(std::uint32_t code, std::wstring message)
	{
		const std::lock_guard lock(mutex);
		startFailure.emplace(terminal::TerminalStartResult::Failure(code, std::move(message)));
	}

	//! Install a complete byte stream before launch. A held stream can be
	//! released by the test, or by the backend closing during test teardown.
	void ProvideOutput(std::vector<std::uint8_t> bytes, bool hold = false)
	{
		const std::lock_guard lock(mutex);
		output = std::move(bytes);
		offset = 0;
		holdOutput = hold;
		if (!hold) readable.notify_all();
	}

	void ReleaseOutput()
	{
		const std::lock_guard lock(mutex);
		holdOutput = false;
		readable.notify_all();
	}

	struct Observation final {
		const terminal::TerminalLaunchOptions launch;
		const unsigned int closeRequests{};
	};
	[[nodiscard]] Observation Snapshot()
	{
		const std::lock_guard lock(mutex);
		return { launch, closeRequests };
	}

private:
	friend class RecordingBackend;

	void FinishOutput() noexcept
	{
		const std::lock_guard lock(mutex);
		readStatus = terminal::TerminalBackendReadStatus::EndOfFile;
		holdOutput = false;
		readable.notify_all();
	}

	std::mutex mutex;
	std::condition_variable readable;
	bool holdOutput{};
	terminal::TerminalLaunchOptions launch;
	std::optional<terminal::TerminalStartResult> startFailure;
	terminal::TerminalBackendReadStatus readStatus;
	const std::uint32_t readError;
	std::vector<std::uint8_t> output;
	std::size_t offset{};
	const terminal::TerminalBackendExitResult exit;
	unsigned int closeRequests{};
};

class RecordingBackend final : public terminal::ITerminalBackend {
public:
	explicit RecordingBackend(std::shared_ptr<RecordingBackendState> state) : m_state(std::move(state)) {}

	terminal::TerminalStartResult Start(const terminal::TerminalLaunchOptions& options) override
	{
		std::lock_guard lock(m_state->mutex);
		m_state->launch = options;
		return m_state->startFailure.value_or(terminal::TerminalStartResult::Success());
	}
	terminal::TerminalBackendReadResult ReadOutput(std::span<std::uint8_t> destination, std::chrono::milliseconds timeout) override
	{
		std::unique_lock lock(m_state->mutex);
		if (m_state->holdOutput && !m_state->readable.wait_for(lock, timeout, [&] { return !m_state->holdOutput; })) {
			return { terminal::TerminalBackendReadStatus::Timeout, 0, 0 };
		}
		if (m_state->offset < m_state->output.size()) {
			const auto count = std::min(destination.size(), m_state->output.size() - m_state->offset);
			std::copy_n(m_state->output.data() + m_state->offset, count, destination.begin());
			m_state->offset += count;
			return { terminal::TerminalBackendReadStatus::Data, count, 0 };
		}
		return { m_state->readStatus, 0, m_state->readError };
	}
	terminal::TerminalBackendWriteResult WriteInput(std::span<const std::uint8_t> source) override
	{
		return { terminal::TerminalBackendWriteStatus::Completed, source.size(), 0 };
	}
	terminal::TerminalBackendOperationResult Resize(terminal::TerminalSize) override { return { true, 0 }; }
	void RequestGracefulClose() noexcept override { m_state->FinishOutput(); }
	terminal::TerminalBackendExitResult WaitForExit(std::chrono::milliseconds) noexcept override
	{
		std::lock_guard lock(m_state->mutex);
		return m_state->exit;
	}
	void ForceTerminate() noexcept override { m_state->FinishOutput(); }
	void Close() noexcept override
	{
		std::lock_guard lock(m_state->mutex);
		++m_state->closeRequests;
	}

private:
	const std::shared_ptr<RecordingBackendState> m_state;
};

class FakeProfiles final : public terminal::ITerminalProfileProvider {
public:
	void Select(terminal::TerminalProfile profile)
	{
		std::vector<terminal::TerminalProfile> candidates;
		candidates.emplace_back(std::move(profile));
		m_discovery = terminal::PowerShellDiscoveryResult(std::move(candidates));
	}
	void FailNextDiscovery() { m_failNext = true; }
	terminal::PowerShellDiscoveryResult DiscoverProfiles() override
	{
		if (std::exchange(m_failNext, false)) throw DiscoveryFailure{};
		return m_discovery;
	}
	void InvalidateProfileCache() noexcept override {}

private:
	struct DiscoveryFailure {};
	bool m_failNext = false;
	terminal::PowerShellDiscoveryResult m_discovery;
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

terminal::TerminalLaunchOptions ProcessOptions()
{
	terminal::TerminalLaunchOptions options{ L"C:\\tools\\runner.exe", { L"", L"with space", L"a'b", L"C:\\tail\\" },
		L"C:\\work", { 101, 41 } };
	return options;
}

TaskTerminalLaunchRequest ProcessRequest()
{
	return { ETaskExecutionKind::Process, ProcessOptions() };
}

TaskTerminalLaunchRequest ShellRequest(std::wstring executable = {})
{
	terminal::TerminalLaunchOptions options{ std::move(executable), {}, L"C:\\work", { 101, 41 } };
	return { ETaskExecutionKind::Shell, std::move(options), L"Write-Output",
		{ L"", L"with space", L"a'b", L"C:\\tail\\" } };
}

TEST(PowerShellTaskShellLaunchPolicy, PreservesCommandFragmentAndQuotesEveryArgumentToken)
{
	FakeProfiles profiles;
	profiles.Select(terminal::TerminalProfile{ L"C:\\Program Files\\PowerShell\\pwsh.exe" });
	PowerShellTaskShellLaunchPolicy policy(profiles);
	const std::vector<std::wstring> arguments{ L"", L"with space", L"a'b", L"C:\\tail\\" };
	const auto result = policy.Resolve(L"Write-Output", arguments, L"C:\\work", { 101, 41 });

	ASSERT_TRUE(result.Succeeded());
	EXPECT_EQ(L"C:\\Program Files\\PowerShell\\pwsh.exe", result.Options().ExecutablePath());
	EXPECT_EQ((std::vector<std::wstring>{ L"-NoLogo", L"-Command", L"Write-Output '' 'with space' 'a''b' 'C:\\tail\\'" }), result.Options().Arguments());
	EXPECT_EQ(L"C:\\work", result.Options().WorkingDirectory());
	EXPECT_EQ(101, result.Options().InitialSize().Columns());
	EXPECT_EQ(41, result.Options().InitialSize().Rows());

	const auto path = policy.Resolve(L"C:\\a b'c\\x.ps1", arguments, L"C:\\work", { 101, 41 }, true);
	ASSERT_TRUE(path.Succeeded());
	EXPECT_EQ((std::vector<std::wstring>{ L"-NoLogo", L"-Command",
		L"& 'C:\\a b''c\\x.ps1' '' 'with space' 'a''b' 'C:\\tail\\'" }), path.Options().Arguments());
}

TEST(PowerShellTaskShellLaunchPolicy, RejectsNulAndMissingProfile)
{
	FakeProfiles profiles;
	PowerShellTaskShellLaunchPolicy policy(profiles);
	EXPECT_FALSE(policy.Resolve(L"echo", {}, L"C:\\work", { 80, 24 }).Succeeded());
	profiles.Select(terminal::TerminalProfile{ L"pwsh.exe" });
	EXPECT_FALSE(policy.Resolve(std::wstring(L"echo\0bad", 8), {}, L"C:\\work", { 80, 24 }).Succeeded());
	profiles.FailNextDiscovery();
	const auto failed = policy.Resolve(L"echo", {}, L"C:\\work", { 80, 24 });
	EXPECT_FALSE(failed.Succeeded());
	EXPECT_EQ(L"Terminal profile discovery failed.", failed.Diagnostic());
	EXPECT_TRUE(policy.Resolve(L"echo", {}, L"C:\\work", { 80, 24 }).Succeeded());
}

TEST(CTaskTerminalSessionFactory, NativeProfilePolicyOutlivesItsFactory)
{
	auto factory = workbench::tasks::CreateDefaultTaskTerminalSessionFactory();
	ASSERT_NE(nullptr, factory);
	auto session = factory->Create({});
	ASSERT_NE(nullptr, session);
	factory.reset();

	// The raw arguments fit the 65,536-character limit. Quoting each apostrophe doubles
	// their size, so a valid profile must reject this before launching a shell.
	const TaskTerminalLaunchRequest request{
		ETaskExecutionKind::Shell, ShellRequest().terminalLaunchOptions, L"Write-Output",
		std::vector<std::wstring>(8, std::wstring(4096, L'\'')) };
	const auto result = session->Start(request);
	EXPECT_FALSE(result.Succeeded());
	if (result.ErrorCode() == ERROR_FILE_NOT_FOUND) {
		EXPECT_EQ(L"No valid default PowerShell terminal profile is available.", result.Diagnostic());
	} else {
		EXPECT_EQ(ERROR_INVALID_PARAMETER, result.ErrorCode());
		EXPECT_EQ(L"Serialized shell command is too large.", result.Diagnostic());
	}
	session->BeginClose();
	EXPECT_EQ(workbench::tasks::ETaskExecutionSessionCloseKind::Closed,
		session->WaitForClose(std::chrono::steady_clock::now() + std::chrono::seconds(1)).Kind());
}

TEST(CTaskTerminalSessionFactory, ProcessLaunchPreservesExecutableAndArgumentTokens)
{
	auto state = std::make_shared<RecordingBackendState>(23);
	CompletionCapture capture;
	CTaskTerminalSessionFactory factory({}, MakeCreator(state));
	auto session = factory.Create(TaskExecutionSessionCallbacks{ [&](auto value) { capture.Receive(std::move(value)); } });

	ASSERT_TRUE(session->Start(ProcessRequest()).Succeeded());
	ASSERT_TRUE(capture.WaitFor(1));
	{
		const auto recorded = state->Snapshot();
		EXPECT_EQ(L"C:\\tools\\runner.exe", recorded.launch.ExecutablePath());
		EXPECT_EQ((std::vector<std::wstring>{ L"", L"with space", L"a'b", L"C:\\tail\\" }), recorded.launch.Arguments());
		EXPECT_EQ(L"C:\\work", recorded.launch.WorkingDirectory());
	}
	const auto observed = capture.Snapshot();
	ASSERT_EQ(1U, observed.size());
	EXPECT_EQ(ETaskSessionExitKind::Exited, observed.front().Kind());
	EXPECT_EQ(23, observed.front().ExitCode());
}

TEST(CTaskTerminalSessionFactory, LinuxProcessUsesOnlyTheDedicatedTaskBackendAndChildOverrides)
{
	using namespace workbench::tasks;
	const auto folder = platform::uri::Uri::Parse(L"vscode-remote://ssh-remote+Demo/home/Repo");
	ASSERT_TRUE(folder);
	auto state = std::make_shared<RecordingBackendState>();
	unsigned dedicated = 0;
	unsigned local = 0;
	auto boundCreateSession = [&](terminal::TerminalSessionCallbacks callbacks) {
		++local;
		return MakeCreator(state)(std::move(callbacks));
	};
	auto boundCreateTaskSession = [&](terminal::TerminalInstanceId id, terminal::TerminalSessionCallbacks callbacks) {
		EXPECT_TRUE(id.IsValid());
		++dedicated;
		return MakeCreator(state)(std::move(callbacks));
	};
	auto boundResolveLaunch = [&](terminal::TerminalSize, std::wstring_view) {
		++local;
		return ProcessOptions();
	};
	auto boundDecorateLaunch = [&](const auto&, auto& options) {
		++local;
		options.PrependChildPath(L"C:\\shim");
	};
	terminal::TerminalRuntimeServiceDependencies dependencies{
		std::move(boundCreateSession), std::move(boundResolveLaunch), std::move(boundDecorateLaunch),
		std::move(boundCreateTaskSession), {}, {}, { 80, 24 } };
	const auto runtime = std::make_shared<terminal::CTerminalRuntimeService>(std::move(dependencies));
	const auto factory = CreateRemoteRuntimeTaskTerminalSessionFactory(runtime, *folder.Value(), 42);
	ASSERT_TRUE(factory);
	auto options = ProcessOptions();
	options.SetCommand(L"./tools/run", { L"", L"with space", L"a'b", L"$(literal)" });
	options.SetContext(L"/home/Repo/out", options.InitialSize());
	options.ReplaceEnvironment({ { L"Mode", L"A" }, { L"mode", L"B" } });
	const TaskTerminalLaunchRequest request{ .executionKind = ETaskExecutionKind::Process,
		.terminalLaunchOptions = options, .remoteScope = TaskRemoteScope{ *folder.Value(), 42 } };
	const auto capture = std::make_shared<CompletionCapture>();
	auto run = factory->Create({ [capture](auto exit) { capture->Receive(std::move(exit)); } });
	const auto started = run->Start(request);
	ASSERT_TRUE(started.Succeeded());
	ASSERT_TRUE(started.TerminalId().IsValid());
	ASSERT_TRUE(capture->WaitFor(1));
	EXPECT_EQ(1u, dedicated);
	EXPECT_EQ(0u, local);
	{
		const auto recorded = state->Snapshot();
		EXPECT_EQ(options.ExecutablePath(), recorded.launch.ExecutablePath());
		EXPECT_EQ(options.Arguments(), recorded.launch.Arguments());
		EXPECT_EQ(options.WorkingDirectory(), recorded.launch.WorkingDirectory());
		EXPECT_TRUE(recorded.launch.PrependPathDirectories().empty());
		ASSERT_EQ(2u, recorded.launch.EnvironmentOverrides().size());
		EXPECT_EQ(L"Mode", recorded.launch.EnvironmentOverrides()[0].Name());
		EXPECT_EQ(L"A", recorded.launch.EnvironmentOverrides()[0].Value().value_or(L""));
		EXPECT_EQ(L"mode", recorded.launch.EnvironmentOverrides()[1].Name());
		EXPECT_EQ(L"B", recorded.launch.EnvironmentOverrides()[1].Value().value_or(L""));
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
	auto boundCreateTaskSession = [state](terminal::TerminalInstanceId, terminal::TerminalSessionCallbacks callbacks) {
		return MakeCreator(state)(std::move(callbacks));
	};
	terminal::TerminalRuntimeServiceDependencies dependencies{
		{}, {}, {},
		std::move(boundCreateTaskSession), {}, {}, { 80, 24 } };
	const auto runtime = std::make_shared<terminal::CTerminalRuntimeService>(std::move(dependencies));
	const auto factory = CreateRemoteRuntimeTaskTerminalSessionFactory(runtime, *folder.Value(), 7);
	ASSERT_TRUE(factory);
	const auto check = [&](std::wstring command, bool path, std::vector<std::wstring> args, std::wstring expected) {
		terminal::TerminalLaunchOptions options{ {}, {}, root, {} };
		options.ReplaceEnvironment({ { L"ROOT", root } });
		const TaskTerminalLaunchRequest request{ ETaskExecutionKind::Shell, std::move(options),
			std::move(command), std::move(args), path, TaskRemoteScope{ *folder.Value(), 7 } };
		const auto capture = std::make_shared<CompletionCapture>();
		auto run = factory->Create({ [capture](auto exit) { capture->Receive(std::move(exit)); } });
		ASSERT_TRUE(run->Start(request).Succeeded());
		ASSERT_TRUE(capture->WaitFor(1));
		const auto recorded = state->Snapshot();
		EXPECT_EQ(L"/bin/bash", recorded.launch.ExecutablePath());
		EXPECT_EQ((std::vector<std::wstring>{ L"-c", std::move(expected) }), recorded.launch.Arguments());
		EXPECT_EQ(root, recorded.launch.WorkingDirectory());
		ASSERT_EQ(1u, recorded.launch.EnvironmentOverrides().size());
		EXPECT_EQ(root, recorded.launch.EnvironmentOverrides().front().Value().value_or(L""));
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
	auto boundCreateSession = creator;
	const auto localRuntime = std::make_shared<terminal::CTerminalRuntimeService>(creator);
	auto boundCreateTaskSession = [&](terminal::TerminalInstanceId, terminal::TerminalSessionCallbacks callbacks) {
		return creator(std::move(callbacks));
	};
	terminal::TerminalRuntimeServiceDependencies dependencies{
		std::move(boundCreateSession), {}, {},
		std::move(boundCreateTaskSession), {}, {}, { 80, 24 } };
	const auto runtime = std::make_shared<terminal::CTerminalRuntimeService>(std::move(dependencies));
	const auto profiles = std::make_shared<terminal::CDefaultTerminalLaunchProfileService>();
	EXPECT_FALSE(CreateRemoteRuntimeTaskTerminalSessionFactory(localRuntime, *folder.Value(), 7));
	EXPECT_FALSE(CreateRemoteRuntimeTaskTerminalSessionFactory(runtime, *localFolder.Value(), 7));
	EXPECT_FALSE(CreateRemoteRuntimeTaskTerminalSessionFactory(runtime, *folder.Value(), 0));
	EXPECT_FALSE(CreateRuntimeTaskTerminalSessionFactory(runtime, profiles));
	const auto local = CreateRuntimeTaskTerminalSessionFactory(localRuntime, profiles);
	const auto factory = CreateRemoteRuntimeTaskTerminalSessionFactory(runtime, *folder.Value(), 7);
	ASSERT_TRUE(local && factory);
	auto options = ProcessOptions();
	options.SetCommand(L"runner", options.Arguments());
	options.SetContext(L"/home/Repo", options.InitialSize());
	const TaskRemoteScope scope{ *folder.Value(), 7 };
	const TaskTerminalLaunchRequest request{ .executionKind = ETaskExecutionKind::Process,
		.terminalLaunchOptions = options, .remoteScope = scope };
	CTaskTerminalSessionFactory conpty({}, creator);
	EXPECT_FALSE(conpty.Create({})->Start(request).Succeeded());
	EXPECT_FALSE(local->Create({})->Start(request).Succeeded());
	const auto reject = [&](const TaskTerminalLaunchRequest& invalid) {
		EXPECT_FALSE(factory->Create({})->Start(invalid).Succeeded());
	};
	reject(ProcessRequest());
	for (const auto& other : { TaskRemoteScope{ *folder.Value(), 8 }, TaskRemoteScope{ *otherHost.Value(), 7 },
		TaskRemoteScope{ *otherPath.Value(), 7 } }) {
		reject({ .executionKind = ETaskExecutionKind::Process, .terminalLaunchOptions = options, .remoteScope = other });
	}
	const auto rejectOptions = [&](const terminal::TerminalLaunchOptions& invalid) {
		reject({ .executionKind = ETaskExecutionKind::Process, .terminalLaunchOptions = invalid, .remoteScope = scope });
	};
	auto outside = options;
	outside.SetContext(L"/home/Repository", outside.InitialSize());
	rejectOptions(outside);
	auto shim = options;
	shim.PrependChildPath(L"C:\\shim");
	rejectOptions(shim);
	for (const auto* name : { L"SAKURA_TOKEN", L"harness_id", L"WSLENV", L"WSL_INTEROP" }) {
		auto invalid = options;
		invalid.ReplaceEnvironment({ { name, L"forbidden" } });
		rejectOptions(invalid);
	}
	auto emptyPath = options;
	emptyPath.ReplaceEnvironment({ { L"PATH", L"" } });
	rejectOptions(emptyPath);
	reject({ .executionKind = ETaskExecutionKind::Process, .terminalLaunchOptions = options,
		.shellCommand = L"mixed process fields", .remoteScope = scope });
	const auto shell = ShellRequest();
	auto shellOptions = shell.terminalLaunchOptions;
	shellOptions.SetContext(L"/home/Repo", shellOptions.InitialSize());
	// Three quoted arguments exceed the Linux byte limit, five exceed the pre-serialization bound.
	for (const auto count : { 3u, 5u }) {
		reject({ ETaskExecutionKind::Shell, shellOptions, shell.shellCommand,
			std::vector<std::wstring>(count, std::wstring(4096, L'\'')), false, scope });
	}
	EXPECT_EQ(0u, created);
}

TEST(CTaskTerminalSessionFactory, ImmediateWorkerCompletionPreservesSuccessfulStartAndOneTerminalResult)
{
    for (const bool failRead : { false, true }) {
        for (unsigned int iteration = 0; iteration < 128; ++iteration) {
            SCOPED_TRACE(iteration);
            SCOPED_TRACE(failRead);
            auto state = std::make_shared<RecordingBackendState>(23, failRead
                ? terminal::TerminalBackendReadStatus::Failed : terminal::TerminalBackendReadStatus::EndOfFile,
                failRead ? 901U : 0U);
            CompletionCapture capture;
            CTaskTerminalSessionFactory factory({}, MakeCreator(state));
            auto session = factory.Create({ [&](auto value) { capture.Receive(std::move(value)); } });
            const auto start = session->Start(ProcessRequest());
            EXPECT_TRUE(start.Succeeded()) << start.ErrorCode();
            EXPECT_TRUE(capture.WaitFor(1));
            EXPECT_EQ(workbench::tasks::ETaskExecutionSessionCloseKind::Closed,
                session->WaitForClose(std::chrono::steady_clock::now() + std::chrono::seconds(2)).Kind());
            {
                const auto observed = capture.Snapshot();
                ASSERT_EQ(1U, observed.size());
                EXPECT_EQ(failRead ? ETaskSessionExitKind::Failed : ETaskSessionExitKind::Exited,
                    observed.front().Kind());
                if (!failRead) EXPECT_EQ(23U, observed.front().ExitCode());
            }
            {
                const auto recorded = state->Snapshot();
                EXPECT_EQ(1U, recorded.closeRequests);
                EXPECT_EQ(ProcessOptions().Arguments(), recorded.launch.Arguments());
            }
        }
    }
}

TEST(CTaskTerminalSessionFactory, ShellUsesPolicyAndDoesNotAllowMixedProcessFields)
{
	FakeProfiles profiles;
	profiles.Select(terminal::TerminalProfile{ L"pwsh.exe" });
	auto state = std::make_shared<RecordingBackendState>();
	auto policy = std::make_shared<PowerShellTaskShellLaunchPolicy>(profiles);
	CTaskTerminalSessionFactory factory(policy, MakeCreator(state));
	CompletionCapture capture;
	auto session = factory.Create(TaskExecutionSessionCallbacks{ [&](auto value) { capture.Receive(std::move(value)); } });
	ASSERT_TRUE(session->Start(ShellRequest()).Succeeded());
	ASSERT_TRUE(capture.WaitFor(1));
	{
		const auto recorded = state->Snapshot();
		EXPECT_EQ(L"pwsh.exe", recorded.launch.ExecutablePath());
		EXPECT_EQ((std::vector<std::wstring>{ L"-NoLogo", L"-Command", L"Write-Output '' 'with space' 'a''b' 'C:\\tail\\'" }), recorded.launch.Arguments());
	}
	const auto mixed = ShellRequest(L"must-not-pass.exe");
	auto second = factory.Create({});
	EXPECT_FALSE(second->Start(mixed).Succeeded());
}

TEST(CTaskTerminalSessionFactory, StartFailureAndPolicyFailureDoNotPublishAnExit)
{
	auto state = std::make_shared<RecordingBackendState>();
	state->RejectStart(700, L"start rejected");
	CompletionCapture capture;
	CTaskTerminalSessionFactory factory({}, MakeCreator(state));
	auto session = factory.Create(TaskExecutionSessionCallbacks{ [&](auto value) { capture.Receive(std::move(value)); } });
	EXPECT_FALSE(session->Start(ProcessRequest()).Succeeded());
	EXPECT_FALSE(capture.WaitFor(1));

	CTaskTerminalSessionFactory rejected(std::make_shared<RejectingPolicy>(), MakeCreator(state));
	auto shellSession = rejected.Create(TaskExecutionSessionCallbacks{ [&](auto value) { capture.Receive(std::move(value)); } });
	EXPECT_FALSE(shellSession->Start(ShellRequest()).Succeeded());
	EXPECT_FALSE(capture.WaitFor(1));

	// A creator failure must release admission without publishing an exit.
	// The next attempt reaches the same rejecting backend as above.
	unsigned int attempts = 0;
	CTaskTerminalSessionFactory throwing({}, [&](terminal::TerminalSessionCallbacks callbacks) {
		if (++attempts == 1) throw ETaskExecutionKind::Process;
		return MakeCreator(state)(std::move(callbacks));
	});
	auto retry = throwing.Create({ [&](auto value) { capture.Receive(std::move(value)); } });
	const auto first = retry->Start(ProcessRequest());
	EXPECT_FALSE(first.Succeeded());
	EXPECT_EQ(995U, first.ErrorCode());
	EXPECT_FALSE(first.TerminalId().IsValid());
	const auto second = retry->Start(ProcessRequest());
	EXPECT_FALSE(second.Succeeded());
	EXPECT_EQ(700U, second.ErrorCode());
	EXPECT_EQ(2U, attempts);
	EXPECT_TRUE(capture.Snapshot().empty());
}

TEST(CTaskTerminalSessionFactory, MapsNaturalCancelFailureAndCloseExactlyOnceAfterQuiescence)
{
	// Natural process exit retains the actual process exit code.
	{
		auto state = std::make_shared<RecordingBackendState>(42);
		CompletionCapture capture;
		CTaskTerminalSessionFactory factory({}, MakeCreator(state));
		auto session = factory.Create({ [&](auto value) { capture.Receive(std::move(value)); } });
		ASSERT_TRUE(session->Start(ProcessRequest()).Succeeded());
		ASSERT_TRUE(capture.WaitFor(1));
		const auto observed = capture.Snapshot();
		ASSERT_EQ(1U, observed.size());
		EXPECT_EQ(ETaskSessionExitKind::Exited, observed.front().Kind());
		EXPECT_EQ(42, observed.front().ExitCode());
		EXPECT_EQ(workbench::tasks::ETaskExecutionSessionCloseKind::Closed,
			session->WaitForClose(std::chrono::steady_clock::now() + std::chrono::seconds(1)).Kind());
		EXPECT_EQ(1U, capture.Snapshot().size());
	}
	// Semantic cancellation wins over the terminal's forced/closed completion kind.
	{
		auto state = std::make_shared<RecordingBackendState>(99, terminal::TerminalBackendReadStatus::Timeout);
		CompletionCapture capture;
		CTaskTerminalSessionFactory factory({}, MakeCreator(state));
		auto session = factory.Create({ [&](auto value) { capture.Receive(std::move(value)); } });
		ASSERT_TRUE(session->Start(ProcessRequest()).Succeeded());
		session->RequestCancel();
		ASSERT_TRUE(capture.WaitFor(1));
		const auto observed = capture.Snapshot();
		ASSERT_EQ(1U, observed.size());
		EXPECT_EQ(ETaskSessionExitKind::Cancelled, observed.front().Kind());
		EXPECT_EQ(99, observed.front().ExitCode());
		EXPECT_EQ(1U, capture.Snapshot().size());
	}
	// An I/O failure maps to Failed once, and an ordinary close is not cancellation.
	{
		auto state = std::make_shared<RecordingBackendState>(0, terminal::TerminalBackendReadStatus::Failed, 901);
		CompletionCapture capture;
		CTaskTerminalSessionFactory factory({}, MakeCreator(state));
		auto session = factory.Create({ [&](auto value) { capture.Receive(std::move(value)); } });
		ASSERT_TRUE(session->Start(ProcessRequest()).Succeeded());
		ASSERT_TRUE(capture.WaitFor(1));
		EXPECT_EQ(ETaskSessionExitKind::Failed, capture.Snapshot().front().Kind());
		EXPECT_EQ(1U, capture.Snapshot().size());
	}
}

TEST(CTaskTerminalSessionFactory, ExplicitCloseLeavesTerminalStateFinalizationToTaskExecutionService)
{
	auto state = std::make_shared<RecordingBackendState>(31, terminal::TerminalBackendReadStatus::Timeout);
	CompletionCapture capture;
	CTaskTerminalSessionFactory factory({}, MakeCreator(state));
	auto session = factory.Create({ [&](auto value) { capture.Receive(std::move(value)); } });
	ASSERT_TRUE(session->Start(ProcessRequest()).Succeeded());

	session->BeginClose();
	EXPECT_EQ(workbench::tasks::ETaskExecutionSessionCloseKind::Closed,
		session->WaitForClose(std::chrono::steady_clock::now() + std::chrono::seconds(1)).Kind());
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

	auto options = ProcessOptions();
	options.SetCommand(std::wstring(systemDirectory, length) + L"\\cmd.exe",
		{ L"/d", L"/q", L"/c", L"exit /b 37" });
	options.SetContext({}, options.InitialSize());
	const TaskTerminalLaunchRequest request{ ETaskExecutionKind::Process, std::move(options) };

	CompletionCapture capture;
	CTaskTerminalSessionFactory factory(nullptr);
	auto session = factory.Create({ [&](auto value) { capture.Receive(std::move(value)); } });
	const auto started = session->Start(request);
	ASSERT_TRUE(started.Succeeded()) << "Create ConPTY task process failed with " << started.ErrorCode();
	ASSERT_TRUE(capture.WaitFor(1));
	{
		const auto observed = capture.Snapshot();
		ASSERT_EQ(1U, observed.size());
		EXPECT_EQ(ETaskSessionExitKind::Exited, observed.front().Kind());
		EXPECT_EQ(37U, observed.front().ExitCode());
	}
	EXPECT_EQ(workbench::tasks::ETaskExecutionSessionCloseKind::Closed,
		session->WaitForClose(std::chrono::steady_clock::now() + std::chrono::seconds(1)).Kind());
}

std::wstring TaskScreen(const terminal::TerminalModel& model)
{
	std::wstring result;
	for (const auto& row : model.Rows()) {
		for (const auto& cell : row.StoredCells()) if (!cell.continuation) result.append(cell.Text());
		result.push_back(L'\n');
	}
	return result;
}

TEST(CTaskTerminalSessionFactory, ProjectsCompletedRunWithoutRelaunchAndCancelsOnlyTheDeletedRerun)
{
	using namespace workbench::tasks;
	using Action = terminal::TerminalTabManager::TaskCompletionAction;
	auto shell = std::make_shared<RecordingBackendState>();
	shell->ProvideOutput({}, true);
	auto first = std::make_shared<RecordingBackendState>(37);
	first->ProvideOutput({ 'f', 'i', 'r', 's', 't' });
	auto rerun = std::make_shared<RecordingBackendState>();
	rerun->ProvideOutput({}, true);
	std::vector backends{ shell, first, rerun };
	std::size_t launched = 0;
	CompletionCapture capture;
	std::vector<std::uint8_t> observed;
	auto boundCreateSession = [&](terminal::TerminalSessionCallbacks callbacks) {
		return MakeCreator(backends.at(launched++))(std::move(callbacks));
	};
	auto boundResolveLaunch = [](terminal::TerminalSize, std::wstring_view) {
		return ProcessOptions();
	};
	terminal::TerminalRuntimeServiceDependencies dependencies{
		std::move(boundCreateSession), std::move(boundResolveLaunch), {},
		{}, {}, {}, { 80, 24 } };
	const auto runtime = std::make_shared<terminal::CTerminalRuntimeService>(std::move(dependencies));
	terminal::TerminalTabManager tabs(terminal::TerminalTabManagerDependencies{ runtime, {} });
	const auto interactive = tabs.AddTab({ 80, 24 }, L"C:\\work");
	ASSERT_TRUE(interactive);
	EXPECT_FALSE(tabs.AttachTaskTab(tabs.ProjectionSnapshot().front().InstanceId(), L"wrong origin"));
	const auto factory = CreateRuntimeTaskTerminalSessionFactory(runtime, std::make_shared<terminal::CDefaultTerminalLaunchProfileService>());
	auto run = factory->Create({
		[&](auto exit) { capture.Receive(std::move(exit)); },
		[&](auto bytes) { observed.insert(observed.end(), bytes.begin(), bytes.end()); }
	});
	const auto started = run->Start(ProcessRequest());
	ASSERT_TRUE(started.Succeeded());
	ASSERT_TRUE(capture.WaitFor(1));
	EXPECT_EQ((std::vector<std::uint8_t>{ 'f', 'i', 'r', 's', 't' }), observed);
	const auto task = tabs.AttachTaskTab(started.TerminalId(), L"build", false, false, true);
	ASSERT_TRUE(task);
	EXPECT_EQ(interactive, tabs.ActiveTabId());
	EXPECT_EQ(2U, tabs.TabCount());
	ASSERT_NE(nullptr, tabs.Model(*task));
	EXPECT_EQ(runtime->Model(started.TerminalId()), tabs.Model(*task));
	EXPECT_NE(std::wstring::npos, TaskScreen(*tabs.Model(*task)).find(L"first"));
	auto snapshot = tabs.Snapshot().back();
	EXPECT_EQ(L"build", snapshot.TaskLabel());
	ASSERT_TRUE(snapshot.TaskOutcome());
	EXPECT_EQ(37U, snapshot.TaskOutcome()->ProcessExitCode());
	EXPECT_TRUE(snapshot.Failed());
	EXPECT_EQ(Action::Reveal, tabs.TakeTaskCompletionAction(snapshot));
	EXPECT_EQ(Action::None, tabs.TakeTaskCompletionAction(snapshot));
	EXPECT_EQ(task, tabs.AttachTaskTab(started.TerminalId(), L"build"));
	EXPECT_EQ(task, tabs.ActiveTabId());
	EXPECT_FALSE(tabs.ReconcileTopology().selected);
	EXPECT_FALSE(tabs.RestartTab(*task, { 80, 24 }, L"C:\\work"));
	EXPECT_EQ(2U, launched);

	auto again = factory->Create({ [&](auto exit) { capture.Receive(std::move(exit)); } });
	const auto next = again->Start(ProcessRequest());
	ASSERT_TRUE(next.Succeeded());
	const auto second = tabs.AttachTaskTab(next.TerminalId(), L"build");
	ASSERT_TRUE(second);
	EXPECT_NE(task, second);
	EXPECT_EQ(second, tabs.ActiveTabId());
	EXPECT_FALSE(terminal::IsTerminalAtFirstPrompt(tabs.Snapshot().back(), L"C:\\work"));
	auto detached = tabs.DetachTabs();
	ASSERT_TRUE(tabs.AttachTabs(std::move(detached)).Succeeded());
	ASSERT_TRUE(tabs.DeleteTab(*second));
	ASSERT_TRUE(capture.WaitFor(2));
	EXPECT_EQ(ETaskSessionExitKind::Cancelled, capture.Snapshot().back().Kind());
	EXPECT_EQ(3U, launched);
	EXPECT_EQ(2U, tabs.TabCount());
	EXPECT_EQ(runtime->Model(started.TerminalId()), tabs.Model(*task));
	EXPECT_EQ(terminal::TerminalSessionState::Running, tabs.Snapshot().front().State());
}

TEST(CTaskTerminalSessionFactory, CompletedTaskRetainsAllPendingFramesAndDeliversMatcherOutputOnce)
{
	using namespace workbench::tasks;
	using Action = terminal::TerminalTabManager::TaskCompletionAction;
	auto backend = std::make_shared<RecordingBackendState>();
	// Keep more than one UI frame queued until the session callbacks have gone.
	constexpr std::size_t queuedBytes = 96U * 1024U;
	constexpr std::array<std::uint8_t, 4> marker{ 'l', 'a', 's', 't' };
	std::vector<std::uint8_t> expected(queuedBytes + marker.size(), '\r');
	std::ranges::copy(marker, expected.begin() + queuedBytes);
	backend->ProvideOutput(expected, true);
	std::vector<std::uint8_t> observed;
	CompletionCapture capture;
	auto boundCreateSession = MakeCreator(backend);
	terminal::TerminalRuntimeServiceDependencies dependencies{
		std::move(boundCreateSession), {}, {},
		{}, {}, {}, { 80, 24 } };
	const auto runtime = std::make_shared<terminal::CTerminalRuntimeService>(std::move(dependencies));
	terminal::TerminalTabManager tabs(terminal::TerminalTabManagerDependencies{ runtime, {} });
	const auto factory = CreateRuntimeTaskTerminalSessionFactory(runtime, std::make_shared<terminal::CDefaultTerminalLaunchProfileService>());
	auto run = factory->Create({
		[&](auto exit) { capture.Receive(std::move(exit)); },
		[&](auto bytes) { observed.insert(observed.end(), bytes.begin(), bytes.end()); }
	});
	const auto started = run->Start(ProcessRequest());
	ASSERT_TRUE(started.Succeeded());
	const auto task = tabs.AttachTaskTab(started.TerminalId(), L"check", true, true);
	ASSERT_TRUE(task);
	EXPECT_EQ(Action::None, tabs.TakeTaskCompletionAction(tabs.Snapshot().front()));
	backend->ReleaseOutput();
	ASSERT_TRUE(capture.WaitFor(1));
	EXPECT_EQ(expected, observed);
	std::size_t total = 0;
	for (int frame = 0; frame < 16 && total < expected.size(); ++frame) {
		total += tabs.DrainOutput(*task).output.BytesDrained();
	}
	EXPECT_EQ(expected.size(), total);
	EXPECT_EQ(0U, tabs.DrainOutput(*task).output.BytesDrained());
	ASSERT_NE(nullptr, tabs.Model(*task));
	EXPECT_NE(std::wstring::npos, TaskScreen(*tabs.Model(*task)).find(L"last"));
	const auto snapshot = tabs.Snapshot().front();
	ASSERT_TRUE(snapshot.TaskOutcome());
	EXPECT_EQ(0U, snapshot.TaskOutcome()->ProcessExitCode());
	EXPECT_FALSE(snapshot.Failed());
	EXPECT_EQ(Action::Close, tabs.TakeTaskCompletionAction(snapshot));
	EXPECT_EQ(Action::None, tabs.TakeTaskCompletionAction(snapshot));
}

TEST(CTaskTerminalSessionFactory, HiddenTaskProjectsTheSameDiagnosticIntoProblemsAndItsOwnTerminal)
{
	using namespace workbench::tasks;
	const std::string diagnostic = "C:\\ws\\check.cpp(6,1): error C8: compile failed\r\n";
	auto backend = std::make_shared<RecordingBackendState>(1);
	backend->ProvideOutput({ diagnostic.begin(), diagnostic.end() }, true);
	auto boundCreateSession = MakeCreator(backend);
	terminal::TerminalRuntimeServiceDependencies dependencies{
		std::move(boundCreateSession), {}, {},
		{}, {}, {}, { 80, 24 } };
	const auto runtime = std::make_shared<terminal::CTerminalRuntimeService>(std::move(dependencies));
	const auto factory = CreateRuntimeTaskTerminalSessionFactory(runtime, std::make_shared<terminal::CDefaultTerminalLaunchProfileService>());
	terminal::CTerminalTool tool(terminal::TerminalTabManagerDependencies{ runtime, {} });
	workbench::problems::MarkerService markers;
	workbench::output::OutputService output;
	std::mutex mutex;
	std::condition_variable condition;
	bool finished = false;
	TaskExecutionService service(factory, {}, MakeTaskRunObserverFactory(markers, output,
		std::make_shared<CTaskMarkerGenerationBook>()));
	auto subscription = service.Observe([&](const TaskExecutionServiceChange& change) {
		if (!IsTerminalTaskRunState(change.state)) return;
		std::lock_guard lock(mutex);
		finished = true;
		condition.notify_all();
	});
	ASSERT_TRUE(subscription);
	TaskConfigurationDefinition::Builder taskDefinition(L"compile");
	taskDefinition.Command(ETaskExecutionKind::Process, L"C:\\tools\\runner.exe");
	taskDefinition.Matchers({ L"$msCompile" });
	const auto definition = std::move(taskDefinition).Build();
	const TaskExecutionStartRequest request{ { "run.check", std::nullopt }, definition, { 80, 24 } };
	const auto started = service.Start(request);
	ASSERT_TRUE(started.Succeeded()) << started.Diagnostic();
	const auto task = tool.AttachTaskTerminal(started.TerminalId(), definition.Label(), false);
	ASSERT_TRUE(task);
	EXPECT_EQ(L"compile", tool.ActiveTerminalTitle());
	const auto replay = service.Start(request);
	EXPECT_EQ(ETaskExecutionOperationStatus::Replayed, replay.Status());
	EXPECT_EQ(started.TerminalId(), replay.TerminalId());
	EXPECT_EQ(task, tool.AttachTaskTerminal(replay.TerminalId(), definition.Label(), false));
	EXPECT_EQ(1U, tool.TabCount());
	backend->ReleaseOutput();
	{
		std::unique_lock lock(mutex);
		ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds(2), [&] { return finished; }));
	}
	subscription.reset();
	const auto problems = markers.Snapshot();
	ASSERT_EQ(1U, problems.Resources().size());
	const auto expected = platform::uri::Uri::FromWindowsPath(L"C:\\ws\\check.cpp");
	ASSERT_TRUE(expected);
	EXPECT_EQ(expected.Value()->ToString(), problems.Resources().front().Resource().ToString());
	// An HWND-less tool has no message pump. Re-activation drains the pending
	// frame in this test after Problems has already observed the final bytes.
	ASSERT_TRUE(tool.EnsureSessionStarted());
	EXPECT_EQ(L"compile [1]", tool.ActiveTerminalTitle());
	ASSERT_NE(nullptr, runtime->Model(started.TerminalId()));
	EXPECT_NE(std::wstring::npos, TaskScreen(*runtime->Model(started.TerminalId())).find(L"compile failed"));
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
		const fs::path path;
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

	auto boundDefaultWorkingDirectory = root.native();
	auto boundCreateSession = [](terminal::TerminalSessionCallbacks callbacks) {
		return std::make_unique<terminal::CTerminalSession>(terminal::CreateConPtyTerminalBackend(), std::move(callbacks));
	};
	terminal::TerminalRuntimeServiceDependencies dependencies{
		std::move(boundCreateSession), {}, {},
		{}, {}, std::move(boundDefaultWorkingDirectory), { 80, 24 } };
	const auto runtime = std::make_shared<terminal::CTerminalRuntimeService>(std::move(dependencies));
	const auto factory = CreateRuntimeTaskTerminalSessionFactory(runtime, std::make_shared<terminal::CDefaultTerminalLaunchProfileService>());
	terminal::TerminalTabManager tabs(terminal::TerminalTabManagerDependencies{ runtime, {} });
	for (const bool explicitCwd : { false, true }) {
		SCOPED_TRACE(explicitCwd);
		std::string json = R"({"version":"2.0.0","tasks":[{"label":"check","type":"process","command":)" + command;
		json += R"(,"args":["/d","/c","exit /b 16"],"options":{)";
		if (explicitCwd) json += R"("cwd":"${workspaceFolder}",)";
		json += R"("env":{"TASK_ROOT":"${workspaceFolder}","os":"task-override"}},
			"windows":{"args":["/d","/q","/v:off","/c",".\\check.cmd","${workspaceFolder}"]}}]})";
		CWorkspaceArtifactDocumentService artifacts;
		ASSERT_TRUE(artifacts.Apply({ EWorkspaceArtifactDocumentKind::Tasks, EWorkspaceArtifactDocumentSource::Folder,
			*folder.Value(), *resource.Value(), 1, 1, std::move(json) }).Succeeded());
		CTaskConfigurationCatalog catalog;
		ASSERT_EQ(ETaskConfigurationCatalogStatus::Applied, catalog.Apply(artifacts.Tasks(*folder.Value())).status);
		const auto snapshot = catalog.Snapshot();
		ASSERT_EQ(1U, snapshot.Definitions().size());
		const auto& definition = snapshot.Definitions().front();
		ASSERT_TRUE(definition.IsRunnable());

		std::mutex mutex;
		std::condition_variable condition;
		bool finished = false;
		TaskExecutionService service(factory);
		auto subscription = service.Observe([&](const TaskExecutionServiceChange& change) {
			if (!IsTerminalTaskRunState(change.state)) return;
			std::lock_guard lock(mutex);
			finished = true;
			condition.notify_all();
		});
		ASSERT_TRUE(subscription);
		const auto start = service.Start({ { "check-folder-launch", std::nullopt }, definition, { 80, 24 } });
		ASSERT_TRUE(start.Succeeded()) << start.Diagnostic();
		{
			std::unique_lock lock(mutex);
			ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds(5), [&] { return finished; }));
		}
		subscription.reset();
		const auto result = service.Snapshot();
		ASSERT_EQ(1U, result.runs.size());
		EXPECT_EQ(ETaskExecutionRunState::Exited, result.runs.front().state) << result.runs.front().diagnostic;
		EXPECT_EQ(37U, result.runs.front().exitCode);
		ASSERT_TRUE(start.TerminalId().IsValid());
		const auto tab = tabs.AttachTaskTab(start.TerminalId(), definition.Label());
		ASSERT_TRUE(tab);
		ASSERT_NE(nullptr, tabs.Model(*tab));
		EXPECT_NE(std::wstring::npos, TaskScreen(*tabs.Model(*tab)).find(L"sakura-task-output"));
		EXPECT_TRUE(tabs.Snapshot().back().Failed());
		EXPECT_TRUE(service.Stop().Succeeded());
	}
}

TEST(CTaskTerminalSessionFactory, OutputAvailableDrainsBoundedTerminalQueueIntoSink)
{
	for (const bool throwOnDelivery : { false, true }) {
		SCOPED_TRACE(throwOnDelivery);
		auto state = std::make_shared<RecordingBackendState>();
		state->ProvideOutput({ 'o', 'u', 't' });
		std::mutex outputMutex;
		std::vector<std::uint8_t> output;
		CompletionCapture capture;
		std::vector<std::uint8_t> observed;
		enum class DeliveryFailure { Sink, Observer, Exit };
		CTaskTerminalSessionFactory factory({}, MakeCreator(state), [&](std::span<const std::uint8_t> bytes) {
			std::lock_guard lock(outputMutex);
			output.insert(output.end(), bytes.begin(), bytes.end());
			if (throwOnDelivery) throw DeliveryFailure::Sink;
		});
		auto session = factory.Create({
			[&](auto value) {
				capture.Receive(std::move(value));
				if (throwOnDelivery) throw DeliveryFailure::Exit;
			},
			[&](std::span<const std::uint8_t> bytes) {
				std::lock_guard lock(outputMutex);
				observed.insert(observed.end(), bytes.begin(), bytes.end());
				if (throwOnDelivery) throw DeliveryFailure::Observer;
			}
		});
		ASSERT_TRUE(session->Start(ProcessRequest()).Succeeded());
		ASSERT_TRUE(capture.WaitFor(1));
		EXPECT_EQ(workbench::tasks::ETaskExecutionSessionCloseKind::Closed,
			session->WaitForClose(std::chrono::steady_clock::now() + std::chrono::seconds(2)).Kind());
		EXPECT_EQ(1U, capture.Snapshot().size());
		std::lock_guard lock(outputMutex);
		EXPECT_EQ((std::vector<std::uint8_t>{ 'o', 'u', 't' }), output);
		EXPECT_EQ(output, observed);
	}
}

} // namespace
