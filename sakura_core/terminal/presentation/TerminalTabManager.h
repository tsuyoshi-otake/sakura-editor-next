/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "terminal/model/TerminalModel.h"
#include "terminal/runtime/TerminalRuntimeService.h"

#include <chrono>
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

class CDefaultTerminalLaunchProfileService;

enum class TerminalTabEventKind : std::uint8_t {
	OutputAvailable,
	StateChanged,
	//! A process entered or left the tab's job (#402); `jobProcess` is set.
	JobProcess,
	//! The runtime's session/window/pane topology changed (#403), possibly by
	//! the tmux facade. `tabId` is 0; the owner calls ReconcileTopology().
	TopologyChanged,
};

struct TerminalTabEvent {
	TerminalTabEventKind kind{ TerminalTabEventKind::OutputAvailable };
	std::uint64_t tabId{};
	TerminalSessionState state{ TerminalSessionState::Idle };
	std::uint32_t errorCode{};
	std::optional<TerminalJobProcessEvent> jobProcess{};
};

class TerminalTabSnapshot final {
public:
	TerminalTabSnapshot() = default;
	//! Copy the presentation data from one observation, leaving the runtime's
	//! coordinate, environment, and capture metadata with their owner.
	TerminalTabSnapshot(std::uint64_t tabId, const TerminalInstanceSnapshot& observation,
		bool selected, std::wstring label, bool task)
		: id(tabId), processName(observation.ProcessName()), profileLabel(observation.ProfileLabel()),
		  sequenceTitle(observation.SequenceTitle()), initialWorkingDirectory(observation.InitialWorkingDirectory()),
		  state(observation.activity.sessionState), errorCode(observation.activity.errorCode), active(selected),
		  interactiveInputAccepted(observation.activity.interactiveInputAccepted), taskLabel(std::move(label)),
		  taskOutcome(task ? observation.activity.outcome : std::nullopt) {}

	[[nodiscard]] std::uint64_t Id() const noexcept { return id; }
	[[nodiscard]] const auto& ProcessName() const noexcept { return processName; }
	[[nodiscard]] const auto& ProfileLabel() const noexcept { return profileLabel; }
	[[nodiscard]] const auto& SequenceTitle() const noexcept { return sequenceTitle; }
	[[nodiscard]] const auto& InitialWorkingDirectory() const noexcept { return initialWorkingDirectory; }
	[[nodiscard]] TerminalSessionState State() const noexcept { return state; }
	[[nodiscard]] std::uint32_t ErrorCode() const noexcept { return errorCode; }
	[[nodiscard]] bool Active() const noexcept { return active; }
	[[nodiscard]] bool InteractiveInputAccepted() const noexcept { return interactiveInputAccepted; }
	[[nodiscard]] const auto& TaskLabel() const noexcept { return taskLabel; }
	[[nodiscard]] const auto& TaskOutcome() const noexcept { return taskOutcome; }

	[[nodiscard]] bool Failed() const noexcept
	{
		if( state == TerminalSessionState::Failed ) return true;
		return taskOutcome && (taskOutcome->Kind() == TerminalInstanceOutcomeKind::Failed
			|| taskOutcome->Kind() == TerminalInstanceOutcomeKind::HostLost
			|| (taskOutcome->Kind() == TerminalInstanceOutcomeKind::Exited
				&& taskOutcome->ProcessExitCode().value_or(0) != 0));
	}

private:
	std::uint64_t id{};
	//! ${process} source: the launch executable stem. Never overwritten by the
	//! process, so it stays a stable name the presentation layer can fall back to.
	std::wstring processName{};
	//! Stable executable/profile identity used as the presentation fallback. Kept
	//! separate from processName so the two can diverge once real terminal
	//! profiles exist; visible chrome may prefer a resolved OSC title.
	std::wstring profileLabel;
	//! ${sequence} source: the raw OSC 0/2 title. This is not a display title;
	//! TerminalTabPresentation decides whether any of it reaches the tab.
	std::wstring sequenceTitle;
	//! ${cwd} fallback while no shell-integration CWD detection exists.
	std::wstring initialWorkingDirectory;
	TerminalSessionState state{ TerminalSessionState::Idle };
	std::uint32_t errorCode{};
	bool active{};
	//! TerminalInstanceSnapshot::Activity::interactiveInputAccepted of the tab's instance.
	bool interactiveInputAccepted{};
	//! Empty for ordinary terminals. The launch label survives OSC changes.
	std::wstring taskLabel{};
	std::optional<TerminalInstanceOutcome> taskOutcome{};
};

