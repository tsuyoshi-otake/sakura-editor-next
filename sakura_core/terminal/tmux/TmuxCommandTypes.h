/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "terminal/contract/TerminalTargetTypes.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace terminal::tmux {

inline constexpr std::string_view kTmuxCompatibilityVersion =
	"sakura-tmux 0.1 (tmux 3.7c command subset; not upstream tmux)";

enum class TmuxCommandKind : std::uint8_t {
	Version,
	ListPanes,
	SendKeys,
	CapturePane,
	DisplayMessage,
	ListSessions,
	ListWindows,
	NewSession,
	NewWindow,
	SplitWindow,
	SelectWindow,
	SelectPane,
	HasSession,
	KillPane,
	KillWindow,
	KillSession,
	WaitFor,
};

enum class TmuxParseCode : std::uint8_t {
	Succeeded,
	InvalidUsage,
	UnsupportedSurface,
};

struct TmuxParseResult final {
	const TmuxParseCode code{ TmuxParseCode::InvalidUsage };
	//! Parser diagnostics are literals, including on allocation failure.
	const std::string_view diagnosticCode{};
};

//! Only a successful parse publishes its staged options to the dispatcher.
class TmuxCommand final {
public:
	[[nodiscard]] TmuxCommandKind Kind() const noexcept { return m_kind; }
	[[nodiscard]] const std::string& CanonicalName() const noexcept { return m_canonicalName; }
	[[nodiscard]] const std::optional<std::string>& Target() const noexcept { return m_target; }
	[[nodiscard]] const std::optional<std::string>& Format() const noexcept { return m_format; }
	[[nodiscard]] const std::optional<std::string>& Filter() const noexcept { return m_filter; }
	[[nodiscard]] const std::optional<std::string>& SessionName() const noexcept { return m_sessionName; }
	[[nodiscard]] const std::optional<std::string>& WindowName() const noexcept { return m_windowName; }
	[[nodiscard]] const std::optional<std::string>& Directory() const noexcept { return m_directory; }
	[[nodiscard]] const std::optional<std::string>& StartLine() const noexcept { return m_startLine; }
	[[nodiscard]] const std::optional<std::string>& EndLine() const noexcept { return m_endLine; }
	[[nodiscard]] const std::optional<std::string>& Length() const noexcept { return m_length; }
	[[nodiscard]] const std::optional<std::string>& Percentage() const noexcept { return m_percentage; }
	[[nodiscard]] const std::optional<std::string>& Channel() const noexcept { return m_channel; }
	[[nodiscard]] std::uint16_t RepeatCount() const noexcept { return m_repeatCount; }
	[[nodiscard]] bool Literal() const noexcept { return m_literal; }
	[[nodiscard]] bool JoinWrapped() const noexcept { return m_joinWrapped; }
	[[nodiscard]] bool Vertical() const noexcept { return m_vertical; }
	[[nodiscard]] bool Detached() const noexcept { return m_detached; }
	[[nodiscard]] bool PrintResult() const noexcept { return m_printResult; }
	[[nodiscard]] bool All() const noexcept { return m_all; }
	[[nodiscard]] bool SessionsOnly() const noexcept { return m_sessionsOnly; }
	[[nodiscard]] bool Signal() const noexcept { return m_signal; }
	[[nodiscard]] bool Lock() const noexcept { return m_lock; }
	[[nodiscard]] bool Unlock() const noexcept { return m_unlock; }
	[[nodiscard]] const std::vector<std::string>& Operands() const noexcept { return m_operands; }

private:
	friend TmuxParseResult ParseTmuxArguments(const std::vector<std::string>&, TmuxCommand&) noexcept;
	[[nodiscard]] bool SetClusterFlags(std::string_view token, std::string_view allowed) noexcept;
	[[nodiscard]] TmuxParseResult ParseCommandOptions(const std::vector<std::string>& argv);

