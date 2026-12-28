/*! @file */
#include "pch.h"
#include "terminal/parser/TerminalParser.h"

#include <algorithm>
#include <array>

namespace {

std::wstring RowText( const terminal::TerminalRow& row )
{
	std::wstring result;
	for( const auto& cell : row.StoredCells() ) if( !cell.continuation ) result.append(cell.Text());
	return result;
}

TEST(TerminalParser, StreamsSplitUtf8AndSplitVtSequences)
{
	terminal::TerminalModel model(12, 2);
	terminal::TerminalParser parser(model);
	parser.Feed("\xE6");
	parser.Feed("\x97");
	parser.Feed("\xA5");
	parser.Feed("\x1b[3");
	parser.Feed("1mX");
	EXPECT_EQ(L"\u65e5X", RowText(model.Rows()[0]));
	EXPECT_EQ(terminal::TerminalColor::Indexed(1), model.Rows()[0].AttributesAt(2).Foreground());
}

TEST(TerminalParser, StreamsWideAndCombiningText)
{
	terminal::TerminalModel model(12, 2);
	terminal::TerminalParser parser(model);
	parser.Feed("\xE6\x97\xA5" "e\xCC");
	parser.Feed("\x81");
	EXPECT_EQ(3u, model.CursorColumn());
	EXPECT_EQ(L"e\u0301", model.Rows()[0].StoredCells()[2].Text());
}

TEST(TerminalParser, AppliesSixteenIndexedAndTrueColors)
{
	terminal::TerminalModel model(12, 2);
	terminal::TerminalParser parser(model);
	parser.Feed("\x1b[91mA\x1b[38;5;202mB\x1b[48;2;1;2;3mC");
	EXPECT_EQ(terminal::TerminalColor::Indexed(9), model.Rows()[0].AttributesAt(0).Foreground());
	EXPECT_EQ(terminal::TerminalColor::Indexed(202), model.Rows()[0].AttributesAt(1).Foreground());
	EXPECT_EQ(terminal::TerminalColor::Rgb(1, 2, 3), model.Rows()[0].AttributesAt(2).Background());
}

TEST(TerminalParser, ResetsPowerShellAnsiBlackToThemeDefault)
{
	terminal::TerminalModel model(8, 1);
	terminal::TerminalParser parser(model);
	parser.Feed("\x1b[30mP\x1b[0mS");
	EXPECT_EQ(terminal::TerminalColor::Indexed(0), model.Rows()[0].AttributesAt(0).Foreground());
	EXPECT_EQ(terminal::TerminalColorKind::Default, model.Rows()[0].AttributesAt(1).Foreground().kind);
}

TEST(TerminalParser, StreamsColonDelimitedExtendedSgrColorsAcrossFeedBoundaries)
{
	terminal::TerminalModel model(12, 2);
	terminal::TerminalParser parser(model);
	parser.Feed("\x1b[1;38:2::12:34");
	parser.Feed(":56mF\x1b[48:2::7:8");
	parser.Feed(":9mB\x1b[38:5:201mI\x1b[48:5:202mJ");

	const auto& foreground = model.Rows()[0].AttributesAt(0);
	EXPECT_TRUE(foreground.Bold());
	EXPECT_EQ(terminal::TerminalColor::Rgb(12, 34, 56), foreground.Foreground());
	EXPECT_EQ(terminal::TerminalColor::Rgb(7, 8, 9), model.Rows()[0].AttributesAt(1).Background());
	EXPECT_EQ(terminal::TerminalColor::Indexed(201), model.Rows()[0].AttributesAt(2).Foreground());
	EXPECT_EQ(terminal::TerminalColor::Indexed(202), model.Rows()[0].AttributesAt(3).Background());
}

TEST(TerminalParser, LeavesUnsupportedSgrSubparametersUndispatched)
{
	terminal::TerminalModel model(8, 2);
	terminal::TerminalParser parser(model);
	parser.Feed("\x1b[1;4:3mX");
	const auto& attributes = model.Rows()[0].AttributesAt(0);
	EXPECT_FALSE(attributes.Bold());
	EXPECT_FALSE(attributes.Underline());
}

TEST(TerminalParser, AppliesAndResetsBoldUnderlineAndInverse)
{
	terminal::TerminalModel model(8, 2);
	terminal::TerminalParser parser(model);
	parser.Feed("\x1b[1;4;7mA\x1b[0mB");
	const auto& emphasized = model.Rows()[0].AttributesAt(0);
	EXPECT_TRUE(emphasized.Bold());
	EXPECT_TRUE(emphasized.Underline());
	EXPECT_TRUE(emphasized.Inverse());
	const auto& reset = model.Rows()[0].AttributesAt(1);
	EXPECT_FALSE(reset.Bold());
	EXPECT_FALSE(reset.Underline());
	EXPECT_FALSE(reset.Inverse());
}

TEST(TerminalParser, HandlesCarriageReturnLineFeedBackspaceAndTab)
{
	terminal::TerminalModel model(16, 3);
	terminal::TerminalParser parser(model);
	parser.Feed("ab\bZ\rQ\n\tX");
	EXPECT_EQ(L"QZ", RowText(model.Rows()[0]));
	EXPECT_EQ(L"X", model.Rows()[1].StoredCells()[8].Text());
}

TEST(TerminalParser, HandlesCursorEraseSaveRestoreAndScrollRegion)
{
	terminal::TerminalModel model(8, 4);
	terminal::TerminalParser parser(model);
	parser.Feed("abc\x1b[2D\x1b[sZ\x1b[u\x1b[1CY\x1b[2;3r");
	EXPECT_EQ(L"aZY", RowText(model.Rows()[0]));
	parser.Feed("\x1b[2K");
	EXPECT_TRUE(RowText(model.Rows()[0]).empty());
}

TEST(TerminalParser, HandlesTuiCharacterInsertionDeletionAndErase)
{
	terminal::TerminalModel model(8, 2);
	terminal::TerminalParser parser(model);
	parser.Feed("abcdef\x1b[3G\x1b[2X");
	EXPECT_TRUE(model.Rows()[0].StoredCells()[2].Text().empty());
	EXPECT_TRUE(model.Rows()[0].StoredCells()[3].Text().empty());
	EXPECT_EQ(L"e", model.Rows()[0].StoredCells()[4].Text());

	model.Reset();
	parser.Reset();
	parser.Feed("abcdef\x1b[3G\x1b[2@");
	EXPECT_TRUE(model.Rows()[0].StoredCells()[2].Text().empty());
	EXPECT_TRUE(model.Rows()[0].StoredCells()[3].Text().empty());
	EXPECT_EQ(L"c", model.Rows()[0].StoredCells()[4].Text());
	parser.Feed("\x1b[2P");
	EXPECT_EQ(L"c", model.Rows()[0].StoredCells()[2].Text());
	EXPECT_EQ(L"f", model.Rows()[0].StoredCells()[5].Text());
}

TEST(TerminalParser, HandlesTuiLineInsertionDeletionAndVerticalPosition)
{
	terminal::TerminalModel model(8, 4);
	terminal::TerminalParser parser(model);
	parser.Feed("one\r\ntwo\r\nthree\x1b[2d\x1b[1L");
	EXPECT_EQ(L"one", RowText(model.Rows()[0]));
	EXPECT_TRUE(RowText(model.Rows()[1]).empty());
	EXPECT_EQ(L"two", RowText(model.Rows()[2]));
	EXPECT_EQ(L"three", RowText(model.Rows()[3]));
	parser.Feed("\x1b[1M");
	EXPECT_EQ(L"two", RowText(model.Rows()[1]));
	EXPECT_EQ(L"three", RowText(model.Rows()[2]));
}

TEST(TerminalParser, TracksCursorVisibilityAndAutowrapPrivateModes)
{
	terminal::TerminalModel model(4, 2);
	terminal::TerminalParser parser(model);
	parser.Feed("\x1b[?25l\x1b[?7l");
	EXPECT_FALSE(model.Modes().cursorVisible);
	EXPECT_FALSE(model.Modes().autowrap);
	parser.Feed("abcde");
	EXPECT_EQ(L"abce", RowText(model.Rows()[0]));
	EXPECT_TRUE(RowText(model.Rows()[1]).empty());
	parser.Feed("\x1b[?25h\x1b[?7h");
	EXPECT_TRUE(model.Modes().cursorVisible);
	EXPECT_TRUE(model.Modes().autowrap);
}

TEST(TerminalParser, ReturnsBoundedDeviceCursorAndSizeResponsesThroughInputSink)
{
	terminal::TerminalModel model(80, 24);
	std::vector<std::string> responses;
	terminal::TerminalParser parser(model, nullptr, [&responses](std::string_view response) {
		responses.emplace_back(response);
	});
	parser.Feed("abc\x1b[5n\x1b[6n\x1b[c\x1b[18t");

	ASSERT_EQ(4u, responses.size());
	EXPECT_EQ("\x1b[0n", responses[0]);
	EXPECT_EQ("\x1b[1;4R", responses[1]);
	EXPECT_EQ("\x1b[?1;0c", responses[2]);
	EXPECT_EQ("\x1b[8;24;80t", responses[3]);
}

TEST(TerminalParser, TogglesAlternateScreenBracketedPasteAndMouseModes)
{
	terminal::TerminalModel model(8, 2);
	terminal::TerminalParser parser(model);
	parser.Feed("M\x1b[?1049hA\x1b[?2004h\x1b[?1000h\x1b[?1006h");
	EXPECT_TRUE(model.IsAlternateScreen());
	EXPECT_TRUE(model.Modes().bracketedPaste);
	EXPECT_TRUE(model.Modes().mouseButtonTracking);
	EXPECT_TRUE(model.Modes().mouseSgrEncoding);
	parser.Feed("\x1b[?1049l");
	EXPECT_EQ(L"M", RowText(model.Rows()[0]));
}

TEST(TerminalParser, TracksSynchronizedOutputModeForTuiFrameCoalescing)
{
	terminal::TerminalModel model(80, 24);
	terminal::TerminalParser parser(model);
	parser.Feed("\x1b[?2026hframe");
	EXPECT_TRUE(model.Modes().synchronizedOutput);
	parser.Feed("\x1b[?2026l");
	EXPECT_FALSE(model.Modes().synchronizedOutput);
}

TEST(TerminalParser, ExposesCommittedFrameWhenOneDrainImmediatelyStartsTheNextFrame)
{
	terminal::TerminalModel model(80, 24);
	terminal::TerminalParser parser(model);
	const auto before = model.SynchronizedOutputCommitGeneration();
	parser.Feed("\x1b[?2026hA\x1b[?2026l\x1b[?2026hB");

	EXPECT_TRUE(model.Modes().synchronizedOutput);
	EXPECT_EQ(before + 1, model.SynchronizedOutputCommitGeneration());
	EXPECT_EQ(L"AB", RowText(model.Rows()[0]));
}

TEST(TerminalParser, RendersClaudeStyleAlternateScreenFrameAsOneCommittedUpdate)
{
	terminal::TerminalModel model(48, 12);
	terminal::TerminalParser parser(model);
	const auto before = model.SynchronizedOutputCommitGeneration();
	(void)model.ConsumeDirtyRows();

	// Claude Code and similar TUIs render inside the alternate buffer, hide the
	// cursor while composing, update rows by absolute position, and bracket the
	// completed frame with DEC synchronized-output mode.
	parser.Feed("\x1b[?1049h\x1b[?25l\x1b[?2026h\x1b[2J\x1b[H");
	parser.Feed("\x1b[1;38;2;235;110;80mClaude Code\x1b[0m v2.1.220");
	parser.Feed("\x1b[3;1H\x1b[38;5;214mReady\x1b[0m in sakuracode");
	parser.Feed("\x1b[10;1H> \x1b[10;3H\x1b[2@go\x1b[2D\x1b[2P");
	parser.Feed("\x1b[12;1H\x1b[7m master | 196 changes \x1b[0m");
	parser.Feed("\x1b[?2026l\x1b[?25h");

	EXPECT_TRUE(model.IsAlternateScreen());
	EXPECT_TRUE(model.Modes().cursorVisible);
	EXPECT_FALSE(model.Modes().synchronizedOutput);
	EXPECT_EQ(before + 1, model.SynchronizedOutputCommitGeneration());
	EXPECT_EQ(L"Claude Code v2.1.220", RowText(model.Rows()[0]));
	EXPECT_EQ(L"Ready in sakuracode", RowText(model.Rows()[2]));
	EXPECT_EQ(L"> ", RowText(model.Rows()[9]));
	EXPECT_NE(std::wstring::npos, RowText(model.Rows()[11]).find(L"master | 196 changes"));
	EXPECT_EQ(terminal::TerminalColor::Rgb(235, 110, 80), model.Rows()[0].AttributesAt(0).Foreground());
	EXPECT_TRUE(model.Rows()[11].AttributesAt(0).Inverse());
	EXPECT_FALSE(model.ConsumeDirtyRows().empty());
}

TEST(TerminalParser, SanitizesAndLimitsSplitOscTitle)
{
	terminal::TerminalModel model(8, 2);
	terminal::TerminalParser parser(model);
	parser.Feed("\x1b]2;safe");
	parser.Feed(std::string("\x01", 1));
	parser.Feed(std::string(300, 'x'));
	parser.Feed("\x1b\\");
	ASSERT_EQ(256u, model.Title().size());
	EXPECT_EQ(L"safex", model.Title().substr(0, 5));
}

TEST(TerminalParser, DecodesUtf8OscTitleAcrossFeedBoundaries)
{
	terminal::TerminalModel model(8, 2);
	terminal::TerminalParser parser(model);
	parser.Feed("\x1b]2;\xE6");
	parser.Feed("\x97");
	parser.Feed("\xA5\x07");
	EXPECT_EQ(L"\u65e5", model.Title());
}

TEST(TerminalParser, DisablesSixelAndArbitraryStringCommands)
{
	terminal::TerminalModel model(20, 2);
	terminal::TerminalParser parser(model);
	parser.Feed("base\x1bPqSIXEL-DATA\x1b\\");
	parser.Feed("\x1b_arbitrary-command\x1b\\ok");
	EXPECT_TRUE(model.Title().empty());
	EXPECT_EQ(L"baseok", RowText(model.Rows()[0]));
	EXPECT_FALSE(model.ConsumeClipboardWrite().has_value());
}

TEST(TerminalParser, Osc52WritesDecodedUtf8ToTheClipboardButNeverAnswersReads)
{
	terminal::TerminalModel model(20, 2);
	terminal::TerminalParser parser(model);
	// "hi \u65e5" as UTF-8, split across feeds, ST terminator.
	parser.Feed("base\x1b]52;c;aGkg");
	parser.Feed("5pel\x1b\\ok");
	EXPECT_EQ(L"baseok", RowText(model.Rows()[0]));
	auto write = model.ConsumeClipboardWrite();
	ASSERT_TRUE(write.has_value());
	EXPECT_EQ(L"hi \u65e5", *write);
	EXPECT_FALSE(model.ConsumeClipboardWrite().has_value());

	// Only the latest request survives until the UI consumes it.
	parser.Feed("\x1b]52;c;Zmlyc3Q=\x07\x1b]52;;c2Vjb25k\x07");
	write = model.ConsumeClipboardWrite();
	ASSERT_TRUE(write.has_value());
	EXPECT_EQ(L"second", *write);

	// A read query is ignored and nothing is written back to the application.
	std::string responses;
	terminal::TerminalModel queried(20, 2);
	terminal::TerminalParser queryParser(queried, nullptr, [&]( std::string_view bytes ) { responses.append(bytes); });
	queryParser.Feed("\x1b]52;c;?\x07");
	EXPECT_FALSE(queried.ConsumeClipboardWrite().has_value());
	EXPECT_TRUE(responses.empty());

	// Malformed base64 clears like xterm; a missing selector field is ignored.
	parser.Feed("\x1b]52;c;@@@\x07");
	write = model.ConsumeClipboardWrite();
	ASSERT_TRUE(write.has_value());
	EXPECT_TRUE(write->empty());
	parser.Feed("\x1b]52\x07");
	EXPECT_FALSE(model.ConsumeClipboardWrite().has_value());
}

TEST(TerminalParser, ResetDiscardsPendingUtf8AndEscapeStateTogether)
{
	terminal::TerminalModel model(8, 2);
	terminal::TerminalParser parser(model);
	parser.Feed("\x1b[12;\xE3\x81");
	parser.Reset();
	parser.Flush();
	parser.Feed("AB");
	EXPECT_EQ(L"AB", RowText(model.Rows()[0]));
}

TEST(TerminalParser, ReplacesIncompleteUtf8OnlyWhenFlushed)
{
	terminal::TerminalModel model(8, 2);
	terminal::TerminalParser parser(model);
	parser.Feed("\xE3\x81");
	EXPECT_TRUE(RowText(model.Rows()[0]).empty());
	parser.Flush();
	EXPECT_EQ(L"\xFFFD", RowText(model.Rows()[0]));
}

TEST(TerminalParser, StreamsTenMiBOfAnsiTextWithoutCorruptingTheTerminalModel)
{
	constexpr std::size_t totalBytes = 10u * 1024u * 1024u;
	constexpr std::size_t scrollbackLimit = 64;
	const std::string record = "\x1b[31m\xE6\x97\xA5R\x1b[0m ordinary text\r\n";
	const std::string finalRecord = "\r\nFINAL-\xE6\x97\xA5-\x1b[32mG\x1b[0m\r\n";

	std::string stream;
	stream.reserve(totalBytes);
	while( stream.size() + record.size() + finalRecord.size() <= totalBytes ) {
		stream.append(record);
	}
	stream.append(totalBytes - finalRecord.size() - stream.size(), 'x');
	stream.append(finalRecord);
	ASSERT_EQ(totalBytes, stream.size());

	terminal::TerminalModel model(80, 4, scrollbackLimit);
	terminal::TerminalParser parser(model);
	const std::array<std::size_t, 8> chunkSizes = { 1, 2, 4, 17, 64, 257, 1024, 4093 };
	for( std::size_t offset = 0, chunk = 0; offset < stream.size(); ++chunk ) {
		const auto size = std::min(chunkSizes[chunk % chunkSizes.size()], stream.size() - offset);
		parser.Feed(std::string_view(stream).substr(offset, size));
		offset += size;
	}
	parser.Flush();

	EXPECT_EQ(scrollbackLimit, model.ScrollbackLimit());
	EXPECT_EQ(scrollbackLimit, model.ScrollbackSize());
	EXPECT_EQ(4u, model.Rows().size());

	bool foundFinalRecord = false;
	for( const auto& row : model.Rows() ) {
		const auto text = RowText(row);
		if( text.find(L"FINAL-\u65E5-G") == std::wstring::npos ) continue;
		foundFinalRecord = true;
		EXPECT_EQ(terminal::TerminalColor::Indexed(2), row.AttributesAt(9).Foreground());
	}
	EXPECT_TRUE(foundFinalRecord);
}

} // namespace