//! #415: whether `tab` is still at its first prompt and may run a command
//! instead of a new terminal being opened for it: its session is Running, it
//! has accepted no interactive input since it started, and it started in
//! `workingDirectory` (same Windows path, case-insensitive, trailing
//! separators ignored). An empty directory never matches. Agent presence is
//! the caller's check; this snapshot does not carry it.
[[nodiscard]] bool IsTerminalAtFirstPrompt(
	const TerminalTabSnapshot& tab, std::wstring_view workingDirectory ) noexcept;

//! A detached record retains its tab identity even after the label moves
//! into a new task lease. The manager can then route pending notifications.
class TerminalTabProjectionRecord final {
public:
	TerminalTabProjectionRecord(std::uint64_t tab, TerminalInstanceId instance,
		TerminalSessionId session, TerminalWindowId window, TerminalPaneId pane,
		std::wstring label, bool close, bool reveal) noexcept
		: tabId(tab), instanceId(instance), sessionId(session), windowId(window), paneId(pane),
		  closeOnExit(close), revealOnFailure(reveal), taskLabel(std::move(label)) {}

	[[nodiscard]] std::uint64_t TabId() const noexcept { return tabId; }
	[[nodiscard]] TerminalInstanceId InstanceId() const noexcept { return instanceId; }
	[[nodiscard]] TerminalSessionId SessionId() const noexcept { return sessionId; }
	[[nodiscard]] TerminalWindowId WindowId() const noexcept { return windowId; }
	[[nodiscard]] TerminalPaneId PaneId() const noexcept { return paneId; }
	[[nodiscard]] bool CloseOnExit() const noexcept { return closeOnExit; }
	[[nodiscard]] bool RevealOnFailure() const noexcept { return revealOnFailure; }
	[[nodiscard]] const std::wstring& TaskLabel() const noexcept { return taskLabel; }

private:
	friend class TerminalTabManager;
	std::uint64_t tabId;
	TerminalInstanceId instanceId;
	TerminalSessionId sessionId;
	TerminalWindowId windowId;
	TerminalPaneId paneId;
	bool closeOnExit;
	bool revealOnFailure;
	std::wstring taskLabel;
};

class TerminalDetachedTabProjection final {
public:
	TerminalDetachedTabProjection() = default;
	TerminalDetachedTabProjection(std::vector<TerminalTabProjectionRecord> records,
		std::optional<std::uint64_t> active) noexcept
		: tabs(std::move(records)), activeTabId(active) {}

	[[nodiscard]] const auto& Tabs() const noexcept { return tabs; }

private:
	friend class TerminalTabManager;
	std::vector<TerminalTabProjectionRecord> tabs;
	std::optional<std::uint64_t> activeTabId;
};

enum class TerminalTabProjectionAttachCode : std::uint8_t {
	Succeeded,
	Closed,
	Busy,
	InvalidState,
	TargetMissing,
};

struct TerminalTabProjectionAttachResult final {
	TerminalTabProjectionAttachCode code{ TerminalTabProjectionAttachCode::Closed };
	std::size_t attachedTabCount{};
	std::uint32_t errorCode{};

	[[nodiscard]] constexpr bool Succeeded() const noexcept
	{
		return code == TerminalTabProjectionAttachCode::Succeeded;
	}
};

//! The manager owns tab membership and selection. The runtime drain owns
//! the sequence, repaint and clipboard updates from one model revision.
struct TerminalDrainResult final {
	const bool found{};
	const bool active{};
	const TerminalInstanceDrainResult output{};
};

//! A pane the runtime gained in a session this projection shows, adopted as a
//! new tab by ReconcileTopology() (#403).
struct TerminalTabAdoption final {
	std::uint64_t tabId{};
	//! Tab of the pane this one was split from: a tab in the same runtime
	//! window. Absent when the pane opened a new runtime window.
	std::optional<std::uint64_t> splitOf{};
	//! Axis of the runtime split; meaningful only with splitOf.
	TerminalPaneOrientation orientation{ TerminalPaneOrientation::Horizontal };
};

struct TerminalTabTopologyReconcileResult final {
	//! In runtime layout order, so a later adoption's splitOf may name an
	//! earlier adoption of the same call.
	std::vector<TerminalTabAdoption> adopted{};
	//! Tabs dropped because their pane left the runtime topology. Their
	//! instances were already closed by whoever removed the pane.
	std::vector<std::uint64_t> removed{};
	//! The tab of the runtime's current pane when that pane changed since the
	//! previous reconcile and is not already the active tab.
	std::optional<std::uint64_t> selected{};

