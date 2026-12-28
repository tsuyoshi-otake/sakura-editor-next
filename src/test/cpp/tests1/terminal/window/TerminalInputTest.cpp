/*! @file */
#include "pch.h"
#include "terminal/input/SakuraTerminalInputAdapter.h"
#include "terminal/model/TerminalModel.h"
#include "terminal/parser/TerminalParser.h"
#include "terminal/input/TerminalInput.h"
#include "terminal/presentation/TerminalInputPolicy.h"
#include "terminal/vendor/windows_terminal/sakura_compat/WindowsTerminalCompat.h"
#include "terminal/vendor/windows_terminal/src/terminal/input/terminalInput.hpp"

#include <Windows.h>

namespace {

// The adapter relies on the import's force-disable contract even across
// input mode resets. Verify it against a decoder that accepts the same mode.
TEST(TerminalInput, ForcedOffKittyProtocolPreservesLegacyEnterAcrossReset)
{
	using Input = Microsoft::Console::VirtualTerminal::TerminalInput;
	constexpr auto mode = Input::KittyKeyboardProtocolMode::Replace;
	constexpr auto flags = Input::KittyKeyboardProtocolFlags::ReportAllKeysAsEscapeCodes;
	INPUT_RECORD enter{};
	enter.EventType = KEY_EVENT;
	auto& key = enter.Event.KeyEvent;
	key.bKeyDown = TRUE;
	key.wRepeatCount = 1;
	key.wVirtualKeyCode = VK_RETURN;
	key.wVirtualScanCode = 0x1c;
	key.uChar.UnicodeChar = L'\r';

	Input control;
	control.SetKittyKeyboardProtocol(flags, mode);
	EXPECT_EQ(std::wstring(L"\x1b[13u"), control.HandleKey(enter));

	Input guarded;
	guarded.ForceDisableKittyKeyboardProtocol(true);
	guarded.SetKittyKeyboardProtocol(flags, mode);
	EXPECT_EQ(std::wstring(L"\r"), guarded.HandleKey(enter));
	guarded.ResetInputModes();
	guarded.SetKittyKeyboardProtocol(flags, mode);
	EXPECT_EQ(std::wstring(L"\r"), guarded.HandleKey(enter));
}

TEST(TerminalInput, EncodesSplitSurrogateTextAsUtf8)
{
	const std::wstring text = L"\u65e5\U0001f4bb";
	EXPECT_EQ(std::string("\xe6\x97\xa5\xf0\x9f\x92\xbb", 7), terminal::EncodeTerminalText(text));
}

TEST(TerminalInput, WrapsPasteOnlyWhenBracketedPasteIsEnabled)
{
	EXPECT_EQ("abc", terminal::EncodeTerminalPaste(L"abc", false));
	EXPECT_EQ("\x1b[200~abc\x1b[201~", terminal::EncodeTerminalPaste(L"abc", true));
}

TEST(TerminalInput, PasteNormalizesLineEndingsAndNeutralizesEscapeLikeXtermJs)
{
	// xterm.js prepareTextForTerminal: CRLF and LF both become one CR.
	EXPECT_EQ("a\rb\rc\rd", terminal::EncodeTerminalClipboardPaste(L"a\r\nb\nc\rd", false));
	// bracketTextForPaste: ESC inside the bracket is shown as U+241B, so pasted
	// text cannot close the bracket and inject keystrokes.
	EXPECT_EQ("\x1b[200~x\xe2\x90\x9b[201~y\x1b[201~", terminal::EncodeTerminalClipboardPaste(L"x\x1b[201~y", true));
	EXPECT_EQ(std::string("x\x1b", 2), terminal::EncodeTerminalClipboardPaste(L"x\x1b", false));
}

TEST(TerminalInput, EncodesNavigationModifiersAndControlKeys)
{
	EXPECT_EQ("\x1b[A", terminal::EncodeTerminalKey({ VK_UP }));
	EXPECT_EQ("\x1b[1;6D", terminal::EncodeTerminalKey({ VK_LEFT, true, true, false }));
	EXPECT_EQ(std::string("\x03", 1), terminal::EncodeTerminalKey({ 'C', false, true, false }));
	EXPECT_EQ(std::string("\x1b\x03", 2), terminal::EncodeTerminalKey({ 'C', false, true, true }));
}

TEST(TerminalInput, ClaimsPlainTextKeysBeforeTheHostKeybindingTable)
{
	// Space and Shift+Space are both terminal text input. The default key assignments
	// bind them to F_INDENT_SPACE / F_UNINDENT_SPACE, so unless the terminal claims
	// them here the accelerator takes the key and no WM_CHAR is produced.
	EXPECT_TRUE(terminal::TerminalKeyNeedsTextDelivery({ VK_SPACE }, true));
	EXPECT_TRUE(terminal::TerminalKeyNeedsTextDelivery({ VK_SPACE, true }, true));
	EXPECT_TRUE(terminal::TerminalKeyNeedsTextDelivery({ 'A' }, true));

	// Ctrl and Alt combinations belong to the control-sequence side, and a key with no
	// character is out of scope too.
	EXPECT_FALSE(terminal::TerminalKeyNeedsTextDelivery({ VK_SPACE, false, true, false }, true));
	EXPECT_FALSE(terminal::TerminalKeyNeedsTextDelivery({ VK_SPACE, false, false, true }, true));
	EXPECT_FALSE(terminal::TerminalKeyNeedsTextDelivery({ VK_APPS }, false));

	terminal::TerminalKeyEvent keyUp{ VK_SPACE };
	keyUp.keyDown = false;
	EXPECT_FALSE(terminal::TerminalKeyNeedsTextDelivery(keyUp, true));
}

TEST(TerminalInput, ResolvesTerminalClipboardAndInterruptShortcuts)
{
	// Windows VS Code: Ctrl+C is copyAndClearSelection, Ctrl+Shift+C copySelection.
	EXPECT_EQ(terminal::TerminalShortcutAction::CopyAndClearSelection,
		terminal::ResolveTerminalShortcut({ 'C', false, true, false }, true));
	EXPECT_EQ(terminal::TerminalShortcutAction::Copy,
		terminal::ResolveTerminalShortcut({ 'C', true, true, false }, true));
	EXPECT_EQ(terminal::TerminalShortcutAction::SendInterrupt,
		terminal::ResolveTerminalShortcut({ 'C', false, true, false }, false));
	EXPECT_EQ(terminal::TerminalShortcutAction::Copy,
		terminal::ResolveTerminalShortcut({ 'C', true, true, false }, false));
	EXPECT_EQ(terminal::TerminalShortcutAction::Paste,
		terminal::ResolveTerminalShortcut({ 'V', true, true, false }, false));
	EXPECT_EQ(terminal::TerminalShortcutAction::Paste,
		terminal::ResolveTerminalShortcut({ VK_INSERT, true, false, false }, false));
	EXPECT_EQ(terminal::TerminalShortcutAction::Copy,
		terminal::ResolveTerminalShortcut({ VK_INSERT, false, true, false }, true));
}

TEST(TerminalInput, ResolvesRightClickClipboardBehavior)
{
	EXPECT_EQ(terminal::TerminalRightClickAction::CopySelection,
		terminal::ResolveTerminalRightClick(true, false, false));
	EXPECT_EQ(terminal::TerminalRightClickAction::PasteClipboard,
		terminal::ResolveTerminalRightClick(false, false, false));
	EXPECT_EQ(terminal::TerminalRightClickAction::SendToApplication,
		terminal::ResolveTerminalRightClick(true, true, false));
	EXPECT_EQ(terminal::TerminalRightClickAction::CopySelection,
		terminal::ResolveTerminalRightClick(true, true, true));
	EXPECT_EQ(terminal::TerminalRightClickAction::PasteClipboard,
		terminal::ResolveTerminalRightClick(false, true, true));
}

TEST(TerminalInput, EncodesSgrMouseAndHonorsTrackingMode)
{
	terminal::TerminalModes modes;
	terminal::TerminalMouseEvent event{ terminal::TerminalMouseAction::Press, 0, 4, 2 };
	EXPECT_TRUE(terminal::EncodeTerminalMouse(event, modes).empty());
	modes.mouseButtonTracking = true;
	modes.mouseSgrEncoding = true;
	EXPECT_EQ("\x1b[<0;5;3M", terminal::EncodeTerminalMouse(event, modes));
	event.action = terminal::TerminalMouseAction::Release;
	EXPECT_EQ("\x1b[<3;5;3m", terminal::EncodeTerminalMouse(event, modes));
}

TEST(TerminalInput, AdapterSwitchesBetweenNormalAndApplicationCursorKeys)
{
	terminal::SakuraTerminalInputAdapter input;
	const terminal::TerminalKeyEvent up{ VK_UP };

	auto output = input.EncodeKey(up);
	ASSERT_TRUE(output.has_value());
	EXPECT_EQ("\x1b[A", *output);

	input.SetMode(1, true);
	output = input.EncodeKey(up);
	ASSERT_TRUE(output.has_value());
	EXPECT_EQ("\x1bOA", *output);

	input.SetMode(1, false);
	output = input.EncodeKey(up);
	ASSERT_TRUE(output.has_value());
	EXPECT_EQ("\x1b[A", *output);
}

TEST(TerminalInput, AdapterFocusModeDistinguishesUnhandledFromEncodedEvents)
{
	terminal::SakuraTerminalInputAdapter input;
	EXPECT_FALSE(input.EncodeFocus(true).has_value());

	input.SetMode(1004, true);
	auto focused = input.EncodeFocus(true);
	ASSERT_TRUE(focused.has_value());
	EXPECT_EQ("\x1b[I", *focused);
	auto unfocused = input.EncodeFocus(false);
	ASSERT_TRUE(unfocused.has_value());
	EXPECT_EQ("\x1b[O", *unfocused);

	input.SetMode(1004, false);
	EXPECT_FALSE(input.EncodeFocus(false).has_value());
}

TEST(TerminalInput, AdapterEncodesSgrMouseOnlyWhenTrackingAndSgrModesAreEnabled)
{
	terminal::SakuraTerminalInputAdapter input;
	terminal::TerminalMouseEvent event{ terminal::TerminalMouseAction::Press, 0, 4, 2 };
	EXPECT_FALSE(input.EncodeMouse(event).has_value());

	input.SetMode(1000, true);
	input.SetMode(1006, true);
	auto press = input.EncodeMouse(event);
	ASSERT_TRUE(press.has_value());
	EXPECT_EQ("\x1b[<0;5;3M", *press);

	event.action = terminal::TerminalMouseAction::Release;
	auto release = input.EncodeMouse(event);
	ASSERT_TRUE(release.has_value());
	EXPECT_EQ("\x1b[<0;5;3m", *release);
}

TEST(TerminalInput, AdapterReturnsAnEmptyValueForSuppressedKeyUp)
{
	terminal::SakuraTerminalInputAdapter input;
	terminal::TerminalKeyEvent keyUp{ VK_UP };
	keyUp.keyDown = false;

	auto output = input.EncodeKey(keyUp);
	ASSERT_TRUE(output.has_value());
	EXPECT_TRUE(output->empty());
}

TEST(TerminalInput, AdapterResetClearsInputModes)
{
	terminal::SakuraTerminalInputAdapter input;
	const terminal::TerminalKeyEvent up{ VK_UP };
	const terminal::TerminalMouseEvent mouse{ terminal::TerminalMouseAction::Press, 0, 4, 2 };
	input.SetMode(1, true);
	input.SetMode(1000, true);
	input.SetMode(1004, true);
	input.SetMode(1006, true);

	input.Reset();
	auto cursor = input.EncodeKey(up);
	ASSERT_TRUE(cursor.has_value());
	EXPECT_EQ("\x1b[A", *cursor);
	EXPECT_FALSE(input.EncodeFocus(true).has_value());
	EXPECT_FALSE(input.EncodeMouse(mouse).has_value());
}

TEST(TerminalInput, AdapterNeverEnablesWin32InputForRemoteMode9001)
{
	terminal::SakuraTerminalInputAdapter input;
	input.SetMode(9001, true);
	const terminal::TerminalKeyEvent character{ 'A', false, false, false, 0, 1, L'a' };

	auto output = input.EncodeKey(character);
	ASSERT_TRUE(output.has_value());
	EXPECT_EQ("a", *output);
	EXPECT_NE("\x1b[65;0;97;1;0;1_", *output);
}

TEST(TerminalInput, ParserSynchronizesPrivateCsiModesToInputAdapter)
{
	terminal::TerminalModel model(10, 1);
	terminal::SakuraTerminalInputAdapter input;
	terminal::TerminalParser parser(model, &input);
	parser.Feed("\x1b[?1h\x1b[?1000h\x1b[?1004h\x1b[?1006h");

	auto cursor = input.EncodeKey({ VK_UP });
	ASSERT_TRUE(cursor.has_value());
	EXPECT_EQ("\x1bOA", *cursor);
	auto focus = input.EncodeFocus(true);
	ASSERT_TRUE(focus.has_value());
	EXPECT_EQ("\x1b[I", *focus);
	auto mouse = input.EncodeMouse({ terminal::TerminalMouseAction::Press, 0, 4, 2 });
	ASSERT_TRUE(mouse.has_value());
	EXPECT_EQ("\x1b[<0;5;3M", *mouse);

	parser.Feed("\x1b[?1l\x1b[?1000l\x1b[?1004l\x1b[?1006l");
	cursor = input.EncodeKey({ VK_UP });
	ASSERT_TRUE(cursor.has_value());
	EXPECT_EQ("\x1b[A", *cursor);
	EXPECT_FALSE(input.EncodeFocus(true).has_value());
	EXPECT_FALSE(input.EncodeMouse({ terminal::TerminalMouseAction::Press, 0, 4, 2 }).has_value());
}

} // namespace
