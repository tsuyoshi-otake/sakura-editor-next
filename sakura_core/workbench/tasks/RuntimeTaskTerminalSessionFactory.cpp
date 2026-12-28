/*! @file @brief Task execution adapter for the process-owned terminal runtime. */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <numeric>
#include <sakura/foundation/CallbackBoundary.h>
#include "workbench/tasks/RuntimeTaskTerminalSessionFactory.h"

#include "remote/terminal/RemoteTerminalBackend.h"
#include "terminal/DefaultTerminalLaunchProfileService.h"
#include "terminal/runtime/TerminalRuntimeService.h"
#include "workbench/tasks/TaskTerminalSessionFactory.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>

namespace workbench::tasks {
namespace {

constexpr std::size_t kMaximumCommandCharacters = 4096;
constexpr std::size_t kMaximumArgumentCharacters = 4096;
constexpr std::size_t kMaximumArguments = 64;
constexpr std::size_t kMaximumSerializedCommandCharacters = 64u * 1024u;
constexpr std::uint16_t kMaximumTerminalDimension = 1000;
std::atomic<std::uint64_t> g_nextTaskRuntimeOperation{ 1 };

terminal::HarnessOperationId AllocateOperationId(std::uint64_t& value) noexcept
{
	terminal::HarnessOperationId result;
	value = g_nextTaskRuntimeOperation.fetch_add(1, std::memory_order_relaxed);
	if (value == 0 || value == (std::numeric_limits<std::uint64_t>::max)()) return {};
	for (std::size_t index = 0; index < sizeof(value); ++index) {
		result.value[index] = static_cast<std::uint8_t>(value >> (index * 8));
	}
	return result;
}

bool Bounded(const std::wstring_view value, const std::size_t limit) noexcept
{
	return value.size() <= limit && value.find(L'\0') == std::wstring_view::npos;
}

bool ValidProcessArgument(const std::wstring_view argument) noexcept
{
	return Bounded(argument, kMaximumArgumentCharacters);
}

bool ValidSize(const terminal::TerminalSize size) noexcept
{
	return size.Columns() != 0 && size.Rows() != 0
		&& size.Columns() <= kMaximumTerminalDimension && size.Rows() <= kMaximumTerminalDimension;
}

std::optional<terminal::TerminalLaunchOptions> ResolveLaunch(
	const TaskTerminalLaunchRequest& request,
	terminal::CDefaultTerminalLaunchProfileService& profiles,
	std::uint32_t& errorCode)
{
	errorCode = ERROR_INVALID_PARAMETER;
	if (request.remoteScope || !ValidSize(request.terminalLaunchOptions.InitialSize())
		|| !Bounded(request.terminalLaunchOptions.WorkingDirectory(), kMaximumCommandCharacters)) return std::nullopt;
	if (request.executionKind == ETaskExecutionKind::Process) {
		if (!request.shellCommand.empty() || !request.shellArguments.empty() || request.shellCommandIsPath
			|| request.terminalLaunchOptions.ExecutablePath().empty()
			|| !Bounded(request.terminalLaunchOptions.ExecutablePath(), kMaximumCommandCharacters)
			|| request.terminalLaunchOptions.Arguments().size() > kMaximumArguments) return std::nullopt;
		if (!std::ranges::all_of(request.terminalLaunchOptions.Arguments(), ValidProcessArgument)) return std::nullopt;
		errorCode = ERROR_SUCCESS;
		return request.terminalLaunchOptions;
	}
	if (request.executionKind != ETaskExecutionKind::Shell
		|| !request.terminalLaunchOptions.ExecutablePath().empty()
		|| !request.terminalLaunchOptions.Arguments().empty()
		|| request.shellCommand.empty()
		|| !Bounded(request.shellCommand, kMaximumCommandCharacters)
		|| request.shellArguments.size() > kMaximumArguments) return std::nullopt;
	auto options = profiles.Resolve(request.terminalLaunchOptions.InitialSize(),
		request.terminalLaunchOptions.WorkingDirectory());
	if (!options || options->ExecutablePath().empty()) {
		errorCode = ERROR_FILE_NOT_FOUND;
		return std::nullopt;
	}
	options->AppendEnvironment(request.terminalLaunchOptions.EnvironmentOverrides());
	std::wstring script = request.shellCommandIsPath
		? L"& " + PowerShellTaskShellLaunchPolicy::QuoteArgument(request.shellCommand)
		: request.shellCommand;
	for (const auto& argument : request.shellArguments) {
		if (!Bounded(argument, kMaximumArgumentCharacters)) return std::nullopt;
		const auto quoted = PowerShellTaskShellLaunchPolicy::QuoteArgument(argument);
		if (script.size() + 1 + quoted.size() > kMaximumSerializedCommandCharacters) return std::nullopt;
		script.push_back(L' ');
		script += quoted;
	}
	options->SetCommand(options->ExecutablePath(), { L"-NoLogo", L"-Command", std::move(script) });
	errorCode = ERROR_SUCCESS;
	return options;
}

bool AppendBashWord(std::wstring& script, std::wstring_view value)
{
	if (!Bounded(value, kMaximumArgumentCharacters)) return false;
	// A literal apostrophe closes the quoted word, escapes the apostrophe,
	// and resumes single quoting. Empty words must survive as two quotes.
	const auto extra = static_cast<std::size_t>(std::count(value.begin(), value.end(), L'\'')) * 3;
	const auto size = (script.empty() ? 0u : 1u) + 2 + value.size() + extra;
	if (size > kMaximumSerializedCommandCharacters - script.size()) return false;
	if (!script.empty()) script.push_back(L' ');
	script.push_back(L'\'');
	for (const auto c : value) {
		if (c == L'\'') script += L"'\\''";
		else script.push_back(c);
	}
	script.push_back(L'\'');
	return true;
}

std::optional<terminal::TerminalLaunchOptions> ResolveLinuxLaunch(
	const TaskTerminalLaunchRequest& request, const TaskRemoteScope& scope, std::uint32_t& errorCode)
{
	errorCode = ERROR_INVALID_PARAMETER;
	if (!request.remoteScope || !scope.Matches(*request.remoteScope)) return std::nullopt;
	const auto& original = request.terminalLaunchOptions;
	if (!ValidSize(original.InitialSize()) || !original.PrependPathDirectories().empty() ||
		original.EnvironmentOverrides().size() > 64 || original.Arguments().size() > kMaximumArguments ||
		request.shellArguments.size() > kMaximumArguments) return std::nullopt;

	terminal::TerminalLaunchOptions options;
	options.SetContext(original.WorkingDirectory(), original.InitialSize());
	options.ReplaceEnvironment(original.EnvironmentOverrides());
	if (request.executionKind == ETaskExecutionKind::Process) {
		if (!request.shellCommand.empty() || !request.shellArguments.empty() || request.shellCommandIsPath ||
			!Bounded(original.ExecutablePath(), kMaximumCommandCharacters)) return std::nullopt;
		if (!std::ranges::all_of(original.Arguments(), ValidProcessArgument)) return std::nullopt;
		options.SetCommand(original.ExecutablePath(), original.Arguments());
	}
	else if (request.executionKind == ETaskExecutionKind::Shell) {
		if (!original.ExecutablePath().empty() || !original.Arguments().empty() ||
			request.shellCommand.empty() || !Bounded(request.shellCommand, kMaximumCommandCharacters)) return std::nullopt;
		std::wstring script;
		if (!request.shellCommandIsPath && request.shellArguments.empty()) {
			// A standalone configured shell command is source. No filesystem
			// token may be interpolated into it by this adapter.
			if (request.shellCommand.find(L"${") != request.shellCommand.npos) return std::nullopt;
			script = request.shellCommand;
		}
		else {
			if (!AppendBashWord(script, request.shellCommand)) return std::nullopt;
			const auto& arguments = request.shellArguments;
			if (!std::accumulate(arguments.begin(), arguments.end(), true,
				[&](bool valid, const auto& argument) { return valid && AppendBashWord(script, argument); })) {
				return std::nullopt;
			}
		}
		options.SetCommand(L"/bin/bash", { L"-c", std::move(script) });
	}
	else return std::nullopt;

	if (!remote::IsValidRemoteTaskLaunch(options, scope.Folder().Path())) return std::nullopt;
	errorCode = ERROR_SUCCESS;
	return options;
}

class CRuntimeTaskExecutionSession final : public ITaskExecutionSession {
public:
	CRuntimeTaskExecutionSession(std::shared_ptr<terminal::CTerminalRuntimeService> runtime,
		std::shared_ptr<terminal::CDefaultTerminalLaunchProfileService> profiles,
		std::optional<TaskRemoteScope> remoteScope,
		TaskExecutionSessionCallbacks callbacks)
		: m_shared(std::make_shared<Shared>(std::move(runtime), std::move(profiles),
			std::move(remoteScope), std::move(callbacks)))
	{
	}

