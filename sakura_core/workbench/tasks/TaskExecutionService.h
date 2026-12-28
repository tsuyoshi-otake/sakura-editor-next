/*! @file
 * @brief Bounded task-to-terminal orchestration independent of Win32 and ConPTY.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include "terminal/runtime/TerminalRuntimeTypes.h"
#include "workbench/tasks/TaskConfigurationCatalog.h"

#include <cstddef>
#include <cstdint>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace workbench::tasks {

//! Caller identity used to make a task start/cancel/close exactly replayable.
class TaskExecutionOperation final {
public:
	explicit TaskExecutionOperation(std::string id)
		: TaskExecutionOperation(std::move(id), std::nullopt) {}
	TaskExecutionOperation(std::string id, std::optional<std::uint64_t> expected)
		: m_operationId(std::move(id)), m_expectedRevision(expected) {}

	[[nodiscard]] const std::string& Id() const noexcept { return m_operationId; }
	[[nodiscard]] std::optional<std::uint64_t> ExpectedRevision() const noexcept { return m_expectedRevision; }

private:
	std::string m_operationId;
	std::optional<std::uint64_t> m_expectedRevision;
};

//! Exact accepted Linux folder and live connection epoch. Never compare
//! authorities or POSIX paths using Windows or generic URI case folding.
class TaskRemoteScope final {
	platform::uri::Uri folderUri;
	std::uint64_t generation;

public:
	TaskRemoteScope(const platform::uri::Uri& root, std::uint64_t epoch)
		: folderUri(root), generation(epoch) {}

	[[nodiscard]] const platform::uri::Uri& Folder() const noexcept { return folderUri; }
	[[nodiscard]] std::uint64_t Generation() const noexcept { return generation; }

	[[nodiscard]] bool IsValid() const noexcept;
	[[nodiscard]] bool Matches(const TaskRemoteScope& other) const noexcept;
};

/*! 
	@brief A launch description passed to the host-owned terminal policy.

	Process tasks map directly to `terminalLaunchOptions.ExecutablePath()` and its
	argument vector. Shell tasks deliberately leave that executable path empty:
	the factory chooses the shell/interpreter and its quoting policy, and receives
	the command and argument tokens separately. This service never concatenates a
	command line or assumes PowerShell/cmd.exe.
*/
struct TaskTerminalLaunchRequest final {
	//! The service publishes an expanded command, options and scope together.
	//! A host still validates the complete request against its own policy.
	const ETaskExecutionKind executionKind{ ETaskExecutionKind::Shell };
	const terminal::TerminalLaunchOptions terminalLaunchOptions;
	const std::wstring shellCommand{};
	const std::vector<std::wstring> shellArguments{};
	//! A workspace-derived executable path is data, never a shell script fragment.
	const bool shellCommandIsPath{};
	//! Absent for local tasks. A bound remote task must never enter a local factory.
	const std::optional<TaskRemoteScope> remoteScope{};
};

enum class ETaskSessionExitKind : std::uint8_t {
	Exited,
	Cancelled,
	Failed,
};

//! Completion is published once, with a best-effort diagnostic. A cancelled
//! session can still carry the process error observed during shutdown.
class TaskSessionExit final {
public:
	explicit TaskSessionExit(ETaskSessionExitKind kind) noexcept : TaskSessionExit(kind, 0) {}
	TaskSessionExit(ETaskSessionExitKind kind, std::uint32_t code, std::wstring diagnostic = {}) noexcept
		: m_kind(kind), m_exitCode(code), m_diagnostic(std::move(diagnostic)) {}

	[[nodiscard]] ETaskSessionExitKind Kind() const noexcept { return m_kind; }
	[[nodiscard]] std::uint32_t ExitCode() const noexcept { return m_exitCode; }
	[[nodiscard]] const std::wstring& Diagnostic() const noexcept { return m_diagnostic; }

private:
	ETaskSessionExitKind m_kind;
	std::uint32_t m_exitCode;
	std::wstring m_diagnostic;
};

struct TaskExecutionSessionCallbacks final {
	//! May arrive synchronously from Start or asynchronously from a host worker,
	//! but only after the host process and its worker callbacks are quiescent.
	std::function<void(TaskSessionExit)> exited;
	//! Raw process output for this session, in arrival order. The span
	//! borrows the callback's storage; an observer must copy what it keeps.
	//! Optional: sessions without an observer still drain for the terminal UI.
	std::function<void(std::span<const std::uint8_t>)> output;
};

