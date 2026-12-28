/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "terminal/tmux/TmuxArgumentParser.h"

#include <algorithm>
#include <array>
#include <limits>
#include <new>
#include <stdexcept>
#include <utility>

namespace terminal::tmux {
namespace {

struct CommandName final {
	const std::string_view name;
	const TmuxCommandKind kind;
	const std::string_view canonical;
};

constexpr std::array kCommandNames{
	CommandName{ "list-panes", TmuxCommandKind::ListPanes, "list-panes" },
	CommandName{ "lsp", TmuxCommandKind::ListPanes, "list-panes" },
	CommandName{ "send-keys", TmuxCommandKind::SendKeys, "send-keys" },
	CommandName{ "send", TmuxCommandKind::SendKeys, "send-keys" },
	CommandName{ "capture-pane", TmuxCommandKind::CapturePane, "capture-pane" },
	CommandName{ "capturep", TmuxCommandKind::CapturePane, "capture-pane" },
	CommandName{ "display-message", TmuxCommandKind::DisplayMessage, "display-message" },
	CommandName{ "display", TmuxCommandKind::DisplayMessage, "display-message" },
	CommandName{ "list-sessions", TmuxCommandKind::ListSessions, "list-sessions" },
	CommandName{ "ls", TmuxCommandKind::ListSessions, "list-sessions" },
	CommandName{ "list-windows", TmuxCommandKind::ListWindows, "list-windows" },
	CommandName{ "lsw", TmuxCommandKind::ListWindows, "list-windows" },
	CommandName{ "new-session", TmuxCommandKind::NewSession, "new-session" },
	CommandName{ "new", TmuxCommandKind::NewSession, "new-session" },
	CommandName{ "new-window", TmuxCommandKind::NewWindow, "new-window" },
	CommandName{ "neww", TmuxCommandKind::NewWindow, "new-window" },
	CommandName{ "split-window", TmuxCommandKind::SplitWindow, "split-window" },
	CommandName{ "splitw", TmuxCommandKind::SplitWindow, "split-window" },
	CommandName{ "select-window", TmuxCommandKind::SelectWindow, "select-window" },
	CommandName{ "selectw", TmuxCommandKind::SelectWindow, "select-window" },
	CommandName{ "select-pane", TmuxCommandKind::SelectPane, "select-pane" },
	CommandName{ "selectp", TmuxCommandKind::SelectPane, "select-pane" },
	CommandName{ "has-session", TmuxCommandKind::HasSession, "has-session" },
	CommandName{ "has", TmuxCommandKind::HasSession, "has-session" },
	CommandName{ "kill-pane", TmuxCommandKind::KillPane, "kill-pane" },
	CommandName{ "killp", TmuxCommandKind::KillPane, "kill-pane" },
	CommandName{ "kill-window", TmuxCommandKind::KillWindow, "kill-window" },
	CommandName{ "killw", TmuxCommandKind::KillWindow, "kill-window" },
	CommandName{ "kill-session", TmuxCommandKind::KillSession, "kill-session" },
	CommandName{ "wait-for", TmuxCommandKind::WaitFor, "wait-for" },
	CommandName{ "wait", TmuxCommandKind::WaitFor, "wait-for" },
};

[[nodiscard]] bool IsControlFree(std::string_view value) noexcept
{
	return std::none_of(value.begin(), value.end(), [](char ch) noexcept {
		const auto byte = static_cast<unsigned char>(ch);
		return byte < 0x20 || byte == 0x7f;
	});
}

template<std::size_t N>
[[nodiscard]] TmuxParseResult Error(TmuxParseCode code, const char (&diagnostic)[N]) noexcept
{
	return { code, std::string_view(diagnostic, N - 1) };
}

[[nodiscard]] bool IsOption(std::string_view token) noexcept
{
	return token.size() > 1 && token.front() == '-' && token != "-";
}

[[nodiscard]] bool ReadOptionValue(const std::vector<std::string>& argv, std::size_t& index,
	std::string_view token, std::string_view shortName, std::optional<std::string>& value)
{
	if (token == shortName) {
		if (++index >= argv.size()) return false;
		value = argv[index];
		return IsControlFree(*value);
	}
	if (token.size() > shortName.size() && token.substr(0, shortName.size()) == shortName) {
		value = std::string(token.substr(shortName.size()));
		return IsControlFree(*value);
	}
	return false;
}

[[nodiscard]] bool ReadOptionValue(const std::vector<std::string>& argv, std::size_t& index,
	std::string_view token, std::string_view shortName, std::optional<std::string>& value,
	bool& matched)
{
	if (token == shortName || (token.size() > shortName.size() && token.substr(0, shortName.size()) == shortName)) {
		matched = true;
		return ReadOptionValue(argv, index, token, shortName, value);
	}
	return true;
}

[[nodiscard]] bool SetFlag(std::string_view token, std::string_view shortName, bool& value) noexcept
{
	if (token == shortName) {
		value = true;
		return true;
	}
	return false;
}

} // namespace

bool TmuxCommand::SetClusterFlags(std::string_view token, std::string_view allowed) noexcept
{
	if (token.size() < 3 || token.front() != '-' || token[1] == '-') return false;
	for (const auto ch : token.substr(1)) {
		if (allowed.find(ch) == std::string_view::npos) return false;
		switch (ch) {
		case 'a': m_all = true; break;
		case 'd': m_detached = true; break;
		case 'h': m_horizontal = true; break;
		case 'v': m_vertical = true; break;
		case 'j': m_joinWrapped = true; break;
		case 'J': m_joinWrapped = true; break;
		case 'l': m_literal = true; break;
		case 'p': m_print = true; break;
		case 'P': m_printResult = true; break;
		case 's': m_sessionsOnly = true; break;
		case 'S': m_signal = true; break;
		case 'L': m_lock = true; break;
		case 'U': m_unlock = true; break;
		default: return false;
		}
	}
	return true;
}

TmuxParseResult TmuxCommand::ParseCommandOptions(const std::vector<std::string>& argv)
{
	const auto kind = m_kind;
	bool operandsOnly = false;
	for (std::size_t index = 1; index < argv.size(); ++index) {
		const auto& token = argv[index];
		if (!IsControlFree(token)) return Error(TmuxParseCode::InvalidUsage, "invalid-argument");
		if (operandsOnly || !IsOption(token)) {
			if (token == ";") return Error(TmuxParseCode::UnsupportedSurface, "command-list-unsupported");
			m_operands.push_back(token);
			continue;
		}
		if (token == "--") {
			operandsOnly = true;
			continue;
		}
		if (token == ";") return Error(TmuxParseCode::UnsupportedSurface, "command-list-unsupported");

		bool matched = false;
		switch (kind) {
		case TmuxCommandKind::ListPanes:
		case TmuxCommandKind::ListSessions:
		case TmuxCommandKind::ListWindows:
			if (kind == TmuxCommandKind::ListPanes && SetClusterFlags(token, "as")) break;
			if (kind == TmuxCommandKind::ListWindows && SetClusterFlags(token, "a")) break;
			if (ReadOptionValue(argv, index, token, "-F", m_format, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-format");
			if (ReadOptionValue(argv, index, token, "-f", m_filter, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-filter");
			if (kind != TmuxCommandKind::ListSessions
				&& ReadOptionValue(argv, index, token, "-t", m_target, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-target");
			if (kind == TmuxCommandKind::ListWindows && SetFlag(token, "-a", m_all)) break;
			if (kind == TmuxCommandKind::ListPanes && SetFlag(token, "-a", m_all)) break;
			if (kind == TmuxCommandKind::ListPanes && SetFlag(token, "-s", m_sessionsOnly)) break;
			return Error(TmuxParseCode::UnsupportedSurface, "unsupported-option");

		case TmuxCommandKind::SendKeys:
			if (ReadOptionValue(argv, index, token, "-t", m_target, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-target");
			if (ReadOptionValue(argv, index, token, "-N", m_length, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-repeat");
			if (SetFlag(token, "-l", m_literal)) break;
			if (SetClusterFlags(token, "l")) break;
			return Error(TmuxParseCode::UnsupportedSurface, "unsupported-option");

		case TmuxCommandKind::CapturePane:
			if (SetClusterFlags(token, "pJ")) break;
			if (SetFlag(token, "-p", m_print)) break;
			if (SetFlag(token, "-J", m_joinWrapped)) break;
			if (ReadOptionValue(argv, index, token, "-t", m_target, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-target");
			if (ReadOptionValue(argv, index, token, "-S", m_startLine, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-start");
			if (ReadOptionValue(argv, index, token, "-E", m_endLine, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-end");
			return Error(TmuxParseCode::UnsupportedSurface, "unsupported-option");

		case TmuxCommandKind::DisplayMessage:
			if (SetClusterFlags(token, "p")) break;
			if (SetFlag(token, "-p", m_print)) break;
			if (ReadOptionValue(argv, index, token, "-t", m_target, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-target");
			if (ReadOptionValue(argv, index, token, "-F", m_format, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-format");
			return Error(TmuxParseCode::UnsupportedSurface, "unsupported-option");

		case TmuxCommandKind::NewSession:
			if (SetClusterFlags(token, "d")) break;
			if (SetFlag(token, "-d", m_detached)) break;
			if (ReadOptionValue(argv, index, token, "-s", m_sessionName, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-session-name");
			if (ReadOptionValue(argv, index, token, "-c", m_directory, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-directory");
			return Error(TmuxParseCode::UnsupportedSurface, "unsupported-option");

		case TmuxCommandKind::NewWindow:
			if (SetClusterFlags(token, "dP")) break;
			if (SetFlag(token, "-d", m_detached)) break;
			if (SetFlag(token, "-P", m_printResult)) break;
			if (ReadOptionValue(argv, index, token, "-t", m_target, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-target");
			if (ReadOptionValue(argv, index, token, "-n", m_windowName, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-window-name");
			if (ReadOptionValue(argv, index, token, "-c", m_directory, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-directory");
			if (ReadOptionValue(argv, index, token, "-F", m_format, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-format");
			return Error(TmuxParseCode::UnsupportedSurface, "unsupported-option");

		case TmuxCommandKind::SplitWindow:
			if (SetClusterFlags(token, "hvdP")) break;
			if (SetFlag(token, "-h", m_horizontal)) break;
			if (SetFlag(token, "-v", m_vertical)) break;
			if (SetFlag(token, "-d", m_detached)) break;
			if (SetFlag(token, "-P", m_printResult)) break;
			if (ReadOptionValue(argv, index, token, "-t", m_target, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-target");
			if (ReadOptionValue(argv, index, token, "-c", m_directory, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-directory");
			if (ReadOptionValue(argv, index, token, "-l", m_length, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-length");
			if (ReadOptionValue(argv, index, token, "-p", m_percentage, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-percentage");
			if (ReadOptionValue(argv, index, token, "-F", m_format, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-format");
			return Error(TmuxParseCode::UnsupportedSurface, "unsupported-option");

		case TmuxCommandKind::SelectWindow:
		case TmuxCommandKind::SelectPane:
		case TmuxCommandKind::HasSession:
		case TmuxCommandKind::KillPane:
		case TmuxCommandKind::KillWindow:
		case TmuxCommandKind::KillSession:
			if (ReadOptionValue(argv, index, token, "-t", m_target, matched) && matched) break;
			if (matched) return Error(TmuxParseCode::InvalidUsage, "missing-target");
			return Error(TmuxParseCode::UnsupportedSurface, "unsupported-option");

		case TmuxCommandKind::WaitFor:
			if (SetClusterFlags(token, "SLU")) break;
			if (SetFlag(token, "-S", m_signal)) break;
			if (SetFlag(token, "-L", m_lock)) break;
			if (SetFlag(token, "-U", m_unlock)) break;
			return Error(TmuxParseCode::UnsupportedSurface, "unsupported-option");
		case TmuxCommandKind::Version:
			return Error(TmuxParseCode::UnsupportedSurface, "unsupported-option");
		}
	}
	if (m_signal && (m_lock || m_unlock) || m_lock && m_unlock) {
		return Error(TmuxParseCode::InvalidUsage, "conflicting-wait-operation");
	}
	if (m_kind == TmuxCommandKind::CapturePane && !m_print) {
		return Error(TmuxParseCode::UnsupportedSurface, "capture-print-required");
	}
	if (m_kind == TmuxCommandKind::DisplayMessage && !m_print) {
		return Error(TmuxParseCode::UnsupportedSurface, "display-print-required");
	}
	if (m_kind == TmuxCommandKind::NewSession && !m_detached) {
		return Error(TmuxParseCode::UnsupportedSurface, "attach-unsupported");
	}
	if (m_kind == TmuxCommandKind::SplitWindow && m_horizontal && m_vertical) {
		return Error(TmuxParseCode::InvalidUsage, "conflicting-orientation");
	}
	if (m_kind == TmuxCommandKind::SendKeys && m_length) {
		const auto& value = *m_length;
		if (value.empty() || value.size() > 3 || value.find_first_not_of("0123456789") != std::string::npos) {
			return Error(TmuxParseCode::InvalidUsage, "invalid-repeat");
		}
		std::uint16_t repeat{};
		const auto parsed = std::from_chars(value.data(), value.data() + value.size(), repeat);
		if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
			return Error(TmuxParseCode::InvalidUsage, "invalid-repeat");
		}
		m_repeatCount = repeat;
	}
	if (m_kind == TmuxCommandKind::WaitFor) {
		if (m_operands.size() != 1 || m_operands.front().empty()) {
			return Error(TmuxParseCode::InvalidUsage, "missing-channel");
		}
		m_channel = m_operands.front();
		m_operands.clear();
	}
	if (m_kind == TmuxCommandKind::SendKeys && !m_literal &&
		std::any_of(m_operands.begin(), m_operands.end(), [](const auto& operand) { return operand.empty(); })) {
		return Error(TmuxParseCode::InvalidUsage, "empty-key");
	}
	return { TmuxParseCode::Succeeded, {} };
}

TmuxParseResult ParseTmuxArguments(const std::vector<std::string>& argv, TmuxCommand& command) noexcept
{
	// Allocating helpers unwind to this boundary. A rejected option must not
	// expose an actionable prefix or retain operands from an earlier parse.
	command = {};
	try {
		if (argv.empty()) return Error(TmuxParseCode::InvalidUsage, "missing-command");
		TmuxCommand staged;
		if (argv.size() == 1 && argv.front() == "-V") {
			staged.m_kind = TmuxCommandKind::Version;
			staged.m_canonicalName = "-V";
			command = std::move(staged);
			return { TmuxParseCode::Succeeded, {} };
		}
		if (argv.front().empty() || argv.front().front() == '-') {
			return Error(TmuxParseCode::UnsupportedSurface, "unsupported-global-option");
		}
		const auto found = std::find_if(kCommandNames.begin(), kCommandNames.end(),
			[&argv](const auto& item) { return item.name == argv.front(); });
		if (found == kCommandNames.end()) return Error(TmuxParseCode::UnsupportedSurface, "unknown-command");
		staged.m_kind = found->kind;
		staged.m_canonicalName.assign(found->canonical.data(), found->canonical.size());
		const auto parsed = staged.ParseCommandOptions(argv);
		if (parsed.code == TmuxParseCode::Succeeded) command = std::move(staged);
		return parsed;
	} catch (const std::bad_alloc&) {
		return { TmuxParseCode::InvalidUsage, "internal-error" };
	} catch (const std::length_error&) {
		return { TmuxParseCode::InvalidUsage, "internal-error" };
	}
}

} // namespace terminal::tmux
