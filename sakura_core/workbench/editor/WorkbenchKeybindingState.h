/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include "workbench/editor/EditorCommandIds.h"

#include <cstdint>
#include <string_view>
#include <tuple>

namespace workbench::editor {

//! Modifier state sampled for one native key-down message.
//!
//! The native adapter samples Win32 keyboard state, but this value deliberately
//! has no Win32 dependency so the complete chord/shortcut contract is testable
//! without an HWND.
struct WorkbenchKeyModifiers {
	const bool control{};
	const bool alt = false;
	const bool shift = false;

	[[nodiscard]] constexpr bool operator==(const WorkbenchKeyModifiers& other) const noexcept
	{
		return std::tie(control, alt, shift) == std::tie(other.control, other.alt, other.shift);
	}

	// Shortcuts require an exact modifier set. An Alt combination must
	// remain available to the keyboard layout or the focused control.
	[[nodiscard]] constexpr bool IsControlOnly() const noexcept
	{
		return *this == WorkbenchKeyModifiers{ .control = true };
	}

	[[nodiscard]] constexpr bool IsControlShiftOnly() const noexcept
	{
		return *this == WorkbenchKeyModifiers{ .control = true, .shift = true };
	}

	[[nodiscard]] constexpr bool IsUnmodified() const noexcept
	{
		return *this == WorkbenchKeyModifiers{};
	}
};

//! Focus facts sampled with the same key-down, named after the VS Code context
//! keys they stand for. Both values are fixed for the duration of this key-down.
struct WorkbenchKeyFocusContext {
	//! `terminalFocus`: a terminal instance, not merely its tabs list, owns the
	//! keyboard focus.
	const bool terminalFocus = false;
	const std::string_view debugState = "inactive";
	const bool editorTextFocus = false;
};

//! The action selected by the pending Ctrl+K chord.
enum class ECtrlKChordAction : std::uint8_t {
	None,
	OpenFolder,
	SaveAll,
	CloseFolder,
	MarkdownShowPreviewToSide,
};

//! How a pending Ctrl+K chord handles its next key-down message.
enum class ECtrlKChordKeyDecision : std::uint8_t {
	//! Modifier-only key-down; preserve the chord and let the native loop continue.
	PassThrough,
	//! A second stroke selected one stable workbench command.
	Execute,
	//! Ctrl+K re-started the chord and renews its adapter-owned timeout.
	Restart,
	//! A non-matching second stroke cleared the chord and must not reach legacy input.
	CancelAndConsume,
};

struct CtrlKChordKeyResult {
	const ECtrlKChordKeyDecision decision = ECtrlKChordKeyDecision::PassThrough;
	const ECtrlKChordAction action = ECtrlKChordAction::None;

	[[nodiscard]] constexpr std::string_view CommandId() const noexcept
	{
		switch (action) {
		case ECtrlKChordAction::OpenFolder: return command_ids::OpenFolder;
		case ECtrlKChordAction::SaveAll: return command_ids::SaveAll;
		case ECtrlKChordAction::CloseFolder: return command_ids::CloseFolder;
		case ECtrlKChordAction::MarkdownShowPreviewToSide: return command_ids::MarkdownShowPreviewToSide;
		case ECtrlKChordAction::None: break;
		}
		return {};
	}
};

//! HWND-free state machine for VS Code's Windows Ctrl+K chords.
//!
//! The adapter owns native timer/message handling. This class owns only the
//! bounded logical state and maps second strokes to stable command IDs.
class CtrlKChordState final
{
public:
	//! VS Code's default key-chord inactivity deadline is five seconds.
	static constexpr std::uint64_t TimeoutMs = 5000;
	using FocusToken = std::uintptr_t;

	[[nodiscard]] static constexpr bool IsModifierOnlyVirtualKey(std::uint32_t virtualKey) noexcept
	{
		switch (virtualKey) {
		case 0x10: // VK_SHIFT
		case 0x11: // VK_CONTROL
		case 0x12: // VK_MENU
		case 0x5B: // VK_LWIN
		case 0x5C: // VK_RWIN
		case 0xA0: // VK_LSHIFT
		case 0xA1: // VK_RSHIFT
		case 0xA2: // VK_LCONTROL
		case 0xA3: // VK_RCONTROL
		case 0xA4: // VK_LMENU
		case 0xA5: // VK_RMENU
			return true;
		default:
			return false;
		}
	}