class TaskExecutionSessionStartResult final {
public:
	//! Only a successful runtime-backed session can be projected by the native panel.
	[[nodiscard]] static TaskExecutionSessionStartResult Success(terminal::TerminalInstanceId instance = {}) noexcept
	{
		return { true, 0, {}, instance };
	}
	[[nodiscard]] static TaskExecutionSessionStartResult Failure(std::uint32_t errorCode, std::wstring diagnostic) noexcept
	{
		return { false, errorCode, std::move(diagnostic), {} };
	}

	[[nodiscard]] bool Succeeded() const noexcept { return m_succeeded; }
	[[nodiscard]] std::uint32_t ErrorCode() const noexcept { return m_errorCode; }
	[[nodiscard]] const std::wstring& Diagnostic() const noexcept { return m_diagnostic; }
	[[nodiscard]] terminal::TerminalInstanceId TerminalId() const noexcept { return m_instance; }

private:
	TaskExecutionSessionStartResult(bool succeeded, std::uint32_t errorCode,
		std::wstring diagnostic, terminal::TerminalInstanceId instance) noexcept
		: m_succeeded(succeeded), m_errorCode(errorCode), m_diagnostic(std::move(diagnostic)), m_instance(instance) {}

	bool m_succeeded;
	std::uint32_t m_errorCode;
	std::wstring m_diagnostic;
	terminal::TerminalInstanceId m_instance;
};

/*! 
	@brief Result of a complete terminal-session close.

	Every value means the host process and workers are quiescent. `TimedOut` means
	the host exhausted graceful shutdown, forced cleanup, and joined before it
	returned; it never permits the caller to release a still-running session.
*/
enum class ETaskExecutionSessionCloseKind : std::uint8_t {
	Closed,
	TimedOut,
	HostFailure,
};

class TaskExecutionSessionCloseResult final {
public:
	[[nodiscard]] static TaskExecutionSessionCloseResult Closed() noexcept
	{
		return { ETaskExecutionSessionCloseKind::Closed, 0, {} };
	}
	[[nodiscard]] static TaskExecutionSessionCloseResult TimedOut(std::wstring diagnostic) noexcept
	{
		return { ETaskExecutionSessionCloseKind::TimedOut, 0, std::move(diagnostic) };
	}
	[[nodiscard]] static TaskExecutionSessionCloseResult HostFailure(std::uint32_t errorCode, std::wstring diagnostic) noexcept
	{
		return { ETaskExecutionSessionCloseKind::HostFailure, errorCode, std::move(diagnostic) };
	}

	[[nodiscard]] ETaskExecutionSessionCloseKind Kind() const noexcept { return m_kind; }
	[[nodiscard]] std::uint32_t ErrorCode() const noexcept { return m_errorCode; }
	[[nodiscard]] const std::wstring& Diagnostic() const noexcept { return m_diagnostic; }

private:
	TaskExecutionSessionCloseResult(ETaskExecutionSessionCloseKind kind, std::uint32_t code, std::wstring diagnostic) noexcept
		: m_kind(kind), m_errorCode(code), m_diagnostic(std::move(diagnostic)) {}

	ETaskExecutionSessionCloseKind m_kind;
	std::uint32_t m_errorCode;
	std::wstring m_diagnostic;
};

enum class ETaskExecutionRunState : std::uint8_t;

/*!
	@brief Per-run observation boundary injected by the composition root.

	A run observer is created after a Start reservation succeeds and is owned by
	the run record. `OnOutput` is called outside the service lock for every
	drained output chunk, in session arrival order; `OnTerminal` is called
	exactly once, outside the lock, when the run first reaches a terminal state,
	whichever of exit, cancel, close, host failure, or service Stop produced it.
	Implementations must not reenter `TaskExecutionService` mutation APIs from
	either callback.
*/
class ITaskRunObserver {
public:
	virtual ~ITaskRunObserver() = default;
	virtual void OnOutput(std::span<const std::uint8_t> bytes) noexcept = 0;
	virtual void OnTerminal(
		ETaskExecutionRunState terminalState, std::uint32_t exitCode,
		const std::wstring& diagnostic) noexcept = 0;
};

//! Returning nullptr is the supported way to decline observation for one run
//! (for example a task without problemMatchers).
using TaskRunObserverFactory = std::function<std::shared_ptr<ITaskRunObserver>(
	std::uint64_t runId, const TaskConfigurationDefinition& definition)>;

//! The execution service owns the returned session until it reaches a terminal state.
class ITaskExecutionSession {
public:
	virtual ~ITaskExecutionSession() = default;
	virtual TaskExecutionSessionStartResult Start(const TaskTerminalLaunchRequest& request) = 0;
	virtual void RequestCancel() noexcept = 0;
	//! Initiates closing without waiting, so service shutdown can fan out first. Idempotent, thread-safe, and non-throwing.
	virtual void BeginClose() noexcept = 0;
	//! Waits until the session is joined or the shared absolute deadline expires. Thread-safe with BeginClose.
	//! Every result, including TimedOut, guarantees that the host is quiescent.
	virtual TaskExecutionSessionCloseResult WaitForClose(std::chrono::steady_clock::time_point deadline) noexcept = 0;
};