	TaskExecutionSessionStartResult Start(const TaskTerminalLaunchRequest& request) override
	{
		const auto shared = m_shared;
		if (!shared || !shared->runtime || (!shared->profiles && !shared->remoteScope) ||
			shared->runtime->HasDedicatedTaskSessionFactory() != shared->remoteScope.has_value()) {
			return TaskExecutionSessionStartResult::Failure(ERROR_INVALID_STATE,
				L"The process terminal runtime is unavailable.");
		}
		{
			const std::lock_guard lock(shared->mutex);
			if (shared->started || shared->starting || shared->closed) {
				return TaskExecutionSessionStartResult::Failure(ERROR_INVALID_STATE,
					L"The Task terminal was already started or closed.");
			}
			shared->starting = true;
		}
		StartAttempt attempt(*shared);
		std::uint32_t errorCode{};
		auto launch = shared->remoteScope
			? ResolveLinuxLaunch(request, *shared->remoteScope, errorCode)
			: ResolveLaunch(request, *shared->profiles, errorCode);
		if (!launch) {
			return TaskExecutionSessionStartResult::Failure(errorCode,
				L"The Task terminal launch request is invalid or no shell profile is available.");
		}
		std::uint64_t taskNumber{};
		const auto operationId = AllocateOperationId(taskNumber);
		if (!operationId.IsValid()) {
			return TaskExecutionSessionStartResult::Failure(ERROR_NOT_ENOUGH_MEMORY,
				L"The Task operation identity space is exhausted.");
		}
		auto subscription = shared->runtime->ObserveEvents(shared, &Shared::OnEvent);
		if (!subscription) {
			return TaskExecutionSessionStartResult::Failure(ERROR_INVALID_STATE,
				L"The process terminal runtime could not deliver Task completion.");
		}
		const auto runId = "task-" + std::to_string(taskNumber);
		// Install before CreateInstance starts the reader. A short task can emit
		// its entire output and exit before the instance ID is returned.
		const auto create = terminal::TerminalCreateRequest::Task(operationId,
			terminal::TerminalChildEnvironmentPolicy::TaskWithoutHarnessShim, std::move(*launch), runId,
			[weak = std::weak_ptr<Shared>(shared)](std::span<const std::uint8_t> bytes) {
				if (const auto current = weak.lock(); current && current->callbacks.output) {
					current->callbacks.output(bytes);
				}
			});
		const auto created = shared->runtime->CreateInstance(create);
		if (!created.Succeeded()) {
			return TaskExecutionSessionStartResult::Failure(ERROR_GEN_FAILURE,
				L"The process terminal runtime rejected the Task launch.");
		}
		const bool closeAfterStart = attempt.Commit(created.instanceId, std::move(subscription));
		if (closeAfterStart) shared->runtime->BeginCloseInstance(
			created.instanceId, terminal::TerminalInstanceCloseReason::Explicit);
		if (const auto* instance = shared->runtime->Instance(created.instanceId)) {
			const auto snapshot = instance->Snapshot();
			if (snapshot.activity.outcome) shared->Complete(*snapshot.activity.outcome);
		}
		return TaskExecutionSessionStartResult::Success(created.instanceId);
	}

