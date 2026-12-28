/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace terminal {

enum class TerminalSessionState {
	Idle,
	Starting,
	Running,
	Closing,
	Exited,
	Failed,
};

//! Preserve zero dimensions for validation at external boundaries. UI and
//! runtime projections explicitly choose a minimum one-cell grid.
class TerminalSize final {
public:
	constexpr TerminalSize() noexcept = default;
	constexpr TerminalSize(std::uint16_t columns, std::uint16_t rows) noexcept : m_columns(columns), m_rows(rows) {}
	[[nodiscard]] constexpr std::uint16_t Columns() const noexcept { return m_columns; }
	[[nodiscard]] constexpr std::uint16_t Rows() const noexcept { return m_rows; }
	[[nodiscard]] constexpr bool Empty() const noexcept { return m_columns == 0 || m_rows == 0; }
	[[nodiscard]] constexpr TerminalSize WithMinimumCell() const noexcept
	{
		return { m_columns ? m_columns : std::uint16_t{ 1 }, m_rows ? m_rows : std::uint16_t{ 1 } };
	}

private:
	std::uint16_t m_columns{ 120 };
	std::uint16_t m_rows{ 30 };
};

//! One explicit environment mutation for a terminal child. A missing value
//! removes the variable. Names are compared case-insensitively on Windows.
class TerminalEnvironmentOverride final {
public:
	TerminalEnvironmentOverride(std::wstring name, std::optional<std::wstring> value)
		: m_name(std::move(name)), m_value(std::move(value)) {}
	[[nodiscard]] const std::wstring& Name() const noexcept { return m_name; }
	[[nodiscard]] const std::optional<std::wstring>& Value() const noexcept { return m_value; }

private:
	std::wstring m_name;
	std::optional<std::wstring> m_value;
};

//! A request can begin without an executable while a profile is being
//! resolved. The profile supplies one command and its ordered argument list.
//! The runtime decorates its own copy before passing a const view to Start.
class TerminalLaunchOptions final {
public:
	TerminalLaunchOptions() = default;
	TerminalLaunchOptions(std::wstring executable, std::vector<std::wstring> arguments,
		std::wstring workingDirectory, TerminalSize size)
		: m_executablePath(std::move(executable)), m_arguments(std::move(arguments)),
		  m_workingDirectory(std::move(workingDirectory)), m_initialSize(size) {}

	[[nodiscard]] const std::wstring& ExecutablePath() const noexcept { return m_executablePath; }
	[[nodiscard]] const std::vector<std::wstring>& Arguments() const noexcept { return m_arguments; }
	[[nodiscard]] const std::wstring& WorkingDirectory() const noexcept { return m_workingDirectory; }
	[[nodiscard]] TerminalSize InitialSize() const noexcept { return m_initialSize; }
	[[nodiscard]] const std::vector<TerminalEnvironmentOverride>& EnvironmentOverrides() const noexcept
	{
		return m_environmentOverrides;
	}
	[[nodiscard]] const std::vector<std::wstring>& PrependPathDirectories() const noexcept
	{
		return m_prependPathDirectories;
	}

	void SetCommand(std::wstring executable, std::vector<std::wstring> arguments) noexcept
	{
		m_executablePath = std::move(executable);
		m_arguments = std::move(arguments);
	}
	void InvalidateCommand() noexcept { m_executablePath.clear(); }
	void SetContext(std::wstring directory, TerminalSize size) noexcept
	{
		m_workingDirectory = std::move(directory);
		m_initialSize = size;
	}
	void PrepareContext(std::wstring_view defaultDirectory)
	{
		if (m_workingDirectory.empty() && !defaultDirectory.empty()) m_workingDirectory.assign(defaultDirectory);
		m_initialSize = m_initialSize.WithMinimumCell();
	}

	//! Applied only to this ConPTY child and its descendants. The Sakura host
	//! process environment is never mutated.
	void ReplaceEnvironment(std::vector<TerminalEnvironmentOverride> overrides) noexcept
	{
		m_environmentOverrides = std::move(overrides);
	}
	void AppendEnvironment(std::vector<TerminalEnvironmentOverride> overrides)
	{
		m_environmentOverrides.insert(m_environmentOverrides.end(),
			std::make_move_iterator(overrides.begin()), std::make_move_iterator(overrides.end()));
	}
	void OverrideEnvironment(TerminalEnvironmentOverride mutation)
	{
		m_environmentOverrides.push_back(std::move(mutation));
	}
	//! Absolute installation-owned directories prepended to the child PATH
	//! after overrides are applied. Empty, relative, and semicolon-containing
	//! entries are rejected before CreateProcess.
	void PrependChildPath(std::wstring directory) { m_prependPathDirectories.push_back(std::move(directory)); }

private:
	std::wstring m_executablePath;
	std::vector<std::wstring> m_arguments;
	std::wstring m_workingDirectory;
	TerminalSize m_initialSize;
	std::vector<TerminalEnvironmentOverride> m_environmentOverrides;
	std::vector<std::wstring> m_prependPathDirectories;
};

class TerminalStartResult final {
public:
	TerminalStartResult() noexcept = default;
	TerminalStartResult( bool started, std::uint32_t code, std::wstring diagnostic ) noexcept
		: succeeded(started), errorCode(code), m_diagnostic(std::move(diagnostic)) {}

	const bool succeeded = false;
	const std::uint32_t errorCode = 0;
	[[nodiscard]] const std::wstring& Diagnostic() const noexcept { return m_diagnostic; }
	[[nodiscard]] std::wstring TakeDiagnostic() && noexcept { return std::move(m_diagnostic); }

	static TerminalStartResult Success();
	static TerminalStartResult Failure( std::uint32_t errorCode, std::wstring diagnostic );
	//! A close request interrupted Start; no I/O workers were left running.
	static TerminalStartResult Aborted();

private:
	std::wstring m_diagnostic;
};

enum class TerminalBackendReadStatus {
	Data,
	Timeout,
	EndOfFile,
	Failed,
};

struct TerminalBackendReadResult {
	const TerminalBackendReadStatus status = TerminalBackendReadStatus::Timeout;
	const std::size_t bytesTransferred = 0;
	const std::uint32_t errorCode = 0;
};

enum class TerminalBackendWriteStatus {
	Completed,
	Closed,
	Failed,
};

struct TerminalBackendWriteResult {
	const TerminalBackendWriteStatus status = TerminalBackendWriteStatus::Completed;
	const std::size_t bytesTransferred = 0;
	const std::uint32_t errorCode = 0;
};

struct TerminalBackendOperationResult {
	const bool succeeded = false;
	const std::uint32_t errorCode = 0;
};

//! Immutable identity of the root process created by a terminal backend.
//! Creation time prevents PID reuse from authorizing a later process.
struct TerminalBackendProcessIdentity {
	constexpr TerminalBackendProcessIdentity( std::uint32_t pid, std::uint64_t created ) noexcept
		: processId(pid), creationTime(created) {}

	const std::uint32_t processId;
	const std::uint64_t creationTime;

	[[nodiscard]] bool IsValid() const noexcept
	{
		return processId != 0 && creationTime != 0;
	}
};

//! Result of observing the launched root process after all job-owned
//! descendants have exited.  `exitCode` is meaningful only for `Exited`.
enum class TerminalBackendExitStatus {
	Exited,
	TimedOut,
	Failed,
};

struct TerminalBackendExitResult {
	const TerminalBackendExitStatus status = TerminalBackendExitStatus::TimedOut;
	const std::uint32_t exitCode = 0;
	const std::uint32_t errorCode = 0;
};

enum class TerminalJobProcessEventKind : std::uint8_t {
	Started,
	Exited,
};

//! A process entering or leaving a terminal's job object (Issue #402).
//! Windows does not guarantee delivery of job notifications, so this is only a
//! hint that the job changed: consumers re-observe the job through
//! `ObserveJobProcesses` instead of keeping process truth from these events.
//! The process ID is never an identity or an authorization.
struct TerminalJobProcessEvent {
	TerminalJobProcessEventKind kind{ TerminalJobProcessEventKind::Started };
	std::uint32_t processId{};
	//! Final path component of the image (for example `claude.exe`) for
	//! `Started`; empty when the process had already exited or could not be
	//! opened, and always empty for `Exited`.
	std::wstring imageFileName{};
};

//! Runs on a backend worker. It must only copy, filter, and post/coalesce; it
//! must never close or destroy the backend that invoked it.
using TerminalJobProcessListener = std::function<void(const TerminalJobProcessEvent&)>;

//! One process currently inside a terminal's job object.
struct TerminalBackendJobProcess {
	std::uint32_t processId{};
	//! FILETIME as an unsigned 100 ns count; orders processes by creation.
	std::uint64_t creationTime{};
	std::wstring imageFileName{};
};

//! Bounded snapshot of a terminal's job membership. `truncated` reports that
//! the job held more processes than `kMaximumObservedJobProcesses`.
struct TerminalBackendJobProcesses {
	std::vector<TerminalBackendJobProcess> processes{};
	bool truncated{};
};

inline constexpr std::size_t kMaximumObservedJobProcesses = 64;

// This is the only boundary between the session state machine and ConPTY. It
// deliberately contains no HWND, HANDLE, HPCON, or vendored terminal type so
// the state machine can be tested without creating operating-system objects.
class ITerminalBackend {
public:
	virtual ~ITerminalBackend() = default;
	virtual TerminalStartResult Start( const TerminalLaunchOptions& options ) = 0;
	virtual TerminalBackendReadResult ReadOutput( std::span<std::uint8_t> destination, std::chrono::milliseconds timeout ) = 0;
	virtual TerminalBackendWriteResult WriteInput( std::span<const std::uint8_t> source ) = 0;
	virtual TerminalBackendOperationResult Resize( TerminalSize size ) = 0;
	virtual void RequestGracefulClose() noexcept = 0;
	virtual TerminalBackendExitResult WaitForExit( std::chrono::milliseconds timeout ) noexcept = 0;
	virtual void ForceTerminate() noexcept = 0;
	virtual void Close() noexcept = 0;
	//! Security observation seam used by the local Harness Bridge. Backends that
	//! cannot prove process identity or job membership fail closed.
	[[nodiscard]] virtual std::optional<TerminalBackendProcessIdentity> GetProcessIdentity() const noexcept
	{
		return std::nullopt;
	}
	[[nodiscard]] virtual bool OwnsProcess(
		std::uint32_t processId, std::uint64_t creationTime ) const noexcept
	{
		(void)processId;
		(void)creationTime;
		return false;
	}
	//! Installs the job-membership hint listener. Call before Start; a backend
	//! without a job, or one given an empty listener, never creates the
	//! notification worker. Close stops the worker before returning.
	virtual void SetJobProcessListener( TerminalJobProcessListener listener ) noexcept
	{
		(void)listener;
	}
	//! Bounded observation of the processes currently in the terminal's job.
	//! nullopt means the backend has no job or the query failed.
	[[nodiscard]] virtual std::optional<TerminalBackendJobProcesses> ObserveJobProcesses() const noexcept
	{
		return std::nullopt;
	}
};

// Creates the Windows 11 ConPTY implementation. Its Win32 types stay private
// to ConPtyTerminalBackend.cpp.
std::unique_ptr<ITerminalBackend> CreateConPtyTerminalBackend();

enum class TerminalQueueInputResult {
	Accepted,
	NotRunning,
	QueueFull,
};

//! Distinguishes ordinary user/application input from replies generated by the
//! terminal protocol parser. This is diagnostic metadata only; both sources
//! share the same bounded writer queue and ordering contract.
enum class TerminalInputSource : std::uint8_t {
	Interactive,
	Protocol,
};

//! Opt-in, metadata-only PTY trace. Set SAKURA_TERMINAL_TRACE_DIR to enable the
//! production default. Trace files contain byte counts and SHA-256 digests, but
//! never terminal contents, command lines, or working-directory text.
class TerminalDiagnosticOptions final {
public:
	static constexpr std::size_t kDefaultMaximumFileBytes = 8u * 1024u * 1024u;
	static constexpr std::size_t kDefaultMaximumQueuedEvents = 4096u;

	TerminalDiagnosticOptions() = default;
	explicit TerminalDiagnosticOptions(std::wstring directory)
		: TerminalDiagnosticOptions(std::move(directory), kDefaultMaximumFileBytes, kDefaultMaximumQueuedEvents) {}
	TerminalDiagnosticOptions(std::wstring directory, std::size_t fileBytes, std::size_t queuedEvents)
		: m_directory(std::move(directory)), m_maximumFileBytes(fileBytes), m_maximumQueuedEvents(queuedEvents) {}

	[[nodiscard]] static TerminalDiagnosticOptions FromEnvironment() noexcept;
	[[nodiscard]] bool Enabled() const noexcept { return !m_directory.empty(); }
	[[nodiscard]] const std::wstring& Directory() const noexcept { return m_directory; }
	[[nodiscard]] std::size_t MaximumFileBytes() const noexcept { return m_maximumFileBytes; }
	[[nodiscard]] std::size_t MaximumQueuedEvents() const noexcept { return m_maximumQueuedEvents; }

private:
	std::wstring m_directory;
	std::size_t m_maximumFileBytes{ kDefaultMaximumFileBytes };
	std::size_t m_maximumQueuedEvents{ kDefaultMaximumQueuedEvents };
};

//! UI/model-side summary paired with the corresponding bounded PTY drain.
//! Scalar fields deliberately prevent terminal content from entering a trace.
struct TerminalModelDiagnosticSnapshot {
	std::size_t bytesDrained{};
	std::size_t scrollbackAppended{};
	std::size_t scrollbackEvicted{};
	std::size_t scrollbackRows{};
	std::size_t scrollbackLimit{};
	std::size_t dirtyRows{};
	std::size_t columns{};
	std::size_t rows{};
	bool scrollbackCleared{};
	bool protocolInputPending{};
	bool protocolInputRejected{};
	bool synchronizedOutputCommitted{};
	bool alternateScreen{};
};

struct TerminalViewportDiagnosticSnapshot {
	std::size_t scrollOffset{};
	std::size_t topRow{};
	std::size_t totalRows{};
	std::size_t visibleRows{};
};

//! Result of waiting for an initiated terminal close.
//!
//! `Closed` and `DeadlineExceeded` both guarantee that the backend and every
//! session worker have quiesced.  `InProgress` is returned only to prevent a
//! callback running on a session/close worker from waiting for itself; it keeps
//! ownership with the session and an external owner must call WaitForClose. If
//! a close-worker launch fails, the pre-admitted fixed retirement service runs
//! the same close body on a reaper thread; no live worker is detached or left
//! for a UI destructor to join.
enum class TerminalSessionCloseWaitStatus {
	Closed,
	DeadlineExceeded,
	InProgress,
};

struct TerminalSessionCloseResult {
	const TerminalSessionCloseWaitStatus status = TerminalSessionCloseWaitStatus::Closed;

	[[nodiscard]] constexpr bool IsQuiescent() const noexcept
	{
		return status == TerminalSessionCloseWaitStatus::Closed
			|| status == TerminalSessionCloseWaitStatus::DeadlineExceeded;
	}
};

//! The durable outcome for a successfully started terminal.  It is delivered
//! exactly once after the backend and both I/O workers have quiesced.
enum class TerminalSessionCompletionKind {
	Exited,
	Closed,
	Failed,
};

struct TerminalSessionCompletionResult {
	const TerminalSessionCompletionKind kind = TerminalSessionCompletionKind::Closed;
	//! Observed root-process exit code when `kind` is Exited or Closed and the
	//! backend could observe one before its handles were released.
	const std::uint32_t exitCode = 0;
	//! Nonzero only for Failed.
	const std::uint32_t errorCode = 0;
};

struct TerminalSessionCallbacks {
	// Callbacks run on a session worker. A window implementation should only
	// post/coalesce a UI message here and perform model work on the UI thread.
	std::function<void()> outputAvailable;
	std::function<void(TerminalSessionState, std::uint32_t)> stateChanged;
	//! Called by the lifecycle worker only after `closeFinished` is published and
	//! the backend plus reader/writer workers have quiesced.  It is never emitted
	//! when Start fails before a backend has started.  Callback-origin Close or
	//! destruction is safe; an external owner remains responsible for any
	//! self-wait that returned InProgress.
	std::function<void(TerminalSessionCompletionResult)> completed;
	//! Job-membership hints (#402). Optional: when empty the backend creates no
	//! notification worker. Runs on a backend worker, like the callbacks above.
	TerminalJobProcessListener jobProcess{};
	//! Optional task diagnostics tap. Synchronous on the reader, before the
	//! output wake and before completion. The byte span is borrowed.
	std::function<void(std::span<const std::uint8_t>)> outputRead;
};

class CTerminalSession final {
public:
	static constexpr std::size_t kOutputHighWaterBytes = 4u * 1024u * 1024u;
	static constexpr std::size_t kOutputLowWaterBytes = 2u * 1024u * 1024u;
	static constexpr std::size_t kInputLimitBytes = 1u * 1024u * 1024u;
	static constexpr std::size_t kMaximumDrainBytes = 64u * 1024u;
	static constexpr auto kMaximumDrainTime = std::chrono::milliseconds(4);
	static constexpr auto kGracefulCloseTimeout = std::chrono::milliseconds(1500);
	static constexpr auto kForcedCloseTimeout = std::chrono::milliseconds(250);

	explicit CTerminalSession( std::unique_ptr<ITerminalBackend> backend );
	CTerminalSession( std::unique_ptr<ITerminalBackend> backend, TerminalSessionCallbacks callbacks );
	//! Passing explicit options bypasses the process trace environment.
	CTerminalSession( std::unique_ptr<ITerminalBackend> backend, TerminalSessionCallbacks callbacks,
		TerminalDiagnosticOptions diagnostics );
	//! Requests close without waiting.  This is safe for UI-owned destruction;
	//! the pre-admitted lifecycle worker and fixed retirement reaper own joins.
	~CTerminalSession();

	CTerminalSession( const CTerminalSession& ) = delete;
	CTerminalSession& operator=( const CTerminalSession& ) = delete;

	TerminalStartResult Start( const TerminalLaunchOptions& options );
	//! Starts shutdown on a dedicated lifecycle worker. Idempotent, thread-safe,
	//! non-throwing, and never waits for backend or I/O-worker completion.
	void BeginClose() noexcept;
	//! Waits for shutdown after BeginClose using one absolute deadline. A returned
	//! terminal result always represents quiesced backend/worker ownership: if the
	//! deadline expires, shutdown still joins before returning DeadlineExceeded.
	//! InProgress is solely the self-wait guard for callback/worker callers.
	[[nodiscard]] TerminalSessionCloseResult WaitForClose( std::chrono::steady_clock::time_point deadline ) noexcept;
	//! Explicit external close. Begins close and waits until quiescent. A session
	//! worker callback only initiates close to avoid self-wait; destruction uses
	//! the nonblocking destructor path above.
	void Close() noexcept;

	TerminalQueueInputResult QueueInput(
		std::span<const std::uint8_t> bytes,
		TerminalInputSource source );
	bool RequestResize( TerminalSize size );
	enum class DrainMode { Frame, DetachedTask };
	//! A detached task has no window to receive follow-up wakes. Transfer its
	//! bounded queue in one pass when the UI releases the parser.
	std::vector<std::uint8_t> DrainOutput( DrainMode mode = DrainMode::Frame );
	//! Records the model result of one DrainOutput publication. No-op unless the
	//! opt-in diagnostic trace is active.
	void RecordModelDiagnostic( const TerminalModelDiagnosticSnapshot& snapshot ) noexcept;
	void RecordViewportDiagnostic( const TerminalViewportDiagnosticSnapshot& snapshot ) noexcept;
	//! Empty when tracing is disabled or its output file could not be created.
	[[nodiscard]] std::wstring GetDiagnosticTracePath() const;

	TerminalSessionState GetState() const noexcept;
	std::uint32_t GetLastError() const noexcept;
	std::size_t GetQueuedOutputBytes() const noexcept;
	std::size_t GetQueuedInputBytes() const noexcept;
	bool IsOutputNotificationPending() const noexcept;
	[[nodiscard]] std::optional<TerminalBackendProcessIdentity> GetProcessIdentity() const noexcept;
	[[nodiscard]] bool OwnsProcess(
		std::uint32_t processId, std::uint64_t creationTime ) const noexcept;
	[[nodiscard]] std::optional<TerminalBackendJobProcesses> ObserveJobProcesses() const noexcept;

private:
	struct Impl;
	std::shared_ptr<Impl> m_impl;
};

} // namespace terminal
