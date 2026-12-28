/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "terminal/tmux/TmuxCommandDispatcher.h"
#include <sakura/foundation/CallbackBoundary.h>

#include "terminal/tmux/TmuxTargetResolver.h"

#include <algorithm>
#include <charconv>
#include <limits>
#include <utility>
#include <variant>

namespace terminal::tmux {
namespace {

[[nodiscard]] TmuxCommandResult Result(TmuxCommandResultCode code, std::string_view diagnostic = {}) noexcept
{
	return { code, {}, diagnostic, {}, {}, {} };
}

[[nodiscard]] TmuxCommandResult Output(std::string output)
{
	return { TmuxCommandResultCode::Succeeded, std::move(output), {}, {}, {}, {} };
}

[[nodiscard]] TmuxCommandResultCode Status(const TmuxRuntimeResult& runtime) noexcept
{
	switch (runtime.code) {
	case TmuxRuntimeCode::Succeeded: return TmuxCommandResultCode::Succeeded;
	case TmuxRuntimeCode::InvalidRequest: return TmuxCommandResultCode::InvalidUsage;
	case TmuxRuntimeCode::TargetMissing: return TmuxCommandResultCode::TargetMissing;
	case TmuxRuntimeCode::TopologyChanged: return TmuxCommandResultCode::TopologyChanged;
	case TmuxRuntimeCode::Denied: return TmuxCommandResultCode::Denied;
	case TmuxRuntimeCode::ResourceExhausted:
	case TmuxRuntimeCode::IdentityExhausted: return TmuxCommandResultCode::ResourceExhausted;
	case TmuxRuntimeCode::DeadlineExceeded: return TmuxCommandResultCode::DeadlineExceeded;
	case TmuxRuntimeCode::Ambiguous: return TmuxCommandResultCode::Ambiguous;
	case TmuxRuntimeCode::NotRunning:
	case TmuxRuntimeCode::Unavailable:
	case TmuxRuntimeCode::Stopped: return TmuxCommandResultCode::Unavailable;
	case TmuxRuntimeCode::Unsupported: return TmuxCommandResultCode::UnsupportedSurface;
	}
	return TmuxCommandResultCode::InternalError;
}

[[nodiscard]] TmuxCommandResult MapRuntime(const TmuxRuntimeResult& runtime, std::string output = {})
{
	return { Status(runtime), std::move(output), {}, runtime.sessionId, runtime.windowId, runtime.paneId };
}

[[nodiscard]] TmuxCommandResult MapTarget(const TmuxTargetResult& target)
{
	switch (target.code) {
	case TmuxTargetCode::Succeeded: return Result(TmuxCommandResultCode::Succeeded);
	case TmuxTargetCode::TargetMissing: return Result(TmuxCommandResultCode::TargetMissing, "target-missing");
	case TmuxTargetCode::Ambiguous: return Result(TmuxCommandResultCode::Ambiguous, "ambiguous-target");
	case TmuxTargetCode::InvalidSyntax: return Result(TmuxCommandResultCode::InvalidUsage, "invalid-target");
	}
	return Result(TmuxCommandResultCode::InternalError, "internal-error");
}

[[nodiscard]] bool ParseSigned(std::string_view value, std::int64_t& output) noexcept
{
	if (value.empty()) return false;
	const auto parsed = std::from_chars(value.data(), value.data() + value.size(), output);
	return parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size();
}

[[nodiscard]] const TmuxSessionView* FindSession(const TmuxRuntimeSnapshot& snapshot, TerminalSessionId id) noexcept
{
	const auto found = std::find_if(snapshot.sessions.begin(), snapshot.sessions.end(),
		[id](const auto& session) { return session.id == id; });
	return found == snapshot.sessions.end() ? nullptr : &*found;
}

[[nodiscard]] const TmuxWindowView* FindWindow(const TmuxRuntimeSnapshot& snapshot,
	TerminalSessionId sessionId, TerminalWindowId id) noexcept
{
	const auto* session = FindSession(snapshot, sessionId);
	if (!session) return nullptr;
	const auto found = std::find_if(session->windows.begin(), session->windows.end(),
		[id](const auto& window) { return window.id == id; });
	return found == session->windows.end() ? nullptr : &*found;
}

[[nodiscard]] const TmuxPaneView* FindPane(const TmuxRuntimeSnapshot& snapshot,
	TerminalSessionId sessionId, TerminalWindowId windowId, TerminalPaneId id) noexcept
{
	const auto* window = FindWindow(snapshot, sessionId, windowId);
	if (!window) return nullptr;
	const auto found = std::find_if(window->panes.begin(), window->panes.end(),
		[id](const auto& pane) { return pane.id == id; });
	return found == window->panes.end() ? nullptr : &*found;
}

[[nodiscard]] TmuxFormatContext Context(const TmuxRuntimeSnapshot& snapshot,
	TerminalSessionId sessionId, TerminalWindowId windowId, std::optional<TerminalPaneId> paneId = std::nullopt) noexcept
{
	return { FindSession(snapshot, sessionId), FindWindow(snapshot, sessionId, windowId),
		paneId ? FindPane(snapshot, sessionId, windowId, *paneId) : nullptr };
}

[[nodiscard]] bool AppendLine(std::string& output, std::string_view value, std::size_t maximum)
{
	if (value.size() > maximum || output.size() > maximum - value.size()) return false;
	output.append(value.data(), value.size());
	if (output.empty() || output.back() != '\n') {
		if (output.size() == maximum) return false;
		output.push_back('\n');
	}
	return true;
}

[[nodiscard]] bool AppendIdLine(std::string& output, char prefix, std::uint64_t value, std::size_t maximum)
{
	const auto text = std::string(1, prefix) + std::to_string(value);
	return AppendLine(output, text, maximum);
}

[[nodiscard]] TmuxCommandResult RenderFormat(std::string& output, std::string_view format,
	const TmuxFormatContext& context, const TmuxFormatLimits& limits, std::size_t maximum)
{
	const auto rendered = TmuxFormatEvaluator::Evaluate(format, context, limits);
	if (!rendered.Succeeded()) return Result(rendered.code == TmuxFormatCode::ResourceExhausted
		? TmuxCommandResultCode::ResourceExhausted : TmuxCommandResultCode::InvalidUsage, "format-error");
	if (!AppendLine(output, rendered.value, maximum)) return Result(TmuxCommandResultCode::ResourceExhausted, "output-limit");
	return Result(TmuxCommandResultCode::Succeeded);
}

[[nodiscard]] bool SameTarget(const TmuxResolvedTarget& left, const TmuxResolvedTarget& right) noexcept
{
	return left.sessionId == right.sessionId && left.windowId == right.windowId && left.paneId == right.paneId;
}

//! A caller receives either a target from one validated revision or a final
//! error. A changed topology never combines a stale coordinate with a new ID.
[[nodiscard]] std::variant<TmuxResolvedTarget, TmuxCommandResult> ResolveForOperation(
	ITmuxRuntimePort& runtime, const TmuxRuntimeSnapshot& snapshot, TmuxTargetKind kind,
	const std::optional<std::string>& selector, const TmuxCallerContext& caller)
{
	const auto text = selector ? std::optional<std::string_view>(*selector) : std::nullopt;
	auto first = TmuxTargetResolver::Resolve(snapshot, kind, text, caller);
	if (!first.Succeeded()) return MapTarget(first);
	const auto latest = runtime.Snapshot();
	if (latest.revision == first.Target().revision) return std::move(first).TakeTarget();
	if (!first.Target().usedStableIdentity) return Result(TmuxCommandResultCode::TopologyChanged, "topology-changed");
	auto resolved = TmuxTargetResolver::Resolve(latest, kind, text, caller);
	if (!resolved.Succeeded()) return MapTarget(resolved);
	if (!SameTarget(first.Target(), resolved.Target())) return Result(TmuxCommandResultCode::TargetMissing, "target-missing");
	return std::move(resolved).TakeTarget();
}

} // namespace

TmuxCommandDispatcher::TmuxCommandDispatcher(ITmuxRuntimePort& runtime,
	const TmuxCompatibilityProfile& profile, TmuxDispatcherLimits limits, TmuxCallerContext caller)
	: m_runtime(runtime), m_profile(profile), m_limits(std::move(limits)), m_caller(caller)
{
}

TmuxCommandResult TmuxCommandDispatcher::Dispatch(const TmuxCommand& command) noexcept
{
	return platform::foundation::CallbackBoundary::Invoke([&]() -> TmuxCommandResult {
		if (command.Kind() == TmuxCommandKind::Version) {
			std::string version(kTmuxCompatibilityVersion);
			version.push_back('\n');
			return Output(std::move(version));
		}
		const auto snapshot = m_runtime.Snapshot();
		switch (command.Kind()) {
		case TmuxCommandKind::ListPanes:
		case TmuxCommandKind::ListSessions:
		case TmuxCommandKind::ListWindows: return DispatchList(command, snapshot);
		case TmuxCommandKind::SendKeys: return DispatchSend(command, snapshot);
		case TmuxCommandKind::CapturePane: return DispatchCapture(command, snapshot);
		case TmuxCommandKind::DisplayMessage: return DispatchDisplay(command, snapshot);
		case TmuxCommandKind::NewSession:
		case TmuxCommandKind::NewWindow:
		case TmuxCommandKind::SplitWindow:
		case TmuxCommandKind::SelectWindow:
		case TmuxCommandKind::SelectPane:
		case TmuxCommandKind::HasSession:
		case TmuxCommandKind::KillPane:
		case TmuxCommandKind::KillWindow:
		case TmuxCommandKind::KillSession: return DispatchTopology(command, snapshot);
		case TmuxCommandKind::WaitFor: return DispatchWait(command, snapshot);
		case TmuxCommandKind::Version: break;
		}
		return Result(TmuxCommandResultCode::InternalError, "internal-error");
	}, [&]() -> TmuxCommandResult {
		return Result(TmuxCommandResultCode::InternalError, "internal-error");
	});
}

TmuxCommandResult TmuxCommandDispatcher::DispatchList(const TmuxCommand& command,
	const TmuxRuntimeSnapshot& snapshot)
{
	if (!command.Operands().empty()) return Result(TmuxCommandResultCode::UnsupportedSurface, "command-tail-unsupported");
	std::string output;
	const auto format = command.Format() ? *command.Format()
		: command.Kind() == TmuxCommandKind::ListSessions ? m_profile.listSessionsFormat
		: command.Kind() == TmuxCommandKind::ListWindows ? m_profile.listWindowsFormat : m_profile.listPanesFormat;
	if (command.Kind() == TmuxCommandKind::ListSessions) {
		for (const auto& session : snapshot.sessions) {
			const TmuxFormatContext context{ &session, nullptr, nullptr };
			if (command.Filter()) {
				const auto filter = TmuxFormatEvaluator::EvaluateFilter(*command.Filter(), context, m_limits.formatLimits);
				if (!filter.Succeeded()) return Result(TmuxCommandResultCode::InvalidUsage, "filter-error");
				if (!filter.value) continue;
			}
			const auto result = RenderFormat(output, format, context, m_limits.formatLimits, m_limits.maximumOutputBytes);
			if (!result.Succeeded()) return result;
		}
	} else if (command.Kind() == TmuxCommandKind::ListWindows) {
		std::vector<std::pair<const TmuxSessionView*, const TmuxWindowView*>> windows;
		if (command.All()) {
			for (const auto& session : snapshot.sessions) for (const auto& window : session.windows) windows.emplace_back(&session, &window);
		} else {
			const auto target = TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Window, command.Target()
				? std::optional<std::string_view>(*command.Target()) : std::nullopt, m_caller);
			if (!target.Succeeded()) return MapTarget(target);
			const auto* session = FindSession(snapshot, target.Target().sessionId);
			if (!session) return Result(TmuxCommandResultCode::TargetMissing, "target-missing");
			if (command.Target() && command.Target()->find('.') != std::string::npos) return Result(TmuxCommandResultCode::InvalidUsage, "invalid-target");
			for (const auto& window : session->windows) windows.emplace_back(session, &window);
		}
		for (const auto& [session, window] : windows) {
			const TmuxFormatContext context{ session, window, nullptr };
			if (command.Filter()) {
				const auto filter = TmuxFormatEvaluator::EvaluateFilter(*command.Filter(), context, m_limits.formatLimits);
				if (!filter.Succeeded()) return Result(TmuxCommandResultCode::InvalidUsage, "filter-error");
				if (!filter.value) continue;
			}
			const auto result = RenderFormat(output, format, context, m_limits.formatLimits, m_limits.maximumOutputBytes);
			if (!result.Succeeded()) return result;
		}
	} else {
		std::vector<std::pair<const TmuxSessionView*, const TmuxWindowView*>> windows;
		if (command.All() || command.SessionsOnly()) {
			for (const auto& session : snapshot.sessions) for (const auto& window : session.windows) windows.emplace_back(&session, &window);
		} else {
			const auto target = TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Window, command.Target()
				? std::optional<std::string_view>(*command.Target()) : std::nullopt, m_caller);
			if (!target.Succeeded()) return MapTarget(target);
			const auto* session = FindSession(snapshot, target.Target().sessionId);
			const auto* window = FindWindow(snapshot, target.Target().sessionId, target.Target().windowId);
			if (!session || !window) return Result(TmuxCommandResultCode::TargetMissing, "target-missing");
			windows.emplace_back(session, window);
		}
		for (const auto& [session, window] : windows) for (const auto& pane : window->panes) {
			const TmuxFormatContext context{ session, window, &pane };
			if (command.Filter()) {
				const auto filter = TmuxFormatEvaluator::EvaluateFilter(*command.Filter(), context, m_limits.formatLimits);
				if (!filter.Succeeded()) return Result(TmuxCommandResultCode::InvalidUsage, "filter-error");
				if (!filter.value) continue;
			}
			const auto result = RenderFormat(output, format, context, m_limits.formatLimits, m_limits.maximumOutputBytes);
			if (!result.Succeeded()) return result;
		}
	}
	return Output(std::move(output));
}