	TmuxCommandKind m_kind{ TmuxCommandKind::Version };
	std::string m_canonicalName;
	std::optional<std::string> m_target;
	std::optional<std::string> m_format;
	std::optional<std::string> m_filter;
	std::optional<std::string> m_sessionName;
	std::optional<std::string> m_windowName;
	std::optional<std::string> m_directory;
	std::optional<std::string> m_startLine;
	std::optional<std::string> m_endLine;
	std::optional<std::string> m_length;
	std::optional<std::string> m_percentage;
	std::optional<std::string> m_channel;
	std::uint16_t m_repeatCount{ 1 };
	bool m_print{};
	bool m_literal{};
	bool m_joinWrapped{};
	bool m_horizontal{};
	bool m_vertical{};
	bool m_detached{};
	bool m_printResult{};
	bool m_all{};
	bool m_sessionsOnly{};
	bool m_signal{};
	bool m_lock{};
	bool m_unlock{};
	std::vector<std::string> m_operands;
};

[[nodiscard]] TmuxParseResult ParseTmuxArguments(
	const std::vector<std::string>& argv,
	TmuxCommand& command) noexcept;

enum class TmuxTargetKind : std::uint8_t {
	Session,
	Window,
	Pane,
};

struct TmuxPaneView final {
	const TerminalPaneId id{};
	const TerminalInstanceId instanceId{};
	const TerminalTargetCoordinate coordinate{};
	const std::string title{};
	const std::string currentCommand{};
	const std::optional<std::uint32_t> deadStatus{};
	const std::size_t index{};
	const std::size_t width{};
	const std::size_t height{};
	const std::size_t historySize{};
	const std::size_t historyLimit{};
	const bool active{};
	const bool dead{};
};

struct TmuxWindowView final {
	const TerminalWindowId id{};
	const std::string name{};
	const std::size_t index{};
	const std::size_t width{};
	const std::size_t height{};
	const std::string layout{};
	const bool active{};
	const std::vector<TmuxPaneView> panes{};
};

struct TmuxSessionView final {
	const TerminalSessionId id{};
	const std::string name{};
	const std::size_t index{};
	const std::size_t createdSeconds{};
	const std::size_t activitySeconds{};
	const bool active{};
	const bool attached{};
	const std::vector<TmuxWindowView> windows{};
};

struct TmuxRuntimeSnapshot final {
	const TerminalTopologyRevision revision{};
	const std::optional<TerminalSessionId> activeSession{};
	const std::vector<TmuxSessionView> sessions{};
};

class TmuxResolvedTarget final {
public:
	TmuxResolvedTarget() noexcept = default;
	TmuxResolvedTarget(TmuxTargetKind type, TerminalTopologyRevision topology, TerminalSessionId session,
		TerminalWindowId window, TerminalPaneId pane, TerminalTargetCoordinate coordinate, bool stable) noexcept
		: kind(type), revision(topology), sessionId(session), windowId(window), paneId(pane),
		  usedStableIdentity(stable), m_coordinate(std::move(coordinate)) {}

	[[nodiscard]] const TerminalTargetCoordinate& Coordinate() const noexcept { return m_coordinate; }

	const TmuxTargetKind kind{ TmuxTargetKind::Pane };
	const TerminalTopologyRevision revision{};
	const TerminalSessionId sessionId{};
	const TerminalWindowId windowId{};
	const TerminalPaneId paneId{};
	const bool usedStableIdentity{};

private:
	TerminalTargetCoordinate m_coordinate{};
};

enum class TmuxRuntimeCode : std::uint8_t {
	Succeeded,
	InvalidRequest,
	TargetMissing,
	TopologyChanged,
	NotRunning,
	Denied,
	DeadlineExceeded,
	ResourceExhausted,
	Ambiguous,
	Unsupported,
	Unavailable,
	Stopped,
	IdentityExhausted,
};

struct TmuxRuntimeResult final {
	const TmuxRuntimeCode code{ TmuxRuntimeCode::Unavailable };
	const TerminalTopologyRevision revision{};
	const std::optional<TerminalSessionId> sessionId{};
	const std::optional<TerminalWindowId> windowId{};
	const std::optional<TerminalPaneId> paneId{};

