/*! @file
 * @brief Bounded, cancellable, read-only Git worktree discovery source.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "workbench/worktree/GitWorktreePorcelainParser.h"
#include "platform/foundation/NativeWorkerThread.h"

#include <Windows.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <condition_variable>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace workbench::worktree {

inline constexpr std::uint32_t kGitWorktreeMaximumCommandTimeoutMilliseconds = 60000;
inline constexpr std::size_t kGitWorktreeMaximumRepositoryPathCharacters = 32766;
inline constexpr std::size_t kGitWorktreeMaximumOutputBytes = 16u * 1024u * 1024u;
inline constexpr std::size_t kGitWorktreeMaximumDiagnosticBytes = 256u * 1024u;
inline constexpr std::size_t kGitWorktreeMaximumParserRecordBytes = 1024u * 1024u;
inline constexpr std::size_t kGitWorktreeMaximumParserFieldBytes = 256u * 1024u;
inline constexpr std::size_t kGitWorktreeMaximumParserFieldsPerRecord = 64;
inline constexpr std::size_t kGitWorktreeMaximumParserRecords = 4096;
inline constexpr std::uint32_t kGitWorktreeMaximumRetryAttempts = 8;
inline constexpr std::chrono::milliseconds kGitWorktreeMaximumRetryDelay{ 60000 };

//! This request deliberately contains no argv surface. Implementations may only
//! perform the fixed `worktree list --porcelain -z` passive read.
struct GitWorktreeListRequest final {
	const std::wstring repositoryPath;
	const std::uint32_t timeoutMilliseconds = 15000;
	const std::size_t maximumOutputBytes = 4u * 1024u * 1024u;
};

enum class EGitWorktreeCommandStatus : std::uint8_t {
	Succeeded,
	InvalidRequest,
	GitUnavailable,
	LaunchFailed,
	Failed,
	TimedOut,
	Cancelled,
	OutputLimitExceeded,
};

class GitWorktreeCommandResult final {
public:
	GitWorktreeCommandResult() = default;
	GitWorktreeCommandResult(EGitWorktreeCommandStatus status, int exitCode = -1,
		std::vector<std::uint8_t> output = {}, std::string error = {}) noexcept
		: m_status(status), m_exitCode(exitCode), m_output(std::move(output)), m_error(std::move(error)) {}

	[[nodiscard]] EGitWorktreeCommandStatus Status() const noexcept { return m_status; }
	[[nodiscard]] int ExitCode() const noexcept { return m_exitCode; }
	[[nodiscard]] std::span<const std::uint8_t> Output() const noexcept { return m_output; }
	[[nodiscard]] std::string TakeError() && noexcept { return std::move(m_error); }

private:
	EGitWorktreeCommandStatus m_status{ EGitWorktreeCommandStatus::InvalidRequest };
	int m_exitCode{ -1 };
	std::vector<std::uint8_t> m_output;
	std::string m_error;
};

[[nodiscard]] bool IsValidGitWorktreeListRequest(
	const GitWorktreeListRequest& request) noexcept;

class IGitWorktreeListRunner {
public:
	virtual ~IGitWorktreeListRunner() = default;
	[[nodiscard]] virtual GitWorktreeCommandResult RunListPorcelainZ(
		const GitWorktreeListRequest& request, HANDLE cancellation) = 0;
};

//! Production adapter over the existing hardened Git process authority.
class GitWorktreeListRunner final : public IGitWorktreeListRunner {
public:
	[[nodiscard]] GitWorktreeCommandResult RunListPorcelainZ(
		const GitWorktreeListRequest& request, HANDLE cancellation) override;
};

enum class EGitWorktreeDiscoveryStagingPoint : std::uint8_t {
	RepositoryState,
	//! Compatibility name for the completion-promise allocation boundary.
	CompletionState,
	CompletionFuture,
	//! More precise spelling for callers that inject the promise allocation.
	CompletionPromise = CompletionState,
};

//! Narrow owner for the fallible OS/thread primitives used during admission and reaping.
class IGitWorktreeDiscoveryRuntime {
public:
	// The callback address stays fixed across admission and reaping. Release
	// the native join token before reclaiming its callback, even on unwind.
	class Worker final {
	public:
		explicit Worker(std::function<void()> body);
		Worker(const Worker&) = delete;
		Worker& operator=(const Worker&) = delete;
		void Join() noexcept;

	private:
		void Run();
		const std::function<void()> m_body;
		platform::foundation::CNativeWorkerThread m_thread;
	};

	virtual ~IGitWorktreeDiscoveryRuntime() = default;
	[[nodiscard]] virtual bool FailStagingAt(EGitWorktreeDiscoveryStagingPoint point) noexcept = 0;
	[[nodiscard]] virtual HANDLE CreateManualResetEvent() noexcept = 0;
	//! An empty owner or exception rejects admission without consuming an ID.
	[[nodiscard]] virtual std::unique_ptr<Worker> StartWorker(std::function<void()> worker) = 0;
	virtual void JoinWorker(Worker& worker) noexcept = 0;
};

class IGitWorktreeRetryJitterSource {
public:
	virtual ~IGitWorktreeRetryJitterSource() = default;
	//! Return an inclusive value in [0, maximumInclusive].
	[[nodiscard]] virtual std::uint32_t Next(std::uint32_t maximumInclusive) noexcept = 0;
};

class SystemGitWorktreeRetryJitterSource final : public IGitWorktreeRetryJitterSource {
public:
	SystemGitWorktreeRetryJitterSource() noexcept;
	[[nodiscard]] std::uint32_t Next(std::uint32_t maximumInclusive) noexcept override;

private:
	std::atomic<std::uint64_t> m_state;
};

struct GitWorktreeRetryPolicy final {
	const std::uint32_t maximumAttempts = 3;
	const std::chrono::milliseconds initialDelay{ 100 };
	const std::chrono::milliseconds maximumDelay{ 5000 };
	const std::chrono::milliseconds maximumJitter{ 250 };
};

struct GitWorktreeDiscoveryLimits final {
	const std::uint32_t commandTimeoutMilliseconds = 15000;
	const std::size_t maximumOutputBytes = 4u * 1024u * 1024u;
	const std::size_t maximumDiagnosticBytes = 64u * 1024u;
	const GitWorktreeParserLimits parser;
	const GitWorktreeRetryPolicy retry;
};

enum class EGitWorktreeDiscoveryOutcome : std::uint8_t {
	Succeeded,
	InvalidRequest,
	OperationIdExhausted,
	GitUnavailable,
	LaunchFailed,
	CommandFailed,
	TimedOut,
	Cancelled,
	Stopped,
	OutputLimitExceeded,
	ParseFailed,
	BusyDifferentRequest,
	InternalFailure,
};

//! The completion owner may still observe cancellation between Execute and
//! promise publication. Only that owner can discard the payload, and it keeps
//! the operation id, attempts and retry history even on allocation failure.
class GitWorktreeDiscoveryResult final {
public:
	[[nodiscard]] bool Succeeded() const noexcept { return m_outcome == EGitWorktreeDiscoveryOutcome::Succeeded; }
	[[nodiscard]] EGitWorktreeDiscoveryOutcome Outcome() const noexcept { return m_outcome; }
	[[nodiscard]] const std::vector<GitWorktreeRecord>& Records() const noexcept { return m_records; }
	[[nodiscard]] std::optional<EGitWorktreeParseStatus> ParseStatus() const noexcept { return m_parseStatus; }
	[[nodiscard]] std::uint64_t OperationId() const noexcept { return m_operationId; }
	[[nodiscard]] std::uint32_t Attempts() const noexcept { return m_attempts; }
	[[nodiscard]] int ExitCode() const noexcept { return m_exitCode; }
	[[nodiscard]] const std::string& Diagnostic() const noexcept { return m_diagnostic; }
	[[nodiscard]] const std::vector<std::chrono::milliseconds>& RetryDelays() const noexcept { return m_retryDelays; }

private:
	friend class GitWorktreeDiscoverySource;

	GitWorktreeDiscoveryResult(EGitWorktreeDiscoveryOutcome outcome, std::uint64_t operationId,
		std::uint32_t attempts, std::vector<std::chrono::milliseconds> delays) noexcept
		: m_outcome(outcome), m_operationId(operationId), m_attempts(attempts), m_retryDelays(std::move(delays)) {}
	void Cancel(bool stopped) noexcept;

	EGitWorktreeDiscoveryOutcome m_outcome;
	std::vector<GitWorktreeRecord> m_records;
	std::optional<EGitWorktreeParseStatus> m_parseStatus;
	std::uint64_t m_operationId;
	std::uint32_t m_attempts;
	int m_exitCode{ -1 };
	std::string m_diagnostic;
	std::vector<std::chrono::milliseconds> m_retryDelays;
};

enum class EGitWorktreeRefreshAdmission : std::uint8_t {
	Started,
	JoinedInFlight,
	RejectedStopped,
	RejectedInvalidRequest,
	RejectedOperationIdExhausted,
	RejectedDifferentRequest,
	//! OS event or worker construction failed before the operation could start.
	//! These primitives are owned here; the injectable runner seam begins after startup.
	RejectedInternalFailure,
};

class GitWorktreeRefresh final {
public:
	GitWorktreeRefresh() = default;
	GitWorktreeRefresh(EGitWorktreeRefreshAdmission admission, std::uint64_t id,
		std::shared_future<GitWorktreeDiscoveryResult> completion) noexcept
		: m_admission(admission), m_operationId(id), m_completion(std::move(completion)) {}

	[[nodiscard]] EGitWorktreeRefreshAdmission Admission() const noexcept { return m_admission; }
	[[nodiscard]] std::uint64_t OperationId() const noexcept { return m_operationId; }
	[[nodiscard]] const std::shared_future<GitWorktreeDiscoveryResult>& Completion() const noexcept { return m_completion; }
	[[nodiscard]] bool Accepted() const noexcept
	{
		return (m_admission == EGitWorktreeRefreshAdmission::Started
			|| m_admission == EGitWorktreeRefreshAdmission::JoinedInFlight) && m_completion.valid();
	}

private:
	EGitWorktreeRefreshAdmission m_admission{ EGitWorktreeRefreshAdmission::RejectedInvalidRequest };
	std::uint64_t m_operationId{};
	std::shared_future<GitWorktreeDiscoveryResult> m_completion;
};

enum class EGitWorktreeCancelStatus : std::uint8_t {
	CancellationRequested,
	NoInFlight,
	Stopped,
};

enum class EGitWorktreeStopStatus : std::uint8_t {
	Stopped,
	AlreadyStopped,
	//! Cancellation was requested from the owned worker; an external caller must join.
	StopRequestedFromWorker,
};

[[nodiscard]] bool IsValidGitWorktreeDiscoveryLimits(
	const GitWorktreeDiscoveryLimits& limits) noexcept;

[[nodiscard]] std::chrono::milliseconds ComputeGitWorktreeRetryDelay(
	std::uint32_t failedAttempt,
	const GitWorktreeRetryPolicy& policy,
	IGitWorktreeRetryJitterSource& jitter) noexcept;

//! One source owns at most one Git process and one retry sequence at a time.
//! Concurrent equivalent-repository Refresh calls share the exact same future;
//! other repositories fail busy. External Stop calls all wait for terminal join.
class GitWorktreeDiscoverySource final {
public:
	//! The standard runtime creates the cancellation event and owns worker joins.
	GitWorktreeDiscoverySource(std::shared_ptr<IGitWorktreeListRunner> runner,
		std::shared_ptr<IGitWorktreeRetryJitterSource> jitter,
		const GitWorktreeDiscoveryLimits& limits = {});
	//! An injected runtime must own both creation and joining for the entire source lifetime.
	GitWorktreeDiscoverySource(std::shared_ptr<IGitWorktreeListRunner> runner,
		std::shared_ptr<IGitWorktreeRetryJitterSource> jitter, const GitWorktreeDiscoveryLimits& limits,
		std::shared_ptr<IGitWorktreeDiscoveryRuntime> runtime);
	~GitWorktreeDiscoverySource();

	GitWorktreeDiscoverySource(const GitWorktreeDiscoverySource&) = delete;
	GitWorktreeDiscoverySource& operator=(const GitWorktreeDiscoverySource&) = delete;

	[[nodiscard]] GitWorktreeRefresh Refresh(std::wstring_view repositoryPath);
	[[nodiscard]] EGitWorktreeCancelStatus CancelCurrent() noexcept;
	[[nodiscard]] EGitWorktreeStopStatus Stop() noexcept;
	[[nodiscard]] bool IsStopped() const noexcept;

private:
	[[nodiscard]] GitWorktreeDiscoveryResult Execute(std::uint64_t operationId,
		const std::wstring& repositoryPath, HANDLE cancellation) noexcept;
	[[nodiscard]] bool IsCancellationPending() noexcept;
	[[nodiscard]] GitWorktreeDiscoveryResult CancellationResultNoAlloc(std::uint64_t operationId,
		std::uint32_t attempts,
		std::vector<std::chrono::milliseconds> retryDelays) const noexcept;
	[[nodiscard]] static GitWorktreeDiscoveryResult Terminal(EGitWorktreeDiscoveryOutcome outcome,
		std::uint64_t operationId, std::string diagnostic = {});
	[[nodiscard]] static GitWorktreeDiscoveryResult InternalFailureNoAlloc(std::uint64_t operationId,
		std::uint32_t attempts = 0, std::vector<std::chrono::milliseconds> retryDelays = {}) noexcept;
	static std::shared_future<GitWorktreeDiscoveryResult> Ready(
		GitWorktreeDiscoveryResult result);

	std::shared_ptr<IGitWorktreeListRunner> m_runner;
	std::shared_ptr<IGitWorktreeRetryJitterSource> m_jitter;
	const std::shared_ptr<IGitWorktreeDiscoveryRuntime> m_runtime;
	const GitWorktreeDiscoveryLimits m_limits;
	//! A ready result allocated during source construction for no-allocation
	//! admission-failure paths.
	std::shared_future<GitWorktreeDiscoveryResult> m_internalFailureCompletion;
	std::mutex m_mutex;
	std::condition_variable m_stateCondition;
	std::unique_ptr<IGitWorktreeDiscoveryRuntime::Worker> m_worker;
	std::thread::id m_workerThreadId;
	HANDLE m_cancellation = nullptr;
	std::shared_future<GitWorktreeDiscoveryResult> m_inFlightCompletion;
	std::wstring m_inFlightRepositoryIdentity;
	std::uint64_t m_inFlightOperationId = 0;
	std::uint64_t m_nextOperationId = 1;
	std::size_t m_refreshCallsInProgress = 0;
	bool m_inFlight = false;
	bool m_cancelRequested = false;
	// IsStopped reports the request. External Stop still waits on the join fence.
	std::atomic<bool> m_stopRequested{false};
	bool m_reapInProgress = false;
	bool m_stopInProgress = false;
	bool m_stopCompleted = false;
};

} // namespace workbench::worktree