TmuxCommandResult TmuxCommandDispatcher::DispatchSend(const TmuxCommand& command,
	const TmuxRuntimeSnapshot& snapshot)
{
	const auto target = ResolveForOperation(m_runtime, snapshot, TmuxTargetKind::Pane, command.Target(), m_caller);
	if (const auto* error = std::get_if<TmuxCommandResult>(&target)) return *error;
	const auto& resolvedTarget = std::get<TmuxResolvedTarget>(target);
	const auto repeat = command.RepeatCount();
	if (repeat == 0 || repeat > 100) {
		return Result(TmuxCommandResultCode::InvalidUsage, "invalid-repeat");
	}
	std::vector<TmuxInputToken> tokens;
	std::size_t inputBytes = 0;
	for (const auto& operand : command.Operands()) {
		if (operand.size() > m_limits.maximumInputBytes - std::min(inputBytes, m_limits.maximumInputBytes)) {
			return Result(TmuxCommandResultCode::ResourceExhausted, "input-limit");
		}
		inputBytes += operand.size();
	}
	if (inputBytes > m_limits.maximumInputBytes / repeat) return Result(TmuxCommandResultCode::ResourceExhausted, "input-limit");
	if (command.Literal()) {
		std::string literalText;
		literalText.reserve(inputBytes);
		for (const auto& operand : command.Operands()) literalText += operand;
		if (!literalText.empty()) tokens.push_back(TmuxInputToken{ TmuxInputTokenKind::LiteralText, std::move(literalText) });
	} else for (const auto& operand : command.Operands()) {
		const bool named =
			((operand == "Enter") || (operand == "Escape") || (operand == "Tab") || (operand == "BSpace") ||
			(operand == "Space") || (operand == "Up") || (operand == "Down") || (operand == "Left") ||
			(operand == "Right") || (operand == "Home") || (operand == "End") || (operand == "PageUp") ||
			(operand == "PageDown") || (operand == "Insert") || (operand == "Delete") ||
			(operand.size() == 2 && operand[0] == 'F' && operand[1] >= '1' && operand[1] <= '9') ||
			(operand == "F10") || (operand == "F11") || (operand == "F12") ||
			(operand.size() == 3 && operand[0] == 'C' && operand[1] == '-' &&
				((operand[2] >= 'a' && operand[2] <= 'z') || operand[2] == '@' || operand[2] == '[' ||
					operand[2] == '\\' || operand[2] == ']' || operand[2] == '^' || operand[2] == '_' || operand[2] == '?')));
		tokens.push_back(TmuxInputToken{ named ? TmuxInputTokenKind::NamedKey : TmuxInputTokenKind::LiteralText, operand });
	}
	return MapRuntime(m_runtime.SendKeys({ resolvedTarget, std::move(tokens), repeat, resolvedTarget.revision }));
}