	void RequestCancel() noexcept override
	{
		const auto shared = m_shared;
		if (!shared) return;
		terminal::TerminalInstanceId id;
		{
			const std::lock_guard lock(shared->mutex);
			shared->cancelRequested = true;
			id = shared->instanceId;
		}
		if (shared->runtime && id.IsValid()) {
			shared->runtime->BeginCloseInstance(id, terminal::TerminalInstanceCloseReason::Cancel);
		}
	}

	void BeginClose() noexcept override
	{
		const auto shared = m_shared;
		if (!shared) return;
		terminal::TerminalInstanceId id;
		{
			const std::lock_guard lock(shared->mutex);
			shared->closed = true;
			id = shared->instanceId;
		}
		if (shared->runtime && id.IsValid()) {
			shared->runtime->BeginCloseInstance(id, terminal::TerminalInstanceCloseReason::Explicit);
		}
	}

	TaskExecutionSessionCloseResult WaitForClose(
		const std::chrono::steady_clock::time_point deadline) noexcept override
	{
		BeginClose();
		const auto shared = m_shared;
		if (!shared || !shared->runtime) return TaskExecutionSessionCloseResult::Closed();
		terminal::TerminalInstanceId id;
		{
			const std::lock_guard lock(shared->mutex);
			id = shared->instanceId;
		}
		if (!id.IsValid()) return TaskExecutionSessionCloseResult::Closed();
		const auto result = shared->runtime->WaitForInstanceClose(id, deadline);
		if (result.status == terminal::TerminalInstanceCloseWaitStatus::InProgress) {
			return TaskExecutionSessionCloseResult::HostFailure(ERROR_OPERATION_IN_PROGRESS,
				L"The Task terminal is closing on its completion callback.");
		}
		if (result.status == terminal::TerminalInstanceCloseWaitStatus::DeadlineExceeded) {
			return TaskExecutionSessionCloseResult::TimedOut(
				L"The Task terminal exceeded its bounded shutdown deadline after quiescing.");
		}
		terminal::TerminalSubscription retired;
		{
			const std::lock_guard lock(shared->mutex);
			retired = std::move(shared->subscription);
		}
		retired.Reset();
		return result.status == terminal::TerminalInstanceCloseWaitStatus::Closed
			? TaskExecutionSessionCloseResult::Closed()
			: TaskExecutionSessionCloseResult::HostFailure(ERROR_INVALID_STATE,
				L"The Task terminal instance disappeared before close completed.");
	}

private:
	class Shared final {
		friend class CRuntimeTaskExecutionSession;
	public:
		Shared(std::shared_ptr<terminal::CTerminalRuntimeService> runtimeValue,
			std::shared_ptr<terminal::CDefaultTerminalLaunchProfileService> profilesValue,
			std::optional<TaskRemoteScope> scope,
			TaskExecutionSessionCallbacks callbackValue)
			: runtime(std::move(runtimeValue)), profiles(std::move(profilesValue)),
			  remoteScope(std::move(scope)), callbacks(std::move(callbackValue)) {}

