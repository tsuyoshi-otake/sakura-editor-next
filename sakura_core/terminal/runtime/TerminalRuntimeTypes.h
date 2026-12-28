/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "terminal/contract/TerminalTargetTypes.h"
#include "terminal/model/TerminalModel.h"
#include "terminal/session/TerminalSession.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace terminal {

struct TerminalContentRevisionTag;
struct HarnessRequestIdTag;

using TerminalContentRevision = TerminalNumericId<TerminalContentRevisionTag>;
using HarnessRequestId = TerminalNumericId<HarnessRequestIdTag>;

struct BridgeId final {
	std::array<std::uint8_t, 16> value{};

	[[nodiscard]] bool IsValid() const noexcept
	{
		return std::ranges::any_of(value, [](auto byte) { return byte != 0; });
	}
	friend constexpr bool operator==(const BridgeId&, const BridgeId&) noexcept = default;
};

struct HarnessOperationId final {
	std::array<std::uint8_t, 16> value{};

	[[nodiscard]] bool IsValid() const noexcept
	{
		return std::ranges::any_of(value, [](auto byte) { return byte != 0; });
	}
	friend constexpr bool operator==(const HarnessOperationId&, const HarnessOperationId&) noexcept = default;
};

struct HarnessMessageId final {
	std::array<std::uint8_t, 16> value{};

	[[nodiscard]] bool IsValid() const noexcept
	{
		return std::ranges::any_of(value, [](auto byte) { return byte != 0; });
	}
	friend constexpr bool operator==(const HarnessMessageId&, const HarnessMessageId&) noexcept = default;
};

struct HarnessRunId final {
	std::array<std::uint8_t, 16> value{};

	[[nodiscard]] bool IsValid() const noexcept
	{
		return std::ranges::any_of(value, [](auto byte) { return byte != 0; });
	}
	friend constexpr bool operator==(const HarnessRunId&, const HarnessRunId&) noexcept = default;
};

enum class TerminalInstanceOrigin : std::uint8_t {
	Interactive,
	Task,
};

enum class TerminalChildEnvironmentPolicy : std::uint8_t {
	InteractiveWithHarnessShim,
	TaskWithoutHarnessShim,
};

enum class TerminalInstanceCloseReason : std::uint8_t {
	None,
	Explicit,
	Cancel,
	HostLost,
	Shutdown,
};

enum class TerminalInstanceState : std::uint8_t {
	Reserved,
	Starting,
	Running,
	Closing,
	Terminalized,
	Retired,
};

enum class TerminalInstanceOutcomeKind : std::uint8_t {
	StartFailed,
	StartCancelled,
	Exited,
	Cancelled,
	Closed,
	ForcedClosed,
	HostLost,
	Failed,
	ShutdownDeadlineExceeded,
};

//! Durable instance outcome. It is published only after the session's backend
//! and I/O workers have reached their quiescence boundary.
class TerminalInstanceOutcome final {
public:
	//! State transitions publish one outcome after all three workers have
	//! quiesced. An empty value is not a completion notification.
	TerminalInstanceOutcome() = default;
	[[nodiscard]] static TerminalInstanceOutcome AfterQuiescence(TerminalInstanceOutcomeKind kind,
		TerminalContentRevision revision, std::optional<std::uint32_t> exitCode, std::uint32_t error) noexcept
	{
		TerminalInstanceOutcome result;
		result.m_kind = kind;
		result.m_finalContentRevision = revision;
		result.m_processExitCode = exitCode;
		if (error != 0) result.m_platformErrorCode = error;
		return result;
	}

	[[nodiscard]] TerminalInstanceOutcomeKind Kind() const noexcept { return m_kind; }
	[[nodiscard]] std::optional<std::uint32_t> ProcessExitCode() const noexcept { return m_processExitCode; }
	[[nodiscard]] std::optional<std::uint32_t> PlatformErrorCode() const noexcept { return m_platformErrorCode; }
	//! Revision zero is valid when termination precedes the first output.
	//! Absence means the workers have not yet published a terminal outcome.
	[[nodiscard]] std::optional<TerminalContentRevision> FinalContentRevision() const noexcept
	{
		return m_finalContentRevision;
	}
	[[nodiscard]] bool IsQuiescent() const noexcept { return FinalContentRevision().has_value(); }

private:
	TerminalInstanceOutcomeKind m_kind{ TerminalInstanceOutcomeKind::Failed };
	std::optional<std::uint32_t> m_processExitCode;
	std::optional<std::uint32_t> m_platformErrorCode;
	std::optional<TerminalContentRevision> m_finalContentRevision;
};