	void Begin(std::uint64_t now, FocusToken focusToken = 0) noexcept
	{
		m_pending = true;
		m_startedAt = now;
		m_focusToken = focusToken;
	}

	[[nodiscard]] bool ExpireIfNeeded(std::uint64_t now) noexcept
	{
		if (!m_pending || now - m_startedAt < TimeoutMs) return false;
		Clear();
		return true;
	}

	[[nodiscard]] bool CancelIfFocusChanged(FocusToken focusToken) noexcept
	{
		if (!m_pending || m_focusToken == focusToken) return false;
		Clear();
		return true;
	}

	//! Resolves one key-down while a Ctrl+K chord is pending.
	[[nodiscard]] CtrlKChordKeyResult AdvancePendingKeyDown(
		std::uint32_t virtualKey, WorkbenchKeyModifiers modifiers) noexcept
	{
		if (!m_pending || IsModifierOnlyVirtualKey(virtualKey)) {
			return {};
		}
		if (virtualKey == static_cast<std::uint32_t>('K') && modifiers.IsControlOnly()) {
			return { ECtrlKChordKeyDecision::Restart, ECtrlKChordAction::None };
		}
		if (virtualKey == static_cast<std::uint32_t>('O') && modifiers.IsControlOnly()) {
			Clear();
			return { ECtrlKChordKeyDecision::Execute, ECtrlKChordAction::OpenFolder };
		}
		if (virtualKey == static_cast<std::uint32_t>('S') && modifiers.IsUnmodified()) {
			Clear();
			return { ECtrlKChordKeyDecision::Execute, ECtrlKChordAction::SaveAll };
		}
		if (virtualKey == static_cast<std::uint32_t>('F') && modifiers.IsUnmodified()) {
			Clear();
			return { ECtrlKChordKeyDecision::Execute, ECtrlKChordAction::CloseFolder };
		}
		if (virtualKey == static_cast<std::uint32_t>('V') && modifiers.IsUnmodified()) {
			Clear();
			return { ECtrlKChordKeyDecision::Execute, ECtrlKChordAction::MarkdownShowPreviewToSide };
		}
		Clear();
		return { ECtrlKChordKeyDecision::CancelAndConsume, ECtrlKChordAction::None };
	}

	void Clear() noexcept
	{
		m_pending = false;
		m_startedAt = 0;
		m_focusToken = 0;
	}

	[[nodiscard]] bool IsPending() const noexcept { return m_pending; }
	[[nodiscard]] std::uint64_t StartedAt() const noexcept { return m_startedAt; }

private:
	bool m_pending = false;
	std::uint64_t m_startedAt = 0;
	FocusToken m_focusToken = 0;
};

//! Result of a key-down translated by the production keybinding model.
enum class EWorkbenchKeyInputDecision : std::uint8_t {
	PassThrough,
	BeginOrRestartChordAndConsume,
	ExecuteStableCommandAndConsume,
	CancelChordAndConsume,
};

struct WorkbenchKeyInputResult {
	const EWorkbenchKeyInputDecision decision = EWorkbenchKeyInputDecision::PassThrough;
	const std::string_view commandId;
};

//! Pure input mapper for the File-menu bindings owned by the native adapter.
//!
//! `isCommandAvailable` is supplied by the registry-owning adapter. Therefore
//! this type has no registry or HWND dependency, while only registered stable
//! commands consume an otherwise legacy accelerator.
class WorkbenchKeybindingState final
{
public:
	using FocusToken = CtrlKChordState::FocusToken;

	[[nodiscard]] bool IsChordPending() const noexcept { return m_ctrlKChord.IsPending(); }
	[[nodiscard]] bool ExpireIfNeeded(std::uint64_t now) noexcept { return m_ctrlKChord.ExpireIfNeeded(now); }
	[[nodiscard]] bool CancelIfFocusChanged(FocusToken focusToken) noexcept
	{
		return m_ctrlKChord.CancelIfFocusChanged(focusToken);
	}
	void Clear() noexcept { m_ctrlKChord.Clear(); }