	[[nodiscard]] bool Changed() const noexcept
	{
		return !adopted.empty() || !removed.empty() || selected.has_value();
	}
};

struct TerminalTabScrollbackChange final {
	const std::uint64_t tabId{};
	const TerminalScrollbackChange change;
};

enum class TerminalTabClearStatus : std::uint8_t {
	Cleared,
	DeadlineExceeded,
	InProgress,
	Unavailable,
};

struct TerminalTabClearResult {
	TerminalTabClearStatus status{ TerminalTabClearStatus::Cleared };
	std::size_t clearedTabCount{};

	[[nodiscard]] constexpr bool IsQuiescent() const noexcept
	{
		return status == TerminalTabClearStatus::Cleared
			|| status == TerminalTabClearStatus::DeadlineExceeded;
	}
};

using TerminalSessionFactory = std::function<std::unique_ptr<CTerminalSession>(TerminalSessionCallbacks callbacks)>;
using TerminalLaunchResolver = std::function<std::optional<TerminalLaunchOptions>(TerminalSize size, std::wstring_view workingDirectory)>;
using TerminalTabEventCallback = std::function<void(const TerminalTabEvent& event)>;

//! A shared runtime already owns its session factory and launch policy.
//! Only a manager that creates its own runtime consumes local callbacks.
class TerminalTabManagerDependencies final {
public:
	TerminalTabManagerDependencies() = default;
	TerminalTabManagerDependencies(std::shared_ptr<CTerminalRuntimeService> runtime,
		std::shared_ptr<CDefaultTerminalLaunchProfileService> profiles)
		: runtimeService(std::move(runtime)), launchProfiles(std::move(profiles)) {}
	TerminalTabManagerDependencies(TerminalSessionFactory factory, TerminalLaunchResolver resolver,
		TerminalRuntimeLaunchDecorator decorator)
		: createSession(std::move(factory)), resolveLaunch(std::move(resolver)), decorateLaunch(std::move(decorator)) {}

private:
	friend class CTerminalTool;
	friend class TerminalTabManager;
	TerminalSessionFactory createSession;
	TerminalLaunchResolver resolveLaunch;
	//! An existing runtime authority may be supplied by the workbench. When it
	//! is absent, the manager creates one and keeps it alive independently of
	//! the terminal projection.
	std::shared_ptr<CTerminalRuntimeService> runtimeService;
	//! Shared profile catalog owned by the editor process. UI profile commands
	//! and runtime launches must mutate/read this same policy object.
	std::shared_ptr<CDefaultTerminalLaunchProfileService> launchProfiles;
	TerminalRuntimeLaunchDecorator decorateLaunch;
};

//! UI-thread-owned terminal tab/session collection.
//!
//! Session callbacks route through shared internal state and only copy an event
//! to the supplied callback. This lets HWND owners marshal work safely while
//! fake backends can exercise the lifecycle without a window.
class TerminalTabManager final {
public:
	explicit TerminalTabManager( TerminalTabManagerDependencies dependencies, TerminalTabEventCallback eventCallback = {} );
	~TerminalTabManager();

	TerminalTabManager( const TerminalTabManager& ) = delete;
	TerminalTabManager& operator=( const TerminalTabManager& ) = delete;

	//! Replacing the active runtime must never recycle a still-addressable
	//! tab id from a different authority in the same panel.
	void ContinueTabIdsAfter( const TerminalTabManager& previous ) noexcept;