class TerminalCreateRequest final {
public:
	using Output = std::function<void(std::span<const std::uint8_t>)>;

	[[nodiscard]] static TerminalCreateRequest Interactive(HarnessOperationId operation,
		TerminalSessionId session, std::optional<TerminalWindowId> window, TerminalPaneId pane,
		TerminalLaunchOptions launch)
	{
		TerminalCreateRequest request;
		request.m_operationId = operation;
		request.m_sessionId = session;
		request.m_windowId = window;
		request.m_paneId = pane;
		request.m_launch = std::move(launch);
		return request;
	}

	[[nodiscard]] static TerminalCreateRequest Task(HarnessOperationId operation,
		TerminalChildEnvironmentPolicy policy, TerminalLaunchOptions launch, std::string runId, Output output)
	{
		TerminalCreateRequest request;
		request.m_operationId = operation;
		request.m_origin = TerminalInstanceOrigin::Task;
		request.m_environmentPolicy = policy;
		request.m_launch = std::move(launch);
		request.m_taskRunId = std::move(runId);
		request.m_taskOutput = std::move(output);
		return request;
	}

	[[nodiscard]] HarnessOperationId OperationId() const noexcept { return m_operationId; }
	[[nodiscard]] TerminalInstanceId InstanceId() const noexcept { return m_instanceId; }
	[[nodiscard]] std::uint64_t InstanceGeneration() const noexcept { return m_instanceGeneration; }
	[[nodiscard]] TerminalInstanceOrigin Origin() const noexcept { return m_origin; }
	[[nodiscard]] TerminalChildEnvironmentPolicy EnvironmentPolicy() const noexcept { return m_environmentPolicy; }
	[[nodiscard]] TerminalSessionId SessionId() const noexcept { return m_sessionId; }
	[[nodiscard]] const std::optional<TerminalWindowId>& WindowId() const noexcept { return m_windowId; }
	[[nodiscard]] TerminalPaneId PaneId() const noexcept { return m_paneId; }
	[[nodiscard]] const TerminalLaunchOptions& Launch() const noexcept { return m_launch; }
	[[nodiscard]] const std::optional<std::string>& TaskRunId() const noexcept { return m_taskRunId; }

private:
	friend class CTerminalRuntimeService;
	friend class TerminalInstance;
	TerminalCreateRequest() = default;

	HarnessOperationId m_operationId{};
	//! Only the runtime stamps the reserved identity before launch decoration.
	TerminalInstanceId m_instanceId{};
	std::uint64_t m_instanceGeneration{};
	TerminalInstanceOrigin m_origin{ TerminalInstanceOrigin::Interactive };
	TerminalChildEnvironmentPolicy m_environmentPolicy{ TerminalChildEnvironmentPolicy::InteractiveWithHarnessShim };
	TerminalSessionId m_sessionId{};
	std::optional<TerminalWindowId> m_windowId;
	TerminalPaneId m_paneId{};
	TerminalLaunchOptions m_launch;
	std::optional<std::string> m_taskRunId;
	//! Observes each task read once, before any tab is required to exist.
	Output m_taskOutput;
};

//! One observation spans the session state and the model revision. The
//! strings belong to this value so moving it out of a callback cannot allocate.
class TerminalInstanceSnapshot final {
public:
	struct Activity final {
		const TerminalInstanceOrigin origin{ TerminalInstanceOrigin::Interactive };
		const TerminalChildEnvironmentPolicy environmentPolicy{ TerminalChildEnvironmentPolicy::InteractiveWithHarnessShim };
		const TerminalInstanceState state{ TerminalInstanceState::Reserved };
		const TerminalSessionState sessionState{ TerminalSessionState::Idle };
		const std::uint32_t errorCode{};
		const std::optional<TerminalInstanceOutcome> outcome{};
		//! Protocol replies never count as interactive input.
		const bool interactiveInputAccepted{};
	};