	[[nodiscard]] bool Succeeded() const noexcept { return code == TmuxRuntimeCode::Succeeded; }
};

struct TmuxCreateSessionRequest final {
	const std::string name{};
	const std::string directory{};
	const bool detached{ true };
	const TerminalTopologyRevision expectedRevision{};
};

struct TmuxCreateWindowRequest final {
	const TerminalSessionId sessionId{};
	const std::string name{};
	const std::string directory{};
	const bool detached{};
	const TerminalTopologyRevision expectedRevision{};
};

struct TmuxSplitWindowRequest final {
	const TmuxResolvedTarget target{};
	const TerminalPaneOrientation orientation{ TerminalPaneOrientation::Horizontal };
	const std::optional<std::string> directory{};
	const std::optional<std::string> length{};
	const std::optional<std::string> percentage{};
	const bool detached{};
	const TerminalTopologyRevision expectedRevision{};
};

struct TmuxSelectRequest final {
	const TmuxResolvedTarget target{};
	const TerminalTopologyRevision expectedRevision{};
};

struct TmuxCloseRequest final {
	const TmuxResolvedTarget target{};
	const TerminalTopologyRevision expectedRevision{};
};

enum class TmuxInputTokenKind : std::uint8_t {
	LiteralText,
	NamedKey,
};

struct TmuxInputToken final {
	const TmuxInputTokenKind kind{ TmuxInputTokenKind::LiteralText };
	const std::string text{};
};

struct TmuxInputBatch final {
	const TmuxResolvedTarget target{};
	const std::vector<TmuxInputToken> tokens{};
	const std::uint16_t repeatCount{ 1 };
	const TerminalTopologyRevision expectedRevision{};
};

struct TmuxCaptureRequest final {
	const TmuxResolvedTarget target{};
	const std::optional<std::int64_t> startLine{};
	const std::optional<std::int64_t> endLine{};
	const bool startAtHistoryBeginning{};
	const bool endAtScreenEnd{};
	const bool joinWrapped{};
	const TerminalTopologyRevision expectedRevision{};
};

struct TmuxCapturedLine final {
	const std::string text{};
	const bool wrapped{};
	const bool joined{};
};

struct TmuxCaptureResult final {
	const TmuxRuntimeCode code{ TmuxRuntimeCode::Unavailable };
	const std::vector<TmuxCapturedLine> lines{};
	const bool complete{};
	const bool gap{};
	const bool truncated{};
};

enum class TmuxWaitOperation : std::uint8_t {
	Wait,
	Signal,
	Lock,
	Unlock,
};

struct TmuxWaitRequest final {
	const TmuxWaitOperation operation{ TmuxWaitOperation::Wait };
	const std::string channel{};
	const std::chrono::steady_clock::time_point deadline{};
	const TerminalTopologyRevision expectedRevision{};
};

//! Runtime port injected by the CLI dispatcher. A production implementation
//! adapts these calls to ITerminalRuntimeService; tests can provide a fake
//! without creating an HWND, process, pipe, or terminal session.
class ITmuxRuntimePort {
public:
	virtual ~ITmuxRuntimePort() = default;

	[[nodiscard]] virtual TmuxRuntimeSnapshot Snapshot() const = 0;
	[[nodiscard]] virtual TmuxRuntimeResult CreateSession(const TmuxCreateSessionRequest&) = 0;
	[[nodiscard]] virtual TmuxRuntimeResult CreateTerminalWindow(const TmuxCreateWindowRequest&) = 0;
	[[nodiscard]] virtual TmuxRuntimeResult SplitWindow(const TmuxSplitWindowRequest&) = 0;
	[[nodiscard]] virtual TmuxRuntimeResult SelectWindow(const TmuxSelectRequest&) = 0;
	[[nodiscard]] virtual TmuxRuntimeResult SelectPane(const TmuxSelectRequest&) = 0;
	[[nodiscard]] virtual TmuxRuntimeResult ClosePane(const TmuxCloseRequest&) = 0;
	[[nodiscard]] virtual TmuxRuntimeResult CloseWindow(const TmuxCloseRequest&) = 0;
	[[nodiscard]] virtual TmuxRuntimeResult CloseSession(const TmuxCloseRequest&) = 0;
	[[nodiscard]] virtual TmuxRuntimeResult SendKeys(const TmuxInputBatch&) = 0;
	[[nodiscard]] virtual TmuxCaptureResult CapturePane(const TmuxCaptureRequest&) = 0;
	[[nodiscard]] virtual TmuxRuntimeResult WaitFor(const TmuxWaitRequest&) = 0;
};