	[[nodiscard]] std::optional<std::uint64_t> Activate( TerminalSize size, std::wstring_view workingDirectory );
	[[nodiscard]] std::optional<std::uint64_t> AddTab( TerminalSize size, std::wstring_view workingDirectory );
	//! Binds one existing Task-origin instance, without creating a shell or a
	//! topology pane. Repeated binding of the same instance is idempotent.
	[[nodiscard]] std::optional<std::uint64_t> AttachTaskTab( TerminalInstanceId instanceId,
		const std::wstring_view label, bool reveal = true, bool closeOnExit = false, bool revealOnFailure = false );
	enum class TaskCompletionAction { None, Close, Reveal };
	//! Claim a presentation policy once on the UI thread, only after the
	//! runtime has published the actual terminal outcome.
	[[nodiscard]] TaskCompletionAction TakeTaskCompletionAction( const TerminalTabSnapshot& snapshot ) noexcept;
	[[nodiscard]] bool SelectTab( std::uint64_t tabId ) noexcept;
	[[nodiscard]] bool RestartTab( std::uint64_t tabId, TerminalSize size, std::wstring_view workingDirectory );
	[[nodiscard]] bool DeleteTab( std::uint64_t tabId ) noexcept;
	//! Removes every tab without closing the manager. Each live session receives
	//! BeginClose and is handed to the bounded retirement service; this method
	//! never waits for backend or worker quiescence. Tab IDs remain monotonic so
	//! late notifications cannot alias replacement tabs. The deadline is retained
	//! for source/API compatibility and is not a UI-thread wait budget.
	[[nodiscard]] TerminalTabClearResult ClearTabs( std::chrono::steady_clock::time_point deadline ) noexcept;
	//! Detaches the UI projection from live runtime instances without closing or
	//! restarting them. The returned records are stable runtime coordinates that
	//! may later be attached by the same process-local manager.
	[[nodiscard]] TerminalDetachedTabProjection DetachTabs() noexcept;
	//! Attaches a previously detached projection. Fails closed if any referenced
	//! runtime instance is missing; the current projection is left untouched.
	[[nodiscard]] TerminalTabProjectionAttachResult AttachTabs( TerminalDetachedTabProjection projection ) noexcept;
	//! Brings the projection in line with the runtime topology (#403). Only the
	//! sessions that already hold one of this projection's tabs are read: a
	//! pane another client (the tmux facade) added to such a session becomes a
	//! tab, a tab whose pane was removed is dropped without closing anything,
	//! and a change of the runtime's current pane is reported once. Bounded by
	//! the pane count; never starts or closes a process.
	[[nodiscard]] TerminalTabTopologyReconcileResult ReconcileTopology();
	void Resize( TerminalSize size );
	[[nodiscard]] bool ResizeTab( std::uint64_t tabId, TerminalSize size );
	//! Applies the stable terminal.integrated.scrollback policy to existing tabs
	//! and remembers it for future/restarted models. No PTY is restarted.
	[[nodiscard]] std::vector<TerminalTabScrollbackChange> SetScrollbackLimit( std::size_t lines );
	[[nodiscard]] std::size_t ScrollbackLimit() const noexcept;
	void Close() noexcept;

	[[nodiscard]] TerminalDrainResult DrainOutput( std::uint64_t tabId );
	//! Protocol marks bytes the terminal sends by itself (replies, focus
	//! reports); only Interactive input makes a tab leave its first prompt.
	[[nodiscard]] TerminalQueueInputResult QueueInput( std::uint64_t tabId, std::span<const std::uint8_t> bytes, TerminalInputSource source = TerminalInputSource::Interactive );
	[[nodiscard]] TerminalQueueInputResult QueueActiveInput( std::span<const std::uint8_t> bytes );
	//! Retries terminal protocol replies (DSR/DA/etc.) which were deferred only
	//! because the bounded session input queue was full.
	[[nodiscard]] TerminalQueueInputResult FlushPendingProtocolInput( std::uint64_t tabId );
	void RecordViewportDiagnostic( std::uint64_t tabId, const TerminalViewportDiagnosticSnapshot& snapshot ) noexcept;
	[[nodiscard]] bool HasPendingProtocolInput( std::uint64_t tabId ) const noexcept;
	[[nodiscard]] const TerminalModel* Model( std::uint64_t tabId ) const noexcept;
	[[nodiscard]] TerminalModel* Model( std::uint64_t tabId ) noexcept;
	[[nodiscard]] const TerminalModel* ActiveModel() const noexcept;
	[[nodiscard]] TerminalModel* ActiveModel() noexcept;
	[[nodiscard]] std::shared_ptr<TerminalInstance> AcquireProjection( std::uint64_t tabId ) noexcept;
	[[nodiscard]] std::optional<std::uint64_t> ActiveTabId() const noexcept;
	[[nodiscard]] std::vector<TerminalTabSnapshot> Snapshot() const;
	[[nodiscard]] std::vector<TerminalTabProjectionRecord> ProjectionSnapshot() const;
	//! Bounded job-membership observation for one live tab (#402).
	[[nodiscard]] std::optional<TerminalBackendJobProcesses> ObserveJobProcesses( std::uint64_t tabId ) const noexcept;
	[[nodiscard]] std::size_t TabCount() const noexcept;
	[[nodiscard]] bool HasStartedAnySession() const noexcept;

private:
	struct Impl;
	std::shared_ptr<Impl> m_impl;
};

} // namespace terminal