	struct Grid final {
		const TerminalContentRevision contentRevision{};
		const std::size_t columns{};
		const std::size_t rows{};
		const std::size_t scrollbackSize{};
		const std::size_t scrollbackLimit{};
		const bool alternateScreen{};
		//! Model-owned history ordinals and layout epoch. Retained scrollback
		//! row i is ordinal historyEvictedTotal + i + 1 in layoutGeneration's
		//! coordinate space, independent of who consumed the scrollback change.
		const std::uint64_t historyAppendedTotal{};
		const std::uint64_t historyEvictedTotal{};
		const std::uint64_t layoutGeneration{};
	};

	TerminalInstanceSnapshot() = default;
	TerminalInstanceSnapshot(TerminalTargetCoordinate coordinate, std::optional<std::string> taskRunId,
		std::wstring processName, std::wstring profileLabel, std::wstring sequenceTitle,
		std::wstring initialWorkingDirectory, Activity lifecycle, Grid model) noexcept
		: activity(lifecycle), grid(model), m_coordinate(std::move(coordinate)), m_taskRunId(std::move(taskRunId)),
		  m_processName(std::move(processName)), m_profileLabel(std::move(profileLabel)),
		  m_sequenceTitle(std::move(sequenceTitle)), m_initialWorkingDirectory(std::move(initialWorkingDirectory)) {}

	const Activity activity{};
	const Grid grid{};
	[[nodiscard]] const TerminalTargetCoordinate& Coordinate() const noexcept { return m_coordinate; }
	[[nodiscard]] const std::optional<std::string>& TaskRunId() const noexcept { return m_taskRunId; }
	[[nodiscard]] const std::wstring& ProcessName() const noexcept { return m_processName; }
	[[nodiscard]] const std::wstring& ProfileLabel() const noexcept { return m_profileLabel; }
	[[nodiscard]] const std::wstring& SequenceTitle() const noexcept { return m_sequenceTitle; }
	[[nodiscard]] const std::wstring& InitialWorkingDirectory() const noexcept { return m_initialWorkingDirectory; }

private:
	TerminalTargetCoordinate m_coordinate{};
	std::optional<std::string> m_taskRunId;
	std::wstring m_processName;
	std::wstring m_profileLabel;
	std::wstring m_sequenceTitle;
	std::wstring m_initialWorkingDirectory;
};

enum class TerminalInstanceStartStatus : std::uint8_t {
	Started,
	StartFailed,
	StartCancelled,
	AlreadyStarted,
	Unavailable,
};

struct TerminalInstanceStartResult final {
	const TerminalInstanceStartStatus status{ TerminalInstanceStartStatus::Unavailable };
	const std::uint32_t errorCode{};
	const std::wstring diagnostic{};

	[[nodiscard]] bool Succeeded() const noexcept { return status == TerminalInstanceStartStatus::Started; }
	[[nodiscard]] bool Cancelled() const noexcept { return status == TerminalInstanceStartStatus::StartCancelled; }
};

enum class TerminalInstanceCloseWaitStatus : std::uint8_t {
	Closed,
	DeadlineExceeded,
	InProgress,
	Unavailable,
};

struct TerminalInstanceCloseWaitResult final {
	const TerminalInstanceCloseWaitStatus status{ TerminalInstanceCloseWaitStatus::Unavailable };
	const std::optional<TerminalInstanceOutcome> outcome{};

	[[nodiscard]] bool IsQuiescent() const noexcept
	{
		return status == TerminalInstanceCloseWaitStatus::Closed
			|| status == TerminalInstanceCloseWaitStatus::DeadlineExceeded;
	}
};