	template <class IsCommandAvailable>
	[[nodiscard]] WorkbenchKeyInputResult HandleKeyDown(std::uint32_t virtualKey,
		WorkbenchKeyModifiers modifiers, std::uint64_t now, FocusToken focusToken,
		const WorkbenchKeyFocusContext& focus, IsCommandAvailable&& isCommandAvailable) noexcept
	{
		if (m_ctrlKChord.IsPending()) {
			const auto chord = m_ctrlKChord.AdvancePendingKeyDown(virtualKey, modifiers);
			switch (chord.decision) {
			case ECtrlKChordKeyDecision::PassThrough:
				return {};
			case ECtrlKChordKeyDecision::Restart:
				m_ctrlKChord.Begin(now, focusToken);
				return { EWorkbenchKeyInputDecision::BeginOrRestartChordAndConsume, {} };
			case ECtrlKChordKeyDecision::Execute:
				if (const auto commandId = chord.CommandId(); !commandId.empty() && isCommandAvailable(commandId)) {
					return { EWorkbenchKeyInputDecision::ExecuteStableCommandAndConsume, commandId };
				}
				return { EWorkbenchKeyInputDecision::CancelChordAndConsume, {} };
			case ECtrlKChordKeyDecision::CancelAndConsume:
				return { EWorkbenchKeyInputDecision::CancelChordAndConsume, {} };
			}
		}

		if (virtualKey == static_cast<std::uint32_t>('K') && modifiers.IsControlOnly()) {
			if (!isCommandAvailable(command_ids::OpenFolder)
				&& !isCommandAvailable(command_ids::MarkdownShowPreviewToSide)) return {};
			m_ctrlKChord.Begin(now, focusToken);
			return { EWorkbenchKeyInputDecision::BeginOrRestartChordAndConsume, {} };
		}
		if (const auto commandId = DirectCommandId(virtualKey, modifiers, focus);
			!commandId.empty() && isCommandAvailable(commandId)) {
			return { EWorkbenchKeyInputDecision::ExecuteStableCommandAndConsume, commandId };
		}
		return {};
	}

	[[nodiscard]] static constexpr std::string_view DirectCommandId(std::uint32_t virtualKey,
		WorkbenchKeyModifiers modifiers, const WorkbenchKeyFocusContext& focus = {}) noexcept
	{
		// The debug lifecycle commands belong to VS Code's default
		// terminal.integrated.commandsToSkipShell. F5 depends on the session state.
		if (virtualKey == 0x74) { // VK_F5
			if (modifiers.IsUnmodified()) {
				if (focus.debugState == "inactive") return command_ids::DebugStart;
				if (focus.debugState == "stopped") return command_ids::DebugContinue;
			} else if (focus.debugState == "initializing" || focus.debugState == "running"
				|| focus.debugState == "stopped") {
				if (modifiers.IsControlShiftOnly()) return command_ids::DebugRestart;
				if (modifiers == WorkbenchKeyModifiers{ .shift = true }) return command_ids::DebugStop;
			}
		}
		// Other direct keys remain shell-owned, including Ctrl+Shift+V for paste.
		if (focus.terminalFocus) return {};
		if (virtualKey == 0x78 && modifiers.IsUnmodified() && focus.editorTextFocus) { // VK_F9
			return command_ids::ToggleBreakpoint;
		}
		if (modifiers.IsControlShiftOnly()) {
			switch (virtualKey) {
			case 'D': return command_ids::ShowDebug;
			case 'Y': return command_ids::ToggleDebugConsole;
			case 'V': return command_ids::MarkdownTogglePreview;
			case 'X': return command_ids::ShowExtensions;
			default: return {};
			}
		}
		if (!modifiers.IsControlOnly()) return {};
		switch (virtualKey) {
		case 'R': return command_ids::OpenRecent;
		case 'W': return command_ids::CloseActiveEditor;
		default: return {};
		}
	}

private:
	CtrlKChordState m_ctrlKChord;
};

} // namespace workbench::editor