		void OnEvent(const terminal::TerminalInstanceEvent& event) noexcept
		{
			terminal::TerminalInstanceId current;
			{
				const std::lock_guard lock(mutex);
				current = instanceId;
			}
			if (!current.IsValid() || event.coordinate.instanceId != current) return;
			if (event.kind == terminal::TerminalInstanceEventKind::Completed && event.outcome) {
				Complete(*event.outcome);
			}
		}

		void Complete(const terminal::TerminalInstanceOutcome& outcome) noexcept
		{
			// Completion follows reader quiescence, including its last observer
			// callback. The panel can still have one or more frames to paint.
			ETaskSessionExitKind kind;
			{
				const std::lock_guard lock(mutex);
				if (completionDelivered) return;
				if (closed && !cancelRequested) {
					completionDelivered = true;
					return;
				}
				completionDelivered = true;
				if (cancelRequested || outcome.Kind() == terminal::TerminalInstanceOutcomeKind::Cancelled) {
					kind = ETaskSessionExitKind::Cancelled;
				} else if (outcome.Kind() == terminal::TerminalInstanceOutcomeKind::Exited) {
					kind = ETaskSessionExitKind::Exited;
				} else {
					kind = ETaskSessionExitKind::Failed;
				}
			}
			// The event route or Start caller holds Shared for this delivery.
			// No user capture is copied or invoked while claiming completion.
			if (!callbacks.exited) return;
			std::wstring diagnostic;
			if (kind == ETaskSessionExitKind::Failed) {
				(void)platform::foundation::CallbackBoundary::Try([&] {
					diagnostic = L"The process terminal runtime reported a Task failure.";
				});
			}
			(void)platform::foundation::CallbackBoundary::Try([&] {
				callbacks.exited({ kind, outcome.ProcessExitCode().value_or(0), std::move(diagnostic) });
			});
		}

