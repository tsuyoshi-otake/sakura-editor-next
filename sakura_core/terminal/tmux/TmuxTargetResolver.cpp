/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "terminal/tmux/TmuxTargetResolver.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <charconv>
#include <limits>
#include <utility>

namespace terminal::tmux {
namespace {

struct ParsedSelector final {
	const char prefix{};
	const std::string_view value;
	const bool stable{};
};

[[nodiscard]] TmuxTargetResult Error(TmuxTargetCode code, std::string_view diagnostic) noexcept
{
	return { code, {}, diagnostic };
}

[[nodiscard]] bool IsCanonicalDecimal(std::string_view value, std::uint64_t& output) noexcept
{
	if (value.empty() || (value.size() > 1 && value.front() == '0')) return false;
	if (!std::all_of(value.begin(), value.end(), [](char ch) { return ch >= '0' && ch <= '9'; })) return false;
	const auto parsed = std::from_chars(value.data(), value.data() + value.size(), output);
	return parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size();
}

[[nodiscard]] std::optional<ParsedSelector> ParseSelector(std::string_view text) noexcept
{
	if (text.empty()) return std::nullopt;
	if (text.front() == '$' || text.front() == '@' || text.front() == '%') {
		const auto value = text.substr(1);
		std::uint64_t id{};
		if (!IsCanonicalDecimal(value, id) || id == 0) return std::nullopt;
		return ParsedSelector{ text.front(), value, true };
	}
	if (text.front() == '{' || text.front() == '!' || text.front() == '^' || text.front() == '+' || text.front() == '-') {
		return std::nullopt;
	}
	return ParsedSelector{ {}, text, false };
}

template<typename Id>
[[nodiscard]] bool ParseId(std::string_view text, Id& output) noexcept
{
	std::uint64_t value{};
	if (!IsCanonicalDecimal(text, value) || value == 0) return false;
	output.value = value;
	return true;
}

[[nodiscard]] const TmuxSessionView* ActiveSession(const TmuxRuntimeSnapshot& snapshot) noexcept
{
	const auto found = std::find_if(snapshot.sessions.begin(), snapshot.sessions.end(),
		[&snapshot](const auto& session) {
			return snapshot.activeSession ? session.id == *snapshot.activeSession : session.active;
		});
	return found == snapshot.sessions.end() ? nullptr : &*found;
}

//! tmux's current state for a command without an explicit session. `window`
//! and `pane` are set only when the caller's pane was found; otherwise the
//! session is the runtime's active one and its active window/pane apply.
struct CurrentTarget final {
	const TmuxSessionView* session{};
	const TmuxWindowView* window{};
	const TmuxPaneView* pane{};
};

[[nodiscard]] CurrentTarget FindCurrent(const TmuxRuntimeSnapshot& snapshot,
	const TmuxCallerContext& caller) noexcept
{
	if (caller.paneId.IsValid()) {
		for (const auto& session : snapshot.sessions) {
			for (const auto& window : session.windows) {
				const auto found = std::find_if(window.panes.begin(), window.panes.end(),
					[&caller](const auto& pane) { return pane.id == caller.paneId; });
				if (found != window.panes.end()) return { &session, &window, &*found };
			}
		}
	}
	return { ActiveSession(snapshot), nullptr, nullptr };
}

[[nodiscard]] const TmuxWindowView* ActiveWindowOf(const TmuxSessionView& session) noexcept
{
	const auto found = std::find_if(session.windows.begin(), session.windows.end(),
		[](const auto& item) { return item.active; });
	return found == session.windows.end() ? nullptr : &*found;
}

[[nodiscard]] const TmuxPaneView* ActivePaneOf(const TmuxWindowView& window) noexcept
{
	const auto found = std::find_if(window.panes.begin(), window.panes.end(),
		[](const auto& item) { return item.active; });
	return found == window.panes.end() ? nullptr : &*found;
}

//! The window a selector without a window part refers to: the caller's window
//! inside the caller's session, the session's active window anywhere else.
[[nodiscard]] const TmuxWindowView* CurrentWindowOf(const TmuxSessionView& session,
	const CurrentTarget& current) noexcept
{
	return current.session == &session && current.window ? current.window : ActiveWindowOf(session);
}

[[nodiscard]] const TmuxSessionView* FindSession(const TmuxRuntimeSnapshot& snapshot,
	const ParsedSelector& selector, TmuxTargetCode& code) noexcept
{
	const TmuxSessionView* found = nullptr;
	if (selector.prefix == '$') {
		TerminalSessionId id;
		if (!ParseId(selector.value, id)) {
			code = TmuxTargetCode::InvalidSyntax;
			return nullptr;
		}
		for (const auto& session : snapshot.sessions) if (session.id == id) {
			if (found) { code = TmuxTargetCode::Ambiguous; return nullptr; }
			found = &session;
		}
	} else {
		std::uint64_t index{};
		if (IsCanonicalDecimal(selector.value, index)) {
			for (const auto& session : snapshot.sessions) if (session.index == index) {
				if (found) { code = TmuxTargetCode::Ambiguous; return nullptr; }
				found = &session;
			}
		} else {
			for (const auto& session : snapshot.sessions) if (session.name == selector.value) {
				if (found) { code = TmuxTargetCode::Ambiguous; return nullptr; }
				found = &session;
			}
		}
	}
	code = found ? TmuxTargetCode::Succeeded : TmuxTargetCode::TargetMissing;
	return found;
}

[[nodiscard]] const TmuxWindowView* FindWindow(const TmuxSessionView& session,
	const ParsedSelector& selector, TmuxTargetCode& code) noexcept
{
	const TmuxWindowView* found = nullptr;
	if (selector.prefix == '@') {
		TerminalWindowId id;
		if (!ParseId(selector.value, id)) { code = TmuxTargetCode::InvalidSyntax; return nullptr; }
		for (const auto& window : session.windows) if (window.id == id) {
			if (found) { code = TmuxTargetCode::Ambiguous; return nullptr; }
			found = &window;
		}
	} else {
		std::uint64_t index{};
		if (IsCanonicalDecimal(selector.value, index)) {
			for (const auto& window : session.windows) if (window.index == index) {
				if (found) { code = TmuxTargetCode::Ambiguous; return nullptr; }
				found = &window;
			}
		} else {
			for (const auto& window : session.windows) if (window.name == selector.value) {
				if (found) { code = TmuxTargetCode::Ambiguous; return nullptr; }
				found = &window;
			}
		}
	}
	code = found ? TmuxTargetCode::Succeeded : TmuxTargetCode::TargetMissing;
	return found;
}

[[nodiscard]] const TmuxPaneView* FindPane(const TmuxWindowView& window,
	const ParsedSelector& selector, TmuxTargetCode& code) noexcept
{
	if (selector.prefix == '%') {
		TerminalPaneId id;
		if (!ParseId(selector.value, id)) { code = TmuxTargetCode::InvalidSyntax; return nullptr; }
		const auto found = std::find_if(window.panes.begin(), window.panes.end(),
			[id](const auto& pane) { return pane.id == id; });
		code = found == window.panes.end() ? TmuxTargetCode::TargetMissing : TmuxTargetCode::Succeeded;
		return found == window.panes.end() ? nullptr : &*found;
	}
	std::uint64_t index{};
	if (!IsCanonicalDecimal(selector.value, index)) {
		code = TmuxTargetCode::TargetMissing;
		return nullptr;
	}
	const TmuxPaneView* found = nullptr;
	for (const auto& pane : window.panes) if (pane.index == index) {
		if (found) { code = TmuxTargetCode::Ambiguous; return nullptr; }
		found = &pane;
	}
	code = found ? TmuxTargetCode::Succeeded : TmuxTargetCode::TargetMissing;
	return found;
}

[[nodiscard]] bool SplitTarget(std::string_view text, std::string_view& session,
	std::string_view& window, std::string_view& pane, bool& hasPane) noexcept
{
	const auto colon = text.find(':');
	if (colon == std::string_view::npos) {
		// Like tmux's cmd-find, "window.pane" needs no session part.
		session = {};
		const auto dot = text.find('.');
		if (dot == std::string_view::npos) {
			window = text;
			pane = {};
			hasPane = false;
			return true;
		}
		if (text.find('.', dot + 1) != std::string_view::npos) return false;
		window = text.substr(0, dot);
		pane = text.substr(dot + 1);
		hasPane = true;
		return !window.empty() && !pane.empty();
	}
	if (text.find(':', colon + 1) != std::string_view::npos) return false;
	session = text.substr(0, colon);
	const auto windowAndPane = text.substr(colon + 1);
	const auto dot = windowAndPane.find('.');
	if (dot == std::string_view::npos) {
		window = windowAndPane;
		pane = {};
		hasPane = false;
	} else {
		if (windowAndPane.find('.', dot + 1) != std::string_view::npos) return false;
		window = windowAndPane.substr(0, dot);
		pane = windowAndPane.substr(dot + 1);
		hasPane = true;
	}
	return !window.empty() && (!hasPane || !pane.empty());
}

[[nodiscard]] TmuxTargetResult MakeResult(const TmuxRuntimeSnapshot& snapshot,
	TmuxTargetKind kind, const TmuxSessionView& session, const TmuxWindowView& window,
	const TmuxPaneView* pane, bool stable)
{
	auto coordinate = pane ? pane->coordinate : TerminalTargetCoordinate{};
	coordinate.sessionId = session.id;
	coordinate.windowId = window.id;
	if (pane) {
		coordinate.paneId = pane->id;
		coordinate.instanceId = pane->instanceId;
	}
	return { TmuxTargetCode::Succeeded, { kind, snapshot.revision, session.id, window.id,
		pane ? pane->id : TerminalPaneId{}, std::move(coordinate), stable }, {} };
}

} // namespace

TmuxTargetResult TmuxTargetResolver::Resolve(const TmuxRuntimeSnapshot& snapshot,
	const TmuxTargetKind kind, const std::optional<std::string_view> selector,
	const TmuxCallerContext& caller) noexcept
{
	return platform::foundation::CallbackBoundary::Invoke([&]() -> TmuxTargetResult {
		if (snapshot.sessions.empty()) return Error(TmuxTargetCode::TargetMissing, "target-missing");
		const auto text = selector.value_or(std::string_view{});
		std::string_view sessionText;
		std::string_view windowText;
		std::string_view paneText;
		bool hasPane = false;
		if (selector && !SplitTarget(text, sessionText, windowText, paneText, hasPane)) {
			return Error(TmuxTargetCode::InvalidSyntax, "invalid-target");
		}
		// The caller's pane is a stable identity: re-resolving it after a
		// topology change yields the same target or none, never a different one.
		const auto current = FindCurrent(snapshot, caller);
		const bool fromCaller = current.pane != nullptr;
		const TmuxSessionView* session = nullptr;
		TmuxTargetCode code = TmuxTargetCode::Succeeded;
		bool stable = false;
		if (selector && !sessionText.empty()) {
			const auto parsed = ParseSelector(sessionText);
			if (!parsed) return Error(TmuxTargetCode::InvalidSyntax, "invalid-session-target");
			session = FindSession(snapshot, *parsed, code);
			stable = parsed->stable;
			if (!session) return Error(code, code == TmuxTargetCode::Ambiguous ? "ambiguous-target" : "target-missing");
		} else {
			session = current.session;
			if (!session) return Error(TmuxTargetCode::TargetMissing, "target-missing");
		}

		if (kind == TmuxTargetKind::Session) {
			if (selector && (text.find(':') != std::string_view::npos || text.find('.') != std::string_view::npos)) {
				return Error(TmuxTargetCode::InvalidSyntax, "invalid-session-target");
			}
			if (!selector) stable = fromCaller;
			if (selector && sessionText.empty()) {
				const auto parsed = ParseSelector(text);
				if (!parsed) return Error(TmuxTargetCode::InvalidSyntax, "invalid-session-target");
				session = FindSession(snapshot, *parsed, code);
				stable = parsed->stable;
				if (!session) return Error(code, code == TmuxTargetCode::Ambiguous ? "ambiguous-target" : "target-missing");
			}
			TerminalTargetCoordinate coordinate;
			coordinate.sessionId = session->id;
			return { TmuxTargetCode::Succeeded, { kind, snapshot.revision, session->id,
				{}, {}, std::move(coordinate), stable }, {} };
		}
		if (kind == TmuxTargetKind::Pane && sessionText.empty() && !hasPane && !text.empty() && text.front() != '@' && text.front() != '%') {
			const auto paneSelector = ParseSelector(text);
			if (!paneSelector) return Error(TmuxTargetCode::InvalidSyntax, "invalid-pane-target");
			const auto* currentWindow = CurrentWindowOf(*session, current);
			if (!currentWindow) return Error(TmuxTargetCode::TargetMissing, "target-missing");
			TmuxTargetCode paneCode;
			const auto pane = FindPane(*currentWindow, *paneSelector, paneCode);
			if (!pane) return Error(paneCode, paneCode == TmuxTargetCode::Ambiguous ? "ambiguous-target" : "target-missing");
			return MakeResult(snapshot, kind, *session, *currentWindow, pane, false);
		}
		if (selector && sessionText.empty() && !hasPane && !text.empty() && text.front() == '$'
			&& (kind == TmuxTargetKind::Window || kind == TmuxTargetKind::Pane)) {
			const auto sessionSelector = ParseSelector(text);
			if (!sessionSelector) return Error(TmuxTargetCode::InvalidSyntax, "invalid-session-target");
			TmuxTargetCode sessionCode;
			session = FindSession(snapshot, *sessionSelector, sessionCode);
			if (!session) return Error(sessionCode, sessionCode == TmuxTargetCode::Ambiguous ? "ambiguous-target" : "target-missing");
			const auto activeWindow = std::find_if(session->windows.begin(), session->windows.end(),
				[](const auto& item) { return item.active; });
			if (activeWindow == session->windows.end()) return Error(TmuxTargetCode::TargetMissing, "target-missing");
			if (kind == TmuxTargetKind::Window) return MakeResult(snapshot, kind, *session, *activeWindow, nullptr, sessionSelector->stable);
			const auto activePane = std::find_if(activeWindow->panes.begin(), activeWindow->panes.end(),
				[](const auto& item) { return item.active; });
			if (activePane == activeWindow->panes.end()) return Error(TmuxTargetCode::TargetMissing, "target-missing");
			return MakeResult(snapshot, kind, *session, *activeWindow, &*activePane, sessionSelector->stable);
		}

		if (!selector) {
			if (session->windows.empty() || (!fromCaller && !session->active)) {
				return Error(TmuxTargetCode::TargetMissing, "target-missing");
			}
			const auto* currentWindow = CurrentWindowOf(*session, current);
			if (!currentWindow) return Error(TmuxTargetCode::TargetMissing, "target-missing");
			if (kind == TmuxTargetKind::Window) return MakeResult(snapshot, kind, *session, *currentWindow, nullptr, fromCaller);
			const auto* currentPane = fromCaller ? current.pane : ActivePaneOf(*currentWindow);
			if (!currentPane) return Error(TmuxTargetCode::TargetMissing, "target-missing");
			return MakeResult(snapshot, kind, *session, *currentWindow, currentPane, fromCaller);
		}

		if (sessionText.empty()) session = current.session;
		if (!session) return Error(TmuxTargetCode::TargetMissing, "target-missing");
		if (kind == TmuxTargetKind::Pane && sessionText.empty() && !hasPane && !text.empty() && text.front() == '%') {
			for (const auto& candidateSession : snapshot.sessions) {
				for (const auto& candidateWindow : candidateSession.windows) {
					const auto paneSelector = ParseSelector(text);
					if (!paneSelector) return Error(TmuxTargetCode::InvalidSyntax, "invalid-pane-target");
					TmuxTargetCode paneCode;
					const auto candidate = FindPane(candidateWindow, *paneSelector, paneCode);
					if (candidate) return MakeResult(snapshot, kind, candidateSession, candidateWindow, candidate, true);
				}
			}
			return Error(TmuxTargetCode::TargetMissing, "target-missing");
		}
		if (windowText.empty()) return Error(TmuxTargetCode::InvalidSyntax, "missing-window-target");
		const auto windowSelector = ParseSelector(windowText);
		if (!windowSelector || windowSelector->prefix == '%' || windowSelector->prefix == '$') {
			return Error(TmuxTargetCode::InvalidSyntax, "invalid-window-target");
		}
		TmuxTargetCode windowCode = TmuxTargetCode::TargetMissing;
		const TmuxWindowView* window = nullptr;
		if (sessionText.empty() && windowSelector->prefix == '@') {
			// A window ID names one window in every session, as %N names one
			// pane; only an explicit session part narrows it.
			for (const auto& candidateSession : snapshot.sessions) {
				TmuxTargetCode candidateCode;
				const auto candidate = FindWindow(candidateSession, *windowSelector, candidateCode);
				if (!candidate) continue;
				if (window) return Error(TmuxTargetCode::Ambiguous, "ambiguous-target");
				window = candidate;
				session = &candidateSession;
				windowCode = TmuxTargetCode::Succeeded;
			}
			stable = true;
		} else {
			window = FindWindow(*session, *windowSelector, windowCode);
			stable = stable && windowSelector->stable;
		}
		if (!window) return Error(windowCode, windowCode == TmuxTargetCode::Ambiguous ? "ambiguous-target" : "target-missing");
		if (kind == TmuxTargetKind::Window || !hasPane) {
			if (kind == TmuxTargetKind::Pane) {
				const auto activePane = std::find_if(window->panes.begin(), window->panes.end(), [](const auto& item) { return item.active; });
				if (activePane == window->panes.end()) return Error(TmuxTargetCode::TargetMissing, "target-missing");
				return MakeResult(snapshot, kind, *session, *window, &*activePane, stable);
			}
			return MakeResult(snapshot, kind, *session, *window, nullptr, stable);
		}
		const auto paneSelector = ParseSelector(paneText);
		if (!paneSelector || paneSelector->prefix == '$' || paneSelector->prefix == '@') {
			return Error(TmuxTargetCode::InvalidSyntax, "invalid-pane-target");
		}
		TmuxTargetCode paneCode;
		const auto pane = FindPane(*window, *paneSelector, paneCode);
		if (!pane) return Error(paneCode, paneCode == TmuxTargetCode::Ambiguous ? "ambiguous-target" : "target-missing");
		return MakeResult(snapshot, kind, *session, *window, pane, stable && paneSelector->stable);
	}, [&]() -> TmuxTargetResult {
		return Error(TmuxTargetCode::InvalidSyntax, "internal-error");
	});
}

} // namespace terminal::tmux