TmuxCommandResult TmuxCommandDispatcher::DispatchCapture(const TmuxCommand& command,
	const TmuxRuntimeSnapshot& snapshot)
{
	if (!command.Operands().empty()) return Result(TmuxCommandResultCode::UnsupportedSurface, "command-tail-unsupported");
	const auto target = ResolveForOperation(m_runtime, snapshot, TmuxTargetKind::Pane, command.Target(), m_caller);
	if (const auto* error = std::get_if<TmuxCommandResult>(&target)) return *error;
	const auto& resolvedTarget = std::get<TmuxResolvedTarget>(target);
	std::optional<std::int64_t> startLine;
	std::optional<std::int64_t> endLine;
	const bool fromHistory = command.StartLine() && *command.StartLine() == "-";
	const bool throughScreen = command.EndLine() && *command.EndLine() == "-";
	if (command.StartLine() && !fromHistory && !ParseSigned(*command.StartLine(), startLine.emplace())) {
		return Result(TmuxCommandResultCode::InvalidUsage, "invalid-start");
	}
	if (command.EndLine() && !throughScreen && !ParseSigned(*command.EndLine(), endLine.emplace())) {
		return Result(TmuxCommandResultCode::InvalidUsage, "invalid-end");
	}
	if (startLine && endLine && *startLine > *endLine) return Result(TmuxCommandResultCode::InvalidUsage, "invalid-range");
	const auto capture = m_runtime.CapturePane({ resolvedTarget, startLine, endLine,
		fromHistory, throughScreen, command.JoinWrapped(), resolvedTarget.revision });
	if (capture.code != TmuxRuntimeCode::Succeeded) return MapRuntime(TmuxRuntimeResult{ capture.code, snapshot.revision });
	if (!capture.complete || capture.gap || capture.truncated) return Result(TmuxCommandResultCode::ResourceExhausted, capture.gap ? "capture-gap" : "capture-truncated");
	std::string output;
	bool withinLimit = true;
	std::for_each(capture.lines.begin(), capture.lines.end(), [&](const TmuxCapturedLine& line) {
		if (withinLimit) withinLimit = AppendLine(output, line.text, m_limits.maximumOutputBytes);
	});
	if (!withinLimit) return Result(TmuxCommandResultCode::ResourceExhausted, "output-limit");
	return Output(std::move(output));
}