enum class TerminalInstanceEventKind : std::uint8_t {
	OutputAvailable,
	StateChanged,
	Completed,
	//! A process entered or left the instance's job (#402). A hint only; see
	//! TerminalJobProcessEvent.
	JobProcess,
	//! The session/window/pane topology changed (#403): a pane or window was
	//! created, selected or closed, possibly by the tmux facade rather than by
	//! a projection. Not an instance fact: `coordinate` carries only the
	//! runtime generation and the affected session. Projections reread
	//! CollectionSnapshot(); the event says nothing about which pane changed.
	TopologyChanged,
};

struct TerminalInstanceEvent final {
	const TerminalInstanceEventKind kind{ TerminalInstanceEventKind::StateChanged };
	const TerminalTargetCoordinate coordinate{};
	const TerminalInstanceState state{ TerminalInstanceState::Reserved };
	const TerminalSessionState sessionState{ TerminalSessionState::Idle };
	const std::uint32_t errorCode{};
	const std::optional<TerminalInstanceOutcome> outcome{};
	//! Present only for JobProcess.
	const std::optional<TerminalJobProcessEvent> jobProcess{};
};

using TerminalInstanceEventCallback = std::function<void(const TerminalInstanceEvent&)>;
using TerminalRuntimeEventCallback = TerminalInstanceEventCallback;

//! Session construction is injected so unit tests can supply a fake backend
//! through CTerminalSession without making runtime code depend on ConPTY.
using TerminalRuntimeSessionFactory = std::function<std::unique_ptr<CTerminalSession>(TerminalSessionCallbacks)>;

class TerminalInstanceDependencies final {
public:
	TerminalInstanceDependencies(TerminalRuntimeSessionFactory factory, TerminalTargetCoordinate coordinateBase)
		: m_createSession(std::move(factory)), m_coordinateBase(std::move(coordinateBase)) {}

private:
	friend class TerminalInstance;
	TerminalRuntimeSessionFactory m_createSession;
	//! Immutable process authority coordinates copied into every instance before
	//! its reserved instance/session/window/pane coordinates are applied.
	TerminalTargetCoordinate m_coordinateBase;
};

//! The capture-index view of one resize.  The model's scrollback change is
//! NOT consumed at resize time (the pane's sink and the next drain both
//! apply it); the index only needs the ordinals and layout epoch taken
//! under the model lock, replayed through the drain at the resize's own
//! revision so the index records it in content-revision order.
struct TerminalPendingResizeRecord final {
	TerminalContentRevision revision{};
	std::uint64_t historyAppendedTotal{};
	std::uint64_t historyEvictedTotal{};
	std::uint64_t layoutGeneration{};
	//! Set on the oldest retained record when the bounded pending list
	//! dropped earlier records: the index resyncs instead of guessing
	//! across layouts it never saw.
	bool droppedPriorRecords{};
};

class TerminalInstanceDrainResult final {
public:
	[[nodiscard]] bool Found() const noexcept { return m_found; }
	[[nodiscard]] bool SessionRunning() const noexcept { return m_sessionRunning; }
	[[nodiscard]] bool SequenceChanged() const noexcept { return m_sequenceChanged; }
	[[nodiscard]] bool SynchronizedOutputCommitted() const noexcept { return m_synchronizedOutputCommitted; }
	[[nodiscard]] bool ProtocolInputPending() const noexcept { return m_protocolInputPending; }
	[[nodiscard]] bool ProtocolInputRejected() const noexcept { return m_protocolInputRejected; }
	[[nodiscard]] std::size_t BytesDrained() const noexcept { return m_bytesDrained; }
	[[nodiscard]] const TerminalScrollbackChange& ScrollbackChange() const noexcept { return m_scrollbackChange; }
	[[nodiscard]] const std::vector<std::size_t>& DirtyRows() const noexcept { return m_dirtyRows; }
	[[nodiscard]] TerminalContentRevision ContentRevision() const noexcept { return m_contentRevision; }
	[[nodiscard]] const std::vector<TerminalPendingResizeRecord>& ResizeRecords() const noexcept { return m_resizeRecords; }
	[[nodiscard]] std::uint64_t HistoryAppendedTotal() const noexcept { return m_historyAppendedTotal; }
	[[nodiscard]] std::uint64_t HistoryEvictedTotal() const noexcept { return m_historyEvictedTotal; }
	[[nodiscard]] std::uint64_t LayoutGeneration() const noexcept { return m_layoutGeneration; }
	[[nodiscard]] const std::optional<std::wstring>& ClipboardWrite() const noexcept { return m_clipboardWrite; }

private:
	friend class TerminalInstance;
	bool m_found{};
	bool m_sessionRunning{};
	bool m_sequenceChanged{};
	bool m_synchronizedOutputCommitted{};
	bool m_protocolInputPending{};
	bool m_protocolInputRejected{};
	std::size_t m_bytesDrained{};
	TerminalScrollbackChange m_scrollbackChange{};
	std::vector<std::size_t> m_dirtyRows{};
	TerminalContentRevision m_contentRevision{};
	//! Resize-time scrollback changes waiting for this drain, in the order
	//! their revisions were allocated.
	std::vector<TerminalPendingResizeRecord> m_resizeRecords{};
	//! Model-owned lifetime history totals and layout epoch at drain time.
	std::uint64_t m_historyAppendedTotal{};
	std::uint64_t m_historyEvictedTotal{};
	std::uint64_t m_layoutGeneration{};
	//! Latest OSC 52 clipboard write decoded during this drain.
	std::optional<std::wstring> m_clipboardWrite{};
};