/*! 
	@brief Host boundary for shell policy and terminal creation.

	The production factory may select a shell, create a `CTerminalSession`, and
	bridge its exit callback. Tests provide a fake factory without starting a
	process. Factory calls are never made under the service lock.
*/
class ITaskExecutionSessionFactory {
public:
	virtual ~ITaskExecutionSessionFactory() = default;
	virtual std::unique_ptr<ITaskExecutionSession> Create(const TaskExecutionSessionCallbacks& callbacks) = 0;
};

enum class ETaskExecutionRunState : std::uint8_t {
	Starting,
	Running,
	Cancelling,
	Closing,
	Exited,
	Cancelled,
	Failed,
	Closed,
};

[[nodiscard]] constexpr bool IsTerminalTaskRunState(const ETaskExecutionRunState state) noexcept
{
	return state == ETaskExecutionRunState::Exited || state == ETaskExecutionRunState::Cancelled
		|| state == ETaskExecutionRunState::Failed || state == ETaskExecutionRunState::Closed;
}

enum class ETaskExecutionOperationStatus : std::uint8_t {
	Started,
	Succeeded,
	Replayed,
	Rejected,
	Conflict,
	StaleRevision,
	Stopped,
	Deferred,
};

enum class ETaskExecutionOperationReason : std::uint8_t {
	None,
	InvalidOperationId,
	InvalidTask,
	UnsupportedTask,
	MaximumActiveRuns,
	FactoryUnavailable,
	SessionStartFailed,
	SessionClosePending,
	SessionCloseTimedOut,
	SessionCloseHostFailure,
	RunNotFound,
	RunAlreadyTerminal,
	RunClosing,
	OperationIdConflict,
	ExpectedRevisionMismatch,
	StopInProgress,
};

//! The service alone can associate a run, revision and terminal with an
//! operation. A replay preserves the original failure and terminal identity.
class TaskExecutionOperationResult final {
	friend class TaskExecutionService;

	TaskExecutionOperationResult(ETaskExecutionOperationStatus outcome, ETaskExecutionOperationReason cause,
		std::uint64_t current = 0, std::optional<std::uint64_t> run = std::nullopt, std::uint32_t code = 0,
		std::wstring message = {}, terminal::TerminalInstanceId instance = {}) noexcept
		: status(outcome), reason(cause), revision(current), runId(run), errorCode(code),
		diagnostic(std::move(message)), terminalInstanceId(instance) {}

	ETaskExecutionOperationStatus status{ ETaskExecutionOperationStatus::Rejected };
	ETaskExecutionOperationReason reason{ ETaskExecutionOperationReason::None };
	std::uint64_t revision{};
	std::optional<std::uint64_t> runId;
	std::uint32_t errorCode{};
	std::wstring diagnostic;
	terminal::TerminalInstanceId terminalInstanceId{};

public:
	//! Empty result for a request that never reached the service (e.g. disconnection).
	TaskExecutionOperationResult() = default;
	[[nodiscard]] ETaskExecutionOperationStatus Status() const noexcept { return status; }
	[[nodiscard]] ETaskExecutionOperationReason Reason() const noexcept { return reason; }
	[[nodiscard]] std::uint64_t Revision() const noexcept { return revision; }
	[[nodiscard]] std::optional<std::uint64_t> RunId() const noexcept { return runId; }
	[[nodiscard]] std::uint32_t ErrorCode() const noexcept { return errorCode; }
	[[nodiscard]] const std::wstring& Diagnostic() const noexcept { return diagnostic; }
	[[nodiscard]] terminal::TerminalInstanceId TerminalId() const noexcept { return terminalInstanceId; }

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == ETaskExecutionOperationStatus::Started || status == ETaskExecutionOperationStatus::Succeeded
			|| (status == ETaskExecutionOperationStatus::Replayed && reason == ETaskExecutionOperationReason::None);
	}
};

//! Own the selected definition across asynchronous revalidation. Replacing
//! the selection requires constructing a new request with its operation.
class TaskExecutionStartRequest final {
public:
	TaskExecutionStartRequest(TaskExecutionOperation operation, TaskConfigurationDefinition definition,
		terminal::TerminalSize size = {})
		: m_operation(std::move(operation)), m_definition(std::move(definition)), m_initialSize(size) {}