TmuxCommandResult TmuxCommandDispatcher::DispatchDisplay(const TmuxCommand& command,
	const TmuxRuntimeSnapshot& snapshot)
{
	if (command.Operands().size() > 1) return Result(TmuxCommandResultCode::UnsupportedSurface, "unsupported-operand");
	auto target = TmuxTargetResolver::Resolve(snapshot, TmuxTargetKind::Pane, command.Target()
		? std::optional<std::string_view>(*command.Target()) : std::nullopt, m_caller);
	if (!target.Succeeded()) return MapTarget(target);
	const auto format = command.Format() ? *command.Format() : command.Operands().empty() ? m_profile.displayFormat : command.Operands().front();
	const auto context = Context(snapshot, target.Target().sessionId, target.Target().windowId, target.Target().paneId);
	std::string output;
	const auto rendered = TmuxFormatEvaluator::Evaluate(format, context, m_limits.formatLimits);
	if (!rendered.Succeeded()) return Result(rendered.code == TmuxFormatCode::ResourceExhausted
		? TmuxCommandResultCode::ResourceExhausted : TmuxCommandResultCode::InvalidUsage, "format-error");
	if (!AppendLine(output, rendered.value, m_limits.maximumOutputBytes)) return Result(TmuxCommandResultCode::ResourceExhausted, "output-limit");
	return Output(std::move(output));
}