struct TerminalInstanceResizeResult final {
	bool succeeded{};
	std::uint32_t errorCode{};
};

enum class TerminalInputActionKind : std::uint8_t {
	LiteralText,
	NamedKey,
	PasteText,
};

enum class TerminalNamedKey : std::uint8_t {
	Enter,
	Escape,
	Tab,
	BSpace,
	Space,
	Up,
	Down,
	Left,
	Right,
	Home,
	End,
	PageUp,
	PageDown,
	Insert,
	Delete,
	F1,
	F2,
	F3,
	F4,
	F5,
	F6,
	F7,
	F8,
	F9,
	F10,
	F11,
	F12,
};

struct TerminalInputAction final {
	const TerminalInputActionKind kind{ TerminalInputActionKind::LiteralText };
	const std::u16string text{};
	const TerminalNamedKey key{ TerminalNamedKey::Enter };
};

struct TerminalInputBatch final {
	const HarnessOperationId operationId{};
	const TerminalTargetCoordinate target{};
	const std::vector<TerminalInputAction> actions{};
	const std::uint16_t repeatCount{ 1 };
	const std::chrono::steady_clock::time_point deadline{};
};

enum class TerminalInputResultCode : std::uint8_t {
	Accepted,
	InvalidInput,
	UnsupportedKey,
	TargetMissing,
	StaleGeneration,
	NotRunning,
	QueueFull,
	Denied,
	DeadlineExceeded,
	BrokerStopping,
	Ambiguous,
};

struct TerminalInputResult final {
	const TerminalInputResultCode code{ TerminalInputResultCode::NotRunning };
	const std::uint32_t errorCode{};
	const TerminalContentRevision contentRevision{};
};

struct TerminalCaptureCoordinates final {
	const TerminalRuntimeGeneration runtimeGeneration{};
	const TerminalInstanceId instanceId{};
	const std::uint64_t instanceGeneration{};
	const std::uint64_t screenEpoch{};
	const TerminalContentRevision revision{};
	const std::uint64_t scrollbackBaseOrdinal{};
};

struct TerminalRowRange final {
	std::int64_t first{};
	std::int64_t last{};

	friend constexpr bool operator==(const TerminalRowRange&, const TerminalRowRange&) noexcept = default;
};

struct TerminalCaptureCursor final {
	const std::uint8_t version{ 1 };
	const TerminalRuntimeGeneration runtimeGeneration{};
	const TerminalInstanceId instanceId{};
	const std::uint64_t instanceGeneration{};
	const std::uint64_t screenEpoch{};
	const TerminalContentRevision revision{};
	const std::uint64_t scrollbackBaseOrdinal{};

	friend constexpr bool operator==(const TerminalCaptureCursor&, const TerminalCaptureCursor&) noexcept = default;
};