	[[nodiscard]] const TaskExecutionOperation& Operation() const noexcept { return m_operation; }
	[[nodiscard]] const TaskConfigurationDefinition& Definition() const noexcept { return m_definition; }
	[[nodiscard]] terminal::TerminalSize InitialSize() const noexcept { return m_initialSize; }

private:
	TaskExecutionOperation m_operation;
	TaskConfigurationDefinition m_definition;
	terminal::TerminalSize m_initialSize;
};

struct TaskExecutionRunMutationRequest final {
	const TaskExecutionOperation operation;
	const std::uint64_t runId{};
};

struct TaskExecutionRunSnapshot final {
	const std::uint64_t runId{};
	const std::wstring label;
	const ETaskExecutionKind executionKind{ ETaskExecutionKind::Shell };
	const ETaskExecutionRunState state{ ETaskExecutionRunState::Starting };
	const std::uint32_t exitCode{};
	const std::wstring diagnostic;
};

struct TaskExecutionServiceSnapshot final {
	const std::uint64_t revision{};
	const bool stopped{};
	//! Advisory notifications are bounded; snapshots remain authoritative when this is nonzero.
	const std::uint64_t droppedNotificationCount{};
	const std::vector<TaskExecutionRunSnapshot> runs;
};

enum class ETaskExecutionChangeKind : std::uint8_t {
	RunStarted,
	RunRunning,
	RunCancelling,
	RunClosing,
	RunExited,
	RunCancelled,
	RunFailed,
	RunClosed,
};

struct TaskExecutionServiceChange final {
	std::uint64_t revision{};
	std::uint64_t runId{};
	ETaskExecutionChangeKind kind{ ETaskExecutionChangeKind::RunStarted };
	ETaskExecutionRunState state{ ETaskExecutionRunState::Starting };
};

//! The handle may outlive the service. Disconnecting does not wait for delivery.
//! Already queued changes retain the listeners present at commit.
class ITaskExecutionSubscription {
public:
	virtual ~ITaskExecutionSubscription() = default;
};
using TaskExecutionSubscription = std::unique_ptr<ITaskExecutionSubscription>;
using TaskExecutionListener = std::function<void(const TaskExecutionServiceChange&)>;

struct TaskExecutionServiceLimits final {
	const std::size_t maximumActiveRuns{ 16 };
	const std::size_t maximumRetainedRuns{ 256 };
	const std::size_t maximumSubscriptions{ 128 };
	const std::size_t maximumRememberedOperations{ 512 };
	const std::size_t maximumPendingNotifications{ 512 };
	//! One bounded budget shared by every session during a Stop fan-out.
	const std::chrono::milliseconds sessionCloseTimeout{ std::chrono::seconds(2) };
	//! A zero count still admits one element. A negative timeout means immediate cleanup.
	[[nodiscard]] TaskExecutionServiceLimits Effective() const noexcept;

};

/*! 
	@brief Thread-safe, bounded owner of task execution sessions.

	`Start` reserves a run before calling a host factory, so an operation replay
	cannot create a second process even when factory startup is synchronous or
	reentrant. Notifications and session calls happen outside the model lock.
*/
class TaskExecutionService final {
public:
	//! A host without a problem collector still owns the full session lifetime.
	explicit TaskExecutionService(std::shared_ptr<ITaskExecutionSessionFactory> factory);
	TaskExecutionService(std::shared_ptr<ITaskExecutionSessionFactory> factory, TaskExecutionServiceLimits limits);
	//! Bind the observer once, before admitting any runs.
	TaskExecutionService(std::shared_ptr<ITaskExecutionSessionFactory> factory,
		TaskExecutionServiceLimits limits, TaskRunObserverFactory runObserverFactory);
	~TaskExecutionService();

	TaskExecutionService(const TaskExecutionService&) = delete;

	[[nodiscard]] TaskExecutionOperationResult Start(const TaskExecutionStartRequest& request);
	[[nodiscard]] TaskExecutionOperationResult Cancel(const TaskExecutionRunMutationRequest& request);
	[[nodiscard]] TaskExecutionOperationResult Close(const TaskExecutionRunMutationRequest& request);
	//! A terminal state: rejects later work and closes every still-owned session.
	[[nodiscard]] TaskExecutionOperationResult Stop();

	[[nodiscard]] TaskExecutionServiceSnapshot Snapshot() const;
	//! Keep the returned connection while listening. A null handle indicates refusal.
	[[nodiscard]] TaskExecutionSubscription Observe(TaskExecutionListener listener);

	[[nodiscard]] static bool IsValidOperationId(std::string_view value) noexcept;

private:
	struct Impl;
	void ProcessDeferredStop();
	//! A service owns the same model through Stop, even during reentrant delivery.
	const std::shared_ptr<Impl> m_impl;
};

} // namespace workbench::tasks