TmuxCommandResult TmuxCommandDispatcher::DispatchTopology(const TmuxCommand& command,
	const TmuxRuntimeSnapshot& snapshot)
{
	if (!command.Operands().empty()) return Result(TmuxCommandResultCode::UnsupportedSurface, "command-tail-unsupported");
	if (command.Kind() == TmuxCommandKind::HasSession && !command.Target()) return Result(TmuxCommandResultCode::InvalidUsage, "missing-target");
	if (command.Kind() == TmuxCommandKind::NewSession) {
		if (command.SessionName() && command.SessionName()->empty()) return Result(TmuxCommandResultCode::InvalidUsage, "invalid-session-name");
		return MapRuntime(m_runtime.CreateSession(TmuxCreateSessionRequest{
			command.SessionName().value_or(std::string{}), command.Directory().value_or(std::string{}), true, snapshot.revision }));
	}
	if (command.Kind() == TmuxCommandKind::NewWindow) {
		const auto target = ResolveForOperation(m_runtime, snapshot, TmuxTargetKind::Window, command.Target(), m_caller);
		if (const auto* error = std::get_if<TmuxCommandResult>(&target)) return *error;
		const auto& resolvedTarget = std::get<TmuxResolvedTarget>(target);
		const auto runtime = m_runtime.CreateTerminalWindow(TmuxCreateWindowRequest{
			resolvedTarget.sessionId, command.WindowName().value_or(std::string{}), command.Directory().value_or(std::string{}), command.Detached(), resolvedTarget.revision });
		std::string output;
		if (runtime.Succeeded() && command.PrintResult() && runtime.windowId) {
			if (command.Format()) {
				const auto after = m_runtime.Snapshot();
				const auto context = Context(after, resolvedTarget.sessionId, *runtime.windowId);
				const auto rendered = TmuxFormatEvaluator::Evaluate(*command.Format(), context, m_limits.formatLimits);
				if (!rendered.Succeeded() || !AppendLine(output, rendered.value, m_limits.maximumOutputBytes)) return Result(TmuxCommandResultCode::InvalidUsage, "format-error");
			} else if (!AppendIdLine(output, '@', runtime.windowId->value, m_limits.maximumOutputBytes)) return Result(TmuxCommandResultCode::ResourceExhausted, "output-limit");
		}
		return MapRuntime(runtime, std::move(output));
	}
	if (command.Kind() == TmuxCommandKind::SplitWindow) {
		const auto target = ResolveForOperation(m_runtime, snapshot, TmuxTargetKind::Pane, command.Target(), m_caller);
		if (const auto* error = std::get_if<TmuxCommandResult>(&target)) return *error;
		const auto& resolvedTarget = std::get<TmuxResolvedTarget>(target);
		if (command.Length() && command.Percentage()) return Result(TmuxCommandResultCode::InvalidUsage, "conflicting-size");
		TmuxSplitWindowRequest request{ resolvedTarget,
			command.Vertical() ? TerminalPaneOrientation::Vertical : TerminalPaneOrientation::Horizontal,
			command.Directory(), command.Length(), command.Percentage(), command.Detached(), resolvedTarget.revision };
		const auto runtime = m_runtime.SplitWindow(request);
		std::string output;
		if (runtime.Succeeded() && command.PrintResult() && runtime.paneId) {
			if (command.Format()) {
				const auto after = m_runtime.Snapshot();
				const auto context = Context(after, resolvedTarget.sessionId, resolvedTarget.windowId, runtime.paneId);
				const auto rendered = TmuxFormatEvaluator::Evaluate(*command.Format(), context, m_limits.formatLimits);
				if (!rendered.Succeeded() || !AppendLine(output, rendered.value, m_limits.maximumOutputBytes)) return Result(TmuxCommandResultCode::InvalidUsage, "format-error");
			} else if (!AppendIdLine(output, '%', runtime.paneId->value, m_limits.maximumOutputBytes)) return Result(TmuxCommandResultCode::ResourceExhausted, "output-limit");
		}
		return MapRuntime(runtime, std::move(output));
	}

	const TmuxTargetKind targetKind = command.Kind() == TmuxCommandKind::SelectWindow || command.Kind() == TmuxCommandKind::KillWindow
		? TmuxTargetKind::Window : command.Kind() == TmuxCommandKind::SelectPane || command.Kind() == TmuxCommandKind::KillPane
		? TmuxTargetKind::Pane : TmuxTargetKind::Session;
	const auto target = ResolveForOperation(m_runtime, snapshot, targetKind, command.Target(), m_caller);
	if (const auto* error = std::get_if<TmuxCommandResult>(&target)) return *error;
	const auto& resolvedTarget = std::get<TmuxResolvedTarget>(target);
	if (command.Kind() == TmuxCommandKind::SelectWindow) return MapRuntime(m_runtime.SelectWindow(TmuxSelectRequest{ resolvedTarget, resolvedTarget.revision }));
	if (command.Kind() == TmuxCommandKind::SelectPane) return MapRuntime(m_runtime.SelectPane(TmuxSelectRequest{ resolvedTarget, resolvedTarget.revision }));
	if (command.Kind() == TmuxCommandKind::KillPane) return MapRuntime(m_runtime.ClosePane(TmuxCloseRequest{ resolvedTarget, resolvedTarget.revision }));
	if (command.Kind() == TmuxCommandKind::KillWindow) return MapRuntime(m_runtime.CloseWindow(TmuxCloseRequest{ resolvedTarget, resolvedTarget.revision }));
	if (command.Kind() == TmuxCommandKind::KillSession) return MapRuntime(m_runtime.CloseSession(TmuxCloseRequest{ resolvedTarget, resolvedTarget.revision }));
	return Result(TmuxCommandResultCode::InternalError, "internal-error");
}

TmuxCommandResult TmuxCommandDispatcher::DispatchWait(const TmuxCommand& command,
	const TmuxRuntimeSnapshot& snapshot)
{
	if (!command.Channel() || command.Channel()->empty()) return Result(TmuxCommandResultCode::InvalidUsage, "missing-channel");
	const auto operation = command.Signal() ? TmuxWaitOperation::Signal : command.Lock() ? TmuxWaitOperation::Lock
		: command.Unlock() ? TmuxWaitOperation::Unlock : TmuxWaitOperation::Wait;
	TmuxWaitRequest request{ operation, *command.Channel(), std::chrono::steady_clock::now() + m_limits.maximumWait, snapshot.revision };
	return MapRuntime(m_runtime.WaitFor(request));
}

} // namespace terminal::tmux