class TerminalCapturedLine final {
public:
	TerminalCapturedLine(std::int64_t row, bool wrapped, std::u16string text)
		: m_firstRow(row), m_lastRow(row), m_wrapped(wrapped), m_text(std::move(text)) {}

	[[nodiscard]] std::int64_t FirstRow() const noexcept { return m_firstRow; }
	[[nodiscard]] std::int64_t LastRow() const noexcept { return m_lastRow; }
	[[nodiscard]] bool Wrapped() const noexcept { return m_wrapped; }
	[[nodiscard]] bool Joined() const noexcept { return FirstRow() != LastRow(); }
	[[nodiscard]] const std::u16string& Text() const noexcept { return m_text; }

private:
	friend class TerminalCaptureExtractionResult;
	std::int64_t m_firstRow;
	std::int64_t m_lastRow;
	bool m_wrapped;
	std::u16string m_text;
};

struct TerminalCaptureLimits final {
	std::size_t maximumPhysicalRows{ 4096 };
	std::size_t maximumCodeUnits{ 262144 };
	std::size_t maximumUtf8Bytes{ 512u * 1024u };
	std::chrono::milliseconds uiBudget{ 8 };
};

enum class TerminalCaptureResultCode : std::uint8_t {
	Succeeded,
	TargetMissing,
	StaleCursor,
	InvalidRequest,
	NotRunning,
	DeadlineExceeded,
	ResourceExhausted,
	Denied,
};

enum class TerminalCaptureTruncationReason : std::uint8_t {
	None,
	Rows,
	CodeUnits,
	Utf8Bytes,
	UiBudget,
	Deadline,
};

struct TerminalCaptureRequest final {
	const HarnessOperationId operationId{};
	const TerminalTargetCoordinate target{};
	const std::optional<std::int64_t> startLine{};
	const std::optional<std::int64_t> endLine{};
	const bool joinWrappedLines{};
	const std::optional<TerminalCaptureCursor> since{};
	const TerminalCaptureLimits limits{};
	const std::chrono::steady_clock::time_point deadline{};
};

struct TerminalCaptureResult final {
	const TerminalCaptureResultCode code{ TerminalCaptureResultCode::NotRunning };
	const TerminalCaptureCoordinates coordinates{};
	const std::vector<TerminalCapturedLine> lines{};
	const TerminalCaptureCursor earliestCursor{};
	const TerminalCaptureCursor nextCursor{};
	const bool alternateScreen{};
	const bool gap{};
	const bool resyncSnapshot{};
	const bool truncated{};
	const TerminalCaptureTruncationReason truncationReason{ TerminalCaptureTruncationReason::None };
};

//! Common operation status used by topology, snapshot, resize, and runtime
//! service APIs. The richer input/capture results retain their own contracts.
enum class TerminalRuntimeOperationCode : std::uint8_t {
	Succeeded,
	InvalidRequest,
	TargetMissing,
	TopologyChanged,
	NotRunning,
	Denied,
	DeadlineExceeded,
	Cancelled,
	ServerStopping,
	ResourceExhausted,
	OperationUnknown,
	AlreadyTerminal,
	Ambiguous,
	Unsupported,
	InternalError,
};

struct TerminalCreateResult final {
	const TerminalRuntimeOperationCode code{ TerminalRuntimeOperationCode::InternalError };
	const TerminalInstanceId instanceId{};
	const std::uint64_t instanceGeneration{};
	const std::optional<TerminalInstanceOutcome> outcome{};

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return code == TerminalRuntimeOperationCode::Succeeded && instanceId.IsValid();
	}
};

struct TerminalSnapshotRequest final {
	const TerminalTargetCoordinate target{};
};

struct TerminalSnapshotResult final {
	const TerminalRuntimeOperationCode code{};
	const std::optional<TerminalInstanceSnapshot> snapshot{};
};

struct TerminalResizeRequest final {
	const HarnessOperationId operationId{};
	const TerminalTargetCoordinate target{};
	const TerminalSize size{};
	const std::chrono::steady_clock::time_point deadline{};
};

struct TerminalResizeResult final {
	const TerminalRuntimeOperationCode code{};
};

