/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "terminal/input/TerminalInput.h"

#include <Windows.h>

namespace terminal {

//! Selection and clipboard commands belong to the focused viewport.
//! Encoding a programmatic input batch must never resolve these shortcuts.
enum class TerminalShortcutAction : std::uint8_t {
	None,
	Copy,
	CopyAndClearSelection,
	Paste,
	SendInterrupt,
};

enum class TerminalRightClickAction : std::uint8_t {
	SendToApplication,
	CopySelection,
	PasteClipboard,
};

//! Whether the terminal must claim this key as text input before the host resolves
//! its keybindings.
//! @param event            the key event to classify
//! @param mapsToCharacter  whether the key produces a character in the current layout
//!                         (on Win32, `MapVirtualKey(vk, MAPVK_VK_TO_CHAR)` is nonzero)
[[nodiscard]] inline bool TerminalKeyNeedsTextDelivery( const TerminalKeyEvent& event, bool mapsToCharacter ) noexcept
{
	if( !event.keyDown || !mapsToCharacter ) return false;
	// Ctrl and Alt combinations belong to the control-sequence side: EncodeTerminalKey
	// and the Alt-printable path own them earlier. This claims plain text input and
	// Shift only.
	return !event.control && !event.alt;
}

[[nodiscard]] inline TerminalShortcutAction ResolveTerminalShortcut( const TerminalKeyEvent& event, bool hasSelection ) noexcept
{
	if( event.virtualKey == VK_INSERT && event.shift && !event.alt ) return TerminalShortcutAction::Paste;
	if( !event.control || event.alt ) return TerminalShortcutAction::None;
	if( event.virtualKey == 'C' ) {
		// VS Code binds Ctrl+Shift+C to copySelection and, on Windows, Ctrl+C to
		// copyAndClearSelection, so a second Ctrl+C reaches the shell as SIGINT.
		if( event.shift ) return TerminalShortcutAction::Copy;
		if( hasSelection ) return TerminalShortcutAction::CopyAndClearSelection;
		return TerminalShortcutAction::SendInterrupt;
	}
	if( event.virtualKey == VK_INSERT ) return TerminalShortcutAction::Copy;
	if( event.virtualKey == 'V' ) return TerminalShortcutAction::Paste;
	return TerminalShortcutAction::None;
}

[[nodiscard]] inline TerminalRightClickAction ResolveTerminalRightClick( bool hasSelection, bool mouseReporting, bool shift ) noexcept
{
	if( mouseReporting && !shift ) return TerminalRightClickAction::SendToApplication;
	return hasSelection ? TerminalRightClickAction::CopySelection : TerminalRightClickAction::PasteClipboard;
}

} // namespace terminal