struct TmuxFormatContext final {
	const TmuxSessionView* const session{};
	const TmuxWindowView* const window{};
	const TmuxPaneView* const pane{};
};

enum class TmuxFormatCode : std::uint8_t {
	Succeeded,
	InvalidFormat,
	UnknownVariable,
	ResourceExhausted,
};

struct TmuxFormatResult final {
	const TmuxFormatCode code{ TmuxFormatCode::InvalidFormat };
	const std::string value;

	[[nodiscard]] bool Succeeded() const noexcept { return code == TmuxFormatCode::Succeeded; }
};

struct TmuxFilterResult final {
	const TmuxFormatCode code{ TmuxFormatCode::InvalidFormat };
	const bool value{};

	[[nodiscard]] bool Succeeded() const noexcept { return code == TmuxFormatCode::Succeeded; }
};

struct TmuxCompatibilityProfile final {
	const std::string listSessionsFormat{ "#{session_name}: #{session_windows} windows" };
	const std::string listWindowsFormat{ "#{window_index}: #{window_name} (#{window_panes} panes)" };
	const std::string listPanesFormat{ "#{pane_index}: #{pane_id} #{pane_current_command}" };
	const std::string displayFormat{ "#{pane_id}" };
};

//! The pane a tmux command was run from: real tmux's $TMUX_PANE. It defines
//! the implicit current session, window and pane, so a command without -t
//! acts on its own terminal rather than on whichever one was selected last.
//! The bridge supplies the pane it authenticated by job membership; it is
//! never read from the client's argv or environment. An invalid pane (a
//! caller outside every pane, or a pane that has since closed) falls back to
//! the runtime's active session.
struct TmuxCallerContext final {
	const TerminalPaneId paneId{};
};

enum class TmuxCommandResultCode : std::uint8_t {
	Succeeded,
	InvalidUsage,
	UnsupportedSurface,
	TargetMissing,
	TopologyChanged,
	Denied,
	Unavailable,
	ResourceExhausted,
	DeadlineExceeded,
	Ambiguous,
	InternalError,
};

class TmuxCommandResult final {
public:
	TmuxCommandResult() noexcept = default;
	TmuxCommandResult(TmuxCommandResultCode status, std::string output, std::string_view diagnostic,
		std::optional<TerminalSessionId> session, std::optional<TerminalWindowId> window,
		std::optional<TerminalPaneId> pane) noexcept
		: code(status), diagnosticCode(diagnostic), sessionId(session), windowId(window), paneId(pane),
		  m_stdoutText(std::move(output)) {}

	const TmuxCommandResultCode code{ TmuxCommandResultCode::InternalError };
	const std::string_view diagnosticCode{};
	const std::optional<TerminalSessionId> sessionId{};
	const std::optional<TerminalWindowId> windowId{};
	const std::optional<TerminalPaneId> paneId{};

	[[nodiscard]] bool Succeeded() const noexcept { return code == TmuxCommandResultCode::Succeeded; }
	[[nodiscard]] const std::string& StdoutText() const noexcept { return m_stdoutText; }
	[[nodiscard]] std::string TakeStdout() && noexcept { return std::move(m_stdoutText); }

private:
	std::string m_stdoutText;
};

} // namespace terminal::tmux