struct TerminalTopologyResult final {
	const TerminalRuntimeOperationCode code{ TerminalRuntimeOperationCode::InternalError };
	const TerminalTopologyRevision revision{};
	const std::optional<TerminalSessionId> sessionId{};
	const std::optional<TerminalWindowId> windowId{};
	const std::optional<TerminalPaneId> paneId{};
	const std::optional<TerminalInstanceId> instanceId{};
};

struct TerminalSessionCreateRequest final {
	const HarnessOperationId operationId{};
	const TerminalSessionId sessionId{};
	const std::string name{};
	const bool detached{ true };
	//! Optional per-instance launch requested by a UI projection. The runtime
	//! still resolves and decorates a private copy before session creation.
	const std::optional<TerminalLaunchOptions> launch{};
};

struct TerminalWindowCreateRequest final {
	const HarnessOperationId operationId{};
	const TerminalSessionId sessionId{};
	const std::optional<TerminalWindowId> windowId{};
	const std::string name{};
	const bool detached{ true };
	const std::optional<TerminalLaunchOptions> launch{};
};

struct TerminalPaneSplitRequest final {
	const HarnessOperationId operationId{};
	const TerminalPaneId paneId{};
	const TerminalPaneOrientation orientation{ TerminalPaneOrientation::Horizontal };
	const bool detached{};
	const std::optional<TerminalLaunchOptions> launch{};
};

struct TerminalWindowSelectRequest final {
	const HarnessOperationId operationId{};
	const TerminalWindowId windowId{};
};

struct TerminalPaneSelectRequest final {
	const HarnessOperationId operationId{};
	const TerminalPaneId paneId{};
};

struct TerminalPaneCloseRequest final {
	const HarnessOperationId operationId{};
	const TerminalPaneId paneId{};
};

struct TerminalWindowCloseRequest final {
	const HarnessOperationId operationId{};
	const TerminalWindowId windowId{};
};

struct TerminalSessionCloseRequest final {
	const HarnessOperationId operationId{};
	const TerminalSessionId sessionId{};
};

class TerminalSubscription final {
public:
	//! Dispatch snapshots hold weak references. A callback already admitted on
	//! another thread can finish, but cannot keep this route open after Reset.
	class Listener final {
	public:
		explicit Listener(TerminalRuntimeEventCallback callback) noexcept
			: m_callback(std::move(callback)) {}

		void Deliver(const TerminalInstanceEvent& event) const
		{
			if (m_active.load()) m_callback(event);
		}
	private:
		friend class TerminalSubscription;
		std::atomic<bool> m_active{ true };
		const TerminalRuntimeEventCallback m_callback;
	};

	TerminalSubscription() noexcept = default;
	TerminalSubscription(const TerminalSubscription&) = delete;
	TerminalSubscription& operator=(const TerminalSubscription&) = delete;
	TerminalSubscription(TerminalSubscription&&) noexcept = default;
	TerminalSubscription& operator=(TerminalSubscription&& other) noexcept
	{
		if (this != &other) {
			Reset();
			m_listener = std::move(other.m_listener);
		}
		return *this;
	}
	~TerminalSubscription() { Reset(); }

	explicit operator bool() const noexcept { return static_cast<bool>(m_listener); }
	void Reset() noexcept
	{
		if (!m_listener) return;
		m_listener->m_active.store(false);
		m_listener.reset();
	}

private:
	friend class ITerminalRuntimeService;
	explicit TerminalSubscription(std::shared_ptr<Listener> listener) noexcept
		: m_listener(std::move(listener)) {}
	std::shared_ptr<Listener> m_listener;
};

enum class TerminalRuntimeCloseWaitStatus : std::uint8_t {
	Closed,
	DeadlineExceeded,
	InProgress,
	Unavailable,
};

struct TerminalRuntimeCloseResult final {
	TerminalRuntimeCloseWaitStatus status{ TerminalRuntimeCloseWaitStatus::Unavailable };

	[[nodiscard]] bool IsQuiescent() const noexcept
	{
		return status == TerminalRuntimeCloseWaitStatus::Closed
			|| status == TerminalRuntimeCloseWaitStatus::DeadlineExceeded;
	}
};

} // namespace terminal