	private:
		std::mutex mutex;
		const std::shared_ptr<terminal::CTerminalRuntimeService> runtime;
		const std::shared_ptr<terminal::CDefaultTerminalLaunchProfileService> profiles;
		const std::optional<TaskRemoteScope> remoteScope;
		const TaskExecutionSessionCallbacks callbacks;
		terminal::TerminalSubscription subscription;
		terminal::TerminalInstanceId instanceId;
		bool started{};
		bool starting{};
		bool closed{};
		bool cancelRequested{};
		bool completionDelivered{};
	};

	//! Roll back the in-flight flag on every failed launch, including exceptions.
	//! The event route stays local until it can be published with the instance.
	class StartAttempt final {
	public:
		explicit StartAttempt(Shared& owner) noexcept : m_owner(owner) {}
		~StartAttempt()
		{
			if (m_committed) return;
			const std::lock_guard lock(m_owner.mutex);
			m_owner.starting = false;
		}
		[[nodiscard]] bool Commit(terminal::TerminalInstanceId id, terminal::TerminalSubscription subscription)
		{
			const std::lock_guard lock(m_owner.mutex);
			m_owner.subscription = std::move(subscription);
			m_owner.instanceId = id;
			m_owner.started = true;
			m_owner.starting = false;
			m_committed = true;
			return m_owner.closed;
		}
	private:
		Shared& m_owner;
		bool m_committed{};
	};

	std::shared_ptr<Shared> m_shared;
};

class CRuntimeTaskTerminalSessionFactory final : public ITaskExecutionSessionFactory {
public:
	CRuntimeTaskTerminalSessionFactory(std::shared_ptr<terminal::CTerminalRuntimeService> runtime,
		std::shared_ptr<terminal::CDefaultTerminalLaunchProfileService> profiles,
		std::optional<TaskRemoteScope> remoteScope = {})
		: m_runtime(std::move(runtime)), m_profiles(std::move(profiles)), m_remoteScope(std::move(remoteScope)) {}

	std::unique_ptr<ITaskExecutionSession> Create(
		const TaskExecutionSessionCallbacks& callbacks) override
	{
		return std::make_unique<CRuntimeTaskExecutionSession>(m_runtime, m_profiles, m_remoteScope, callbacks);
	}

private:
	std::shared_ptr<terminal::CTerminalRuntimeService> m_runtime;
	std::shared_ptr<terminal::CDefaultTerminalLaunchProfileService> m_profiles;
	std::optional<TaskRemoteScope> m_remoteScope;
};

} // namespace

std::shared_ptr<ITaskExecutionSessionFactory> CreateRuntimeTaskTerminalSessionFactory(
	std::shared_ptr<terminal::CTerminalRuntimeService> runtime,
	std::shared_ptr<terminal::CDefaultTerminalLaunchProfileService> profiles)
{
	if (!runtime || !profiles || runtime->HasDedicatedTaskSessionFactory()) return {};
	return std::make_shared<CRuntimeTaskTerminalSessionFactory>(
		std::move(runtime), std::move(profiles));
}

std::shared_ptr<ITaskExecutionSessionFactory> CreateRemoteRuntimeTaskTerminalSessionFactory(
	std::shared_ptr<terminal::CTerminalRuntimeService> runtime,
	const platform::uri::Uri& folder, std::uint64_t epoch)
{
	TaskRemoteScope scope{ folder, epoch };
	if (!runtime || !runtime->HasDedicatedTaskSessionFactory() || !scope.IsValid()) return {};
	return std::make_shared<CRuntimeTaskTerminalSessionFactory>(std::move(runtime), nullptr, std::move(scope));
}

} // namespace workbench::tasks
