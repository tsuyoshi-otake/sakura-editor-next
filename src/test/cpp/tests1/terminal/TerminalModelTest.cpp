/*! @file */
#include "pch.h"
#include "terminal/model/TerminalModel.h"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <unordered_set>

namespace {

std::wstring RowText( const terminal::TerminalRow& row )
{
	std::wstring result;
	for( const auto& cell : row.StoredCells() ) if( !cell.continuation ) result.append(cell.Text());
	return result;
}

// Writes each visible row's index as its only character, so a resize test can
// tell which rows survived and which line the cursor ended up on.
void LabelRows( terminal::TerminalModel& model )
{
	for( std::size_t row = 0; row < model.RowCount(); ++row ) {
		model.SetCursorPosition(0, row);
		model.Print(static_cast<char32_t>(U'0' + row));
	}
}

TEST(TerminalModel, StoresWideAndCombiningGraphemesWithoutPerCellHeapStorage)
{
	terminal::TerminalModel model(10, 2);
	static_assert(sizeof(terminal::TerminalCell) <= sizeof(wchar_t) * terminal::TerminalCell::kMaxCodeUnits + 8);
	model.Print(U'日');
	model.Print(U'e');
	model.Print(U'\u0301');
	EXPECT_EQ(3u, model.CursorColumn());
	EXPECT_EQ(2u, model.Rows()[0].StoredCells()[0].width);
	EXPECT_TRUE(model.Rows()[0].StoredCells()[1].continuation);
	EXPECT_EQ(L"e\u0301", model.Rows()[0].StoredCells()[2].Text());
}

TEST(TerminalModel, PrintsBoxBlockAndShadeCharactersAsNarrowCells)
{
	terminal::TerminalModel model(6, 1);
	for( const auto character : { U'\u2500', U'\u2588', U'\u2591' } ) {
		const auto column = model.CursorColumn();
		model.Print(character);
		EXPECT_EQ(column + 1, model.CursorColumn());
	}

	for( std::size_t column = 0; column < 3; ++column ) {
		EXPECT_EQ(1u, model.Rows()[0].StoredCells()[column].width);
		EXPECT_FALSE(model.Rows()[0].StoredCells()[column].continuation);
	}
}

TEST(TerminalModel, OverwritingWideLeadWithNarrowClearsItsContinuation)
{
	terminal::TerminalModel model(4, 1);
	const auto wideForeground = terminal::TerminalColor::Indexed(1);
	const auto narrowForeground = terminal::TerminalColor::Indexed(2);
	model.SetForeground(wideForeground);
	model.Print(U'\u65E5');
	model.SetForeground(narrowForeground);
	model.SetCursorPosition(0, 0);
	model.Print(U'x');

	EXPECT_EQ(1u, model.CursorColumn());
	EXPECT_EQ(L"x", model.Rows()[0].StoredCells()[0].Text());
	EXPECT_EQ(1u, model.Rows()[0].StoredCells()[0].width);
	EXPECT_FALSE(model.Rows()[0].StoredCells()[0].continuation);
	EXPECT_TRUE(model.Rows()[0].StoredCells()[1].Text().empty());
	EXPECT_FALSE(model.Rows()[0].StoredCells()[1].continuation);
	EXPECT_EQ(narrowForeground, model.Rows()[0].AttributesAt(0).Foreground());
	EXPECT_EQ(wideForeground, model.Rows()[0].AttributesAt(1).Foreground());
}

TEST(TerminalModel, OverwritingWideContinuationClearsItsLead)
{
	terminal::TerminalModel model(4, 1);
	const auto wideForeground = terminal::TerminalColor::Indexed(1);
	const auto narrowForeground = terminal::TerminalColor::Indexed(2);
	model.SetForeground(wideForeground);
	model.Print(U'\u65E5');
	model.SetForeground(narrowForeground);
	model.SetCursorPosition(1, 0);
	model.Print(U'x');

	EXPECT_EQ(2u, model.CursorColumn());
	EXPECT_TRUE(model.Rows()[0].StoredCells()[0].Text().empty());
	EXPECT_EQ(1u, model.Rows()[0].StoredCells()[0].width);
	EXPECT_FALSE(model.Rows()[0].StoredCells()[0].continuation);
	EXPECT_EQ(L"x", model.Rows()[0].StoredCells()[1].Text());
	EXPECT_EQ(1u, model.Rows()[0].StoredCells()[1].width);
	EXPECT_FALSE(model.Rows()[0].StoredCells()[1].continuation);
	EXPECT_EQ(wideForeground, model.Rows()[0].AttributesAt(0).Foreground());
	EXPECT_EQ(narrowForeground, model.Rows()[0].AttributesAt(1).Foreground());
}

TEST(TerminalModel, WideOverwriteClearsTheDisplacedRightHalfBeforeReflow)
{
	terminal::TerminalModel model(12, 2);
	for( const auto ch : std::u32string_view(U"A\u65E5Z") ) model.Print(ch);
	model.ExecuteControl(L'\r');
	model.Print(U'\u672C');

	for( const auto columns : { 12u, 16u } ) {
		if( columns != model.Columns() ) model.Resize(columns, 2);
		const auto& cells = model.Rows()[0].StoredCells();
		EXPECT_EQ(L"\u672C", cells[0].Text());
		EXPECT_TRUE(cells[1].continuation);
		EXPECT_FALSE(cells[2].continuation);
		EXPECT_TRUE(cells[2].Text().empty());
		EXPECT_EQ(L"Z", cells[3].Text());
	}
}

TEST(TerminalModel, SameSizeNotificationPreservesPendingAutowrap)
{
	terminal::TerminalModel model(4, 2);
	for( const auto ch : std::u32string_view(U"ABCD") ) model.Print(ch);
	model.Resize(4, 2);
	model.Print(U'E');
	EXPECT_EQ(L"ABCD", RowText(model.Rows()[0]));
	EXPECT_TRUE(model.Rows()[0].Wrapped());
	EXPECT_EQ(L"E", RowText(model.Rows()[1]));
}

TEST(TerminalModel, KeepsCommonEmojiZwjSequenceInOneWideCell)
{
	terminal::TerminalModel model(10, 2);
	model.Print(U'\U0001F469');
	model.Print(U'\u200D');
	model.Print(U'\U0001F4BB');
	EXPECT_EQ(2u, model.CursorColumn());
	EXPECT_EQ(5u, model.Rows()[0].StoredCells()[0].length);
	EXPECT_TRUE(model.Rows()[0].StoredCells()[1].continuation);
}

TEST(TerminalModel, KeepsFlagAndSkinToneSequencesInSingleWideCells)
{
	terminal::TerminalModel model(10, 2);
	model.Print(U'\U0001F1EF');
	model.Print(U'\U0001F1F5');
	model.Print(U'\U0001F44D');
	model.Print(U'\U0001F3FD');
	EXPECT_EQ(4u, model.CursorColumn());
	EXPECT_EQ(4u, model.Rows()[0].StoredCells()[0].length);
	EXPECT_EQ(4u, model.Rows()[0].StoredCells()[2].length);
	EXPECT_TRUE(model.Rows()[0].StoredCells()[1].continuation);
	EXPECT_TRUE(model.Rows()[0].StoredCells()[3].continuation);
}

TEST(TerminalModel, EmojiVariationSelectorCanGrowPreviousCellWidth)
{
	terminal::TerminalModel model(10, 2);
	model.SetCursorColumn(1);
	model.Print(U'\u65E5');
	model.Print(U'Z');
	model.ExecuteControl(L'\r');
	model.Print(U'\u2764');
	model.Print(U'\uFE0F');
	EXPECT_EQ(2u, model.CursorColumn());
	EXPECT_EQ(2u, model.Rows()[0].StoredCells()[0].length);
	EXPECT_EQ(2u, model.Rows()[0].StoredCells()[0].width);
	EXPECT_TRUE(model.Rows()[0].StoredCells()[1].continuation);
	EXPECT_FALSE(model.Rows()[0].StoredCells()[2].continuation);
	EXPECT_EQ(L"Z", model.Rows()[0].StoredCells()[3].Text());
}

TEST(TerminalModel, DoesNotAllocateCellsForUnattachedZeroWidthCodepoints)
{
	terminal::TerminalModel model(4, 1);
	model.Print(U'A');
	model.Print(U'\u05B0'); // Hebrew point sheva extends the preceding base.
	EXPECT_EQ(1u, model.CursorColumn());
	EXPECT_EQ(L"A\u05B0", model.Rows()[0].StoredCells()[0].Text());

	// These format characters are independently measured as zero-width and do
	// not extend the preceding grapheme. They must not create blank cells.
	model.Print(U'\u200B');
	model.Print(U'\u2060');
	EXPECT_EQ(1u, model.CursorColumn());
	EXPECT_TRUE(model.Rows()[0].StoredCells()[1].Text().empty());

	model.Print(U'B');
	EXPECT_EQ(2u, model.CursorColumn());
	EXPECT_EQ(L"B", model.Rows()[0].StoredCells()[1].Text());
}

TEST(TerminalModel, CapsScrollbackAndStopsGrowingAtConfiguredLimit)
{
	terminal::TerminalModel model(4, 2, 3);
	for( int i = 0; i < 10; ++i ) {
		model.Print(static_cast<char32_t>(L'0' + i));
		model.ExecuteControl(L'\r');
		model.ExecuteControl(L'\n');
	}
	EXPECT_EQ(3u, model.ScrollbackSize());
	model.SetScrollbackLimit(1);
	EXPECT_EQ(1u, model.ScrollbackSize());
	model.SetScrollbackLimit(terminal::TerminalModel::kMaxScrollbackLines + 50);
	EXPECT_EQ(terminal::TerminalModel::kMaxScrollbackLines, model.ScrollbackLimit());
}

TEST(TerminalModel, ReportsAppendEvictionClearAndLimitMutationsExactlyOnce)
{
	static_assert(terminal::TerminalModel::kDefaultScrollbackLines == 1000);
	terminal::TerminalModel model(1, 1, 2);
	EXPECT_FALSE(model.ConsumeScrollbackChange().Changed());

	for( const auto character : { U'a', U'b' } ) {
		model.Print(character);
		model.ExecuteControl(L'\r');
		model.ExecuteControl(L'\n');
	}
	auto change = model.ConsumeScrollbackChange();
	EXPECT_EQ(2u, change.Appended());
	EXPECT_EQ(0u, change.Evicted());
	EXPECT_FALSE(change.Cleared());
	EXPECT_FALSE(model.ConsumeScrollbackChange().Changed());

	model.Print(U'c');
	model.ExecuteControl(L'\r');
	model.ExecuteControl(L'\n');
	change = model.ConsumeScrollbackChange();
	EXPECT_EQ(1u, change.Appended());
	EXPECT_EQ(1u, change.Evicted());

	model.SetScrollbackLimit(1);
	change = model.ConsumeScrollbackChange();
	EXPECT_EQ(0u, change.Appended());
	EXPECT_EQ(1u, change.Evicted());
	EXPECT_FALSE(change.Cleared());

	model.EraseDisplay(3);
	change = model.ConsumeScrollbackChange();
	EXPECT_EQ(0u, change.Appended());
	EXPECT_EQ(1u, change.Evicted());
	EXPECT_TRUE(change.Cleared());
}

TEST(TerminalModel, ZeroScrollbackRetainsNoHistoryAndReportsNoAppend)
{
	terminal::TerminalModel model(1, 1, 0);
	model.Print(U'x');
	model.ExecuteControl(L'\r');
	model.ExecuteControl(L'\n');
	EXPECT_EQ(0u, model.ScrollbackSize());
	EXPECT_FALSE(model.ConsumeScrollbackChange().Changed());
}

TEST(TerminalModel, EvictsOldestScrollbackRowAtCapacity)
{
	terminal::TerminalModel model(1, 1, 2);
	for( const auto character : { U'a', U'b', U'c', U'd' } ) {
		model.Print(character);
		model.ExecuteControl(L'\r');
		model.ExecuteControl(L'\n');
	}
	ASSERT_EQ(2u, model.ScrollbackSize());
	EXPECT_EQ(L"c", RowText(model.Scrollback()[0]));
	EXPECT_EQ(L"d", RowText(model.Scrollback()[1]));
}

TEST(TerminalModel, FullScreenScrollMovesRowsToScrollbackAndReusesBoundedRowBuffers)
{
	terminal::TerminalModel model(3, 1, 2);
	// Fill both rows, then scroll until the bounded history has reached steady
	// state. The screen and scrollback must retain the correct chronological
	// order while all later rows reuse one of the existing cell buffers.
	for( const auto character : { U'a', U'b', U'c', U'd' } ) {
		model.Print(character);
		model.ExecuteControl(L'\r');
		model.ExecuteControl(L'\n');
	}
	ASSERT_EQ(2u, model.ScrollbackSize());
	EXPECT_EQ(L"c", RowText(model.Scrollback()[0]));
	EXPECT_EQ(L"d", RowText(model.Scrollback()[1]));

	std::unordered_set<const terminal::TerminalCell*> cellBuffers;
	const auto rememberBuffers = [&cellBuffers](const auto& rows) {
		std::transform(rows.begin(), rows.end(), std::inserter(cellBuffers, cellBuffers.end()),
			[](const auto& row) { return row.StoredCells().data(); });
	};
	rememberBuffers(model.Rows());
	rememberBuffers(model.Scrollback());
	for( const auto character : { U'e', U'f', U'g', U'h' } ) {
		model.Print(character);
		model.ExecuteControl(L'\r');
		model.ExecuteControl(L'\n');
	}
	EXPECT_EQ(L"g", RowText(model.Scrollback()[0]));
	EXPECT_EQ(L"h", RowText(model.Scrollback()[1]));
	for( const auto& row : model.Rows() ) EXPECT_TRUE(cellBuffers.contains(row.StoredCells().data()));
	for( const auto& row : model.Scrollback() ) EXPECT_TRUE(cellBuffers.contains(row.StoredCells().data()));
}

TEST(TerminalModel, PartialScrollRegionRotatesOnlyItsRowsAndKeepsOuterRows)
{
	terminal::TerminalModel model(2, 4);
	for( std::size_t row = 0; row < model.RowCount(); ++row ) {
		model.SetCursorPosition(0, row);
		model.Print(static_cast<char32_t>(U'A' + row));
	}
	model.SetScrollRegion(1, 2);
	model.ScrollUp(1);
	EXPECT_EQ(L"A", RowText(model.Rows()[0]));
	EXPECT_EQ(L"C", RowText(model.Rows()[1]));
	EXPECT_TRUE(RowText(model.Rows()[2]).empty());
	EXPECT_EQ(L"D", RowText(model.Rows()[3]));
	EXPECT_EQ(0u, model.ScrollbackSize());
}

TEST(TerminalModel, AlternateScreenPreservesMainScreenAndHasNoScrollback)
{
	terminal::TerminalModel model(8, 2);
	model.Print(U'M');
	model.SetAlternateScreen(true);
	EXPECT_TRUE(model.IsAlternateScreen());
	model.Print(U'A');
	for( int i = 0; i < 5; ++i ) model.ExecuteControl(L'\n');
	EXPECT_EQ(0u, model.ScrollbackSize());
	model.SetAlternateScreen(false);
	EXPECT_FALSE(model.IsAlternateScreen());
	EXPECT_EQ(L"M", RowText(model.Rows()[0]));
}

TEST(TerminalModel, AlternateScreenRestoresMainRenditionAndSavedCursorState)
{
	terminal::TerminalModel model(8, 3);
	model.SetForeground(terminal::TerminalColor::Indexed(2));
	model.SetBackground(terminal::TerminalColor::Indexed(4));
	model.SetCursorPosition(3, 1);
	model.SaveCursor();
	model.SetAlternateScreen(true);
	model.SetForeground(terminal::TerminalColor::Indexed(0));
	model.SetBackground(terminal::TerminalColor::Indexed(0));
	model.SetCursorPosition(7, 2);
	model.SaveCursor();

	model.SetAlternateScreen(false);
	EXPECT_EQ(terminal::TerminalColor::Indexed(2), model.CurrentAttributes().Foreground());
	EXPECT_EQ(terminal::TerminalColor::Indexed(4), model.CurrentAttributes().Background());
	model.SetCursorPosition(0, 0);
	model.RestoreCursor();
	EXPECT_EQ(3u, model.CursorColumn());
	EXPECT_EQ(1u, model.CursorRow());
}

TEST(TerminalModel, ResizesSavedMainScreenWhileAlternateScreenIsActive)
{
	terminal::TerminalModel model(4, 2);
	model.Print(U'M');
	model.SetAlternateScreen(true);
	model.Resize(12, 4);
	model.SetAlternateScreen(false);

	ASSERT_EQ(4u, model.Rows().size());
	for( const auto& row : model.Rows() ) {
		EXPECT_EQ(12u, row.StoredCells().size());
		EXPECT_EQ(12u, row.DenseAttributes().size());
	}
	model.SetCursorPosition(11, 3);
	model.Print(U'Z');
	EXPECT_EQ(L"Z", model.Rows()[3].StoredCells()[11].Text());
}

TEST(TerminalModel, ResizeShrinkingRepairsWideCellsOnActiveAndSavedMainScreens)
{
	terminal::TerminalModel model(4, 1);
	model.SetCursorPosition(2, 0);
	model.Print(U'\u65E5');
	model.SetAlternateScreen(true);
	model.SetCursorPosition(2, 0);
	model.Print(U'\u65E5');
	model.Resize(3, 1);

	ASSERT_EQ(3u, model.Rows()[0].StoredCells().size());
	EXPECT_TRUE(model.Rows()[0].StoredCells()[2].Text().empty());
	EXPECT_EQ(1u, model.Rows()[0].StoredCells()[2].width);
	EXPECT_FALSE(model.Rows()[0].StoredCells()[2].continuation);
	model.SetAlternateScreen(false);
	EXPECT_TRUE(model.Rows()[0].StoredCells()[2].Text().empty());
	EXPECT_EQ(1u, model.Rows()[0].StoredCells()[2].width);
	EXPECT_FALSE(model.Rows()[0].StoredCells()[2].continuation);
}

// The shrink tests below follow xterm.js Buffer.resize (#374): rows below the
// cursor are dropped first, and only then do rows above it leave the screen.
// A session started at the 120x30 fallback and then fitted to a 13-row Panel
// must therefore keep its first prompt on screen.
TEST(TerminalModel, ResizeShrinkKeepsAPromptOnTheFirstRowOnScreen)
{
	terminal::TerminalModel model(20, 30);
	for( const auto character : std::u32string_view(U"PS>") ) model.Print(character);
	model.ConsumeScrollbackChange();

	model.Resize(20, 13);

	ASSERT_EQ(13u, model.Rows().size());
	EXPECT_EQ(L"PS>", RowText(model.Rows()[0]));
	EXPECT_EQ(0u, model.CursorRow());
	EXPECT_EQ(3u, model.CursorColumn());
	EXPECT_EQ(0u, model.ScrollbackSize());
	EXPECT_FALSE(model.ConsumeScrollbackChange().Changed());
}

TEST(TerminalModel, ResizeShrinkDropsRowsBelowTheCursorBeforeScrollingRowsAboveIt)
{
	terminal::TerminalModel model(4, 6);
	LabelRows(model);
	model.SetCursorPosition(1, 3);
	model.ConsumeScrollbackChange();

	model.Resize(4, 3);

	ASSERT_EQ(3u, model.Rows().size());
	EXPECT_EQ(L"1", RowText(model.Rows()[0]));
	EXPECT_EQ(L"2", RowText(model.Rows()[1]));
	EXPECT_EQ(L"3", RowText(model.Rows()[2]));
	ASSERT_EQ(1u, model.ScrollbackSize());
	EXPECT_EQ(L"0", RowText(model.Scrollback()[0]));
	EXPECT_EQ(1u, model.ConsumeScrollbackChange().Appended());
	EXPECT_EQ(2u, model.CursorRow());
	EXPECT_EQ(1u, model.CursorColumn());
}

TEST(TerminalModel, ResizeShrinkWithTheCursorOnTheLastRowScrollsTopRowsIntoScrollback)
{
	terminal::TerminalModel model(4, 6);
	LabelRows(model);
	model.ConsumeScrollbackChange();

	model.Resize(4, 3);

	ASSERT_EQ(3u, model.Rows().size());
	EXPECT_EQ(L"3", RowText(model.Rows()[0]));
	EXPECT_EQ(L"5", RowText(model.Rows()[2]));
	ASSERT_EQ(3u, model.ScrollbackSize());
	EXPECT_EQ(L"0", RowText(model.Scrollback()[0]));
	EXPECT_EQ(L"2", RowText(model.Scrollback()[2]));
	EXPECT_EQ(3u, model.ConsumeScrollbackChange().Appended());
	EXPECT_EQ(2u, model.CursorRow());
}

TEST(TerminalModel, ResizeShrinkKeepsTheSavedCursorOnItsLine)
{
	terminal::TerminalModel model(4, 6);
	LabelRows(model);
	model.SetCursorPosition(2, 4);
	model.SaveCursor();
	model.SetCursorPosition(0, 5);

	model.Resize(4, 3);
	model.RestoreCursor();

	EXPECT_EQ(1u, model.CursorRow());
	EXPECT_EQ(2u, model.CursorColumn());
	EXPECT_EQ(L"4", RowText(model.Rows()[model.CursorRow()]));
}

TEST(TerminalModel, ResizeShrinkOnTheAlternateScreenDropsRowsBelowTheCursorAndKeepsNoHistory)
{
	terminal::TerminalModel model(4, 6);
	model.Print(U'M');
	model.SetAlternateScreen(true);
	LabelRows(model);
	model.SetCursorPosition(0, 3);
	model.ConsumeScrollbackChange();

	model.Resize(4, 3);

	ASSERT_EQ(3u, model.Rows().size());
	EXPECT_EQ(L"1", RowText(model.Rows()[0]));
	EXPECT_EQ(L"3", RowText(model.Rows()[2]));
	EXPECT_EQ(2u, model.CursorRow());
	EXPECT_EQ(0u, model.ScrollbackSize());
	EXPECT_FALSE(model.ConsumeScrollbackChange().Changed());
	// The main screen's cursor is on its first row, so its cut drops only
	// rows below it and the row above the cut stays on screen.
	model.SetAlternateScreen(false);
	EXPECT_EQ(L"M", RowText(model.Rows()[0]));
	EXPECT_EQ(0u, model.CursorRow());
}

TEST(TerminalModel, ResizeShrinkUnderTheAlternateScreenAppliesTheSameRuleToTheMainScreen)
{
	terminal::TerminalModel model(4, 6);
	LabelRows(model);
	model.SetCursorPosition(0, 2);
	model.SaveCursor();
	model.SetCursorPosition(1, 3);
	model.SetAlternateScreen(true);
	model.ConsumeScrollbackChange();

	model.Resize(4, 3);

	// The main screen's own cursor decides its cut, and its top row becomes
	// main-screen history even while the alternate screen is shown.
	ASSERT_EQ(1u, model.ScrollbackSize());
	EXPECT_EQ(L"0", RowText(model.Scrollback()[0]));
	model.SetAlternateScreen(false);
	ASSERT_EQ(3u, model.Rows().size());
	EXPECT_EQ(L"1", RowText(model.Rows()[0]));
	EXPECT_EQ(L"3", RowText(model.Rows()[2]));
	EXPECT_EQ(2u, model.CursorRow());
	EXPECT_EQ(1u, model.CursorColumn());
	model.RestoreCursor();
	EXPECT_EQ(1u, model.CursorRow());
	EXPECT_EQ(L"2", RowText(model.Rows()[model.CursorRow()]));
}

TEST(TerminalModel, ResizeUnderTheAlternateScreenResetsTheMainScreenScrollRegion)
{
	// xterm.js resizes both buffers and resets each one's scroll region, so a
	// DECSTBM region set before a TUI started cannot outlive a resize.  A line
	// feed on the last row must then scroll the whole screen into history.
	for( const std::size_t rows : { std::size_t{ 3 }, std::size_t{ 8 } } ) {
		terminal::TerminalModel model(4, 6);
		model.SetScrollRegion(1, 3);
		model.SetAlternateScreen(true);
		model.Resize(4, rows);
		model.SetAlternateScreen(false);
		model.SetCursorPosition(0, 0);
		model.Print(U'T');
		model.SetCursorPosition(0, rows - 1);
		model.ExecuteControl(L'\n');

		ASSERT_EQ(1u, model.ScrollbackSize()) << rows;
		EXPECT_EQ(L"T", RowText(model.Scrollback()[0])) << rows;
	}
}

TEST(TerminalModel, EraseAndScrollBlanksUseCurrentBackgroundRendition)
{
	terminal::TerminalModel model(5, 2);
	const auto background = terminal::TerminalColor::Rgb(12, 34, 56);
	model.SetBackground(background);
	model.Print(U'X');
	model.EraseLine(2);
	for( std::size_t column = 0; column < model.Columns(); ++column ) {
		EXPECT_EQ(background, model.Rows()[0].AttributesAt(column).Background());
	}
	model.SetScrollRegion(0, 1);
	model.ScrollUp(1);
	for( std::size_t column = 0; column < model.Columns(); ++column ) {
		EXPECT_EQ(background, model.Rows()[1].AttributesAt(column).Background());
	}
}

TEST(TerminalModel, ReportsOnlyDirtyVisibleRowsAndClearsTheSet)
{
	terminal::TerminalModel model(8, 3);
	EXPECT_EQ(3u, model.ConsumeDirtyRows().size());
	EXPECT_TRUE(model.ConsumeDirtyRows().empty());
	model.SetCursorPosition(0, 1);
	model.Print(U'x');
	const auto dirty = model.ConsumeDirtyRows();
	ASSERT_EQ(1u, dirty.size());
	EXPECT_EQ(1u, dirty[0]);
}

TEST(TerminalModel, KeepsAttributesAsContiguousRuns)
{
	terminal::TerminalModel model(6, 1);
	model.SetForeground(terminal::TerminalColor::Indexed(1));
	model.Print(U'a');
	model.Print(U'b');
	model.ResetAttributes();
	model.Print(U'c');
	ASSERT_EQ(2u, model.Rows()[0].AttributeRuns().size());
	EXPECT_EQ(2u, model.Rows()[0].AttributeRuns()[0].Length());
	EXPECT_EQ(terminal::TerminalColor::Indexed(1), model.Rows()[0].AttributesAt(0).Foreground());
	EXPECT_EQ(terminal::TerminalColorKind::Default, model.Rows()[0].AttributesAt(2).Foreground().kind);
}

TEST(TerminalModel, AlternatingAttributesRemainContiguousRunsWithConstantTimeCellLookup)
{
	constexpr std::size_t columns = 120;
	terminal::TerminalModel model(columns, 1);
	for( std::size_t column = 0; column < columns; ++column ) {
		model.SetForeground(terminal::TerminalColor::Indexed(static_cast<std::uint8_t>(column % 2 == 0 ? 1 : 2)));
		model.Print(U'x');
	}

	const auto& row = model.Rows()[0];
	ASSERT_EQ(columns, row.AttributeRuns().size());
	ASSERT_EQ(columns, row.DenseAttributes().size());
	for( std::size_t column = 0; column < columns; ++column ) {
		EXPECT_EQ(column, row.AttributeRuns()[column].Start());
		EXPECT_EQ(1u, row.AttributeRuns()[column].Length());
		EXPECT_EQ(terminal::TerminalColor::Indexed(static_cast<std::uint8_t>(column % 2 == 0 ? 1 : 2)),
			row.AttributesAt(column).Foreground());
	}
}

TEST(TerminalModel, CapsFiveThousandRowsOfOneHundredTwentyColumnAttributeStorage)
{
	constexpr std::size_t columns = 120;
	constexpr std::size_t scrollbackLines = 5000;
	terminal::TerminalModel model(columns, 1, scrollbackLines);
	for( std::size_t line = 0; line <= scrollbackLines; ++line ) {
		model.Print(U'x');
		model.ExecuteControl(L'\r');
		model.ExecuteControl(L'\n');
	}

	ASSERT_EQ(scrollbackLines, model.ScrollbackSize());
	EXPECT_EQ(scrollbackLines, model.ScrollbackLimit());
	for( const auto& row : model.Scrollback() ) {
		EXPECT_EQ(columns, row.Columns());
		EXPECT_EQ(1u, row.StoredCells().size());
		EXPECT_LT(row.StoredCells().capacity(), columns);
		EXPECT_EQ(0u, row.DenseAttributes().capacity());
		EXPECT_EQ(L"x", row.CellAt(0).Text());
		EXPECT_TRUE(row.CellAt(columns - 1).Text().empty());
		EXPECT_EQ(terminal::TerminalAttributes{}, row.AttributesAt(columns - 1));
		EXPECT_EQ(1u, row.AttributeRuns().size());
		EXPECT_EQ(columns, row.AttributeRuns().front().Length());
	}

	// Reuse a history slot. A written space and a wide continuation are
	// physical cells; an erased background extends to the logical margin.
	model.Print(U' ');
	model.Print(U'\u65e5');
	model.SetBackground(terminal::TerminalColor::Indexed(4));
	model.EraseLine(0);
	model.ExecuteControl(L'\r');
	model.ExecuteControl(L'\n');
	const auto& newest = model.Scrollback()[scrollbackLines - 1];
	ASSERT_EQ(3u, newest.StoredCells().size());
	EXPECT_EQ(L" ", newest.CellAt(0).Text());
	EXPECT_EQ(2u, newest.CellAt(1).width);
	EXPECT_TRUE(newest.CellAt(2).continuation);
	EXPECT_EQ(terminal::TerminalAttributes{}, newest.AttributesAt(2));
	EXPECT_EQ(4u, newest.AttributesAt(3).Background().value);
	EXPECT_EQ(4u, newest.AttributesAt(columns - 1).Background().value);
	EXPECT_EQ(terminal::TerminalAttributes{}, newest.AttributesAt(columns));
	EXPECT_EQ(columns, model.Rows()[0].DenseAttributes().size());
}

TEST(TerminalModel, RecyclesAlternatingLinesButReleasesOldCellAndColorBursts)
{
	terminal::TerminalModel model(120, 1, 1);
	const auto write = [&](std::size_t count) {
		for( std::size_t i = 0; i < count; ++i ) {
			if( count == 120 ) model.SetForeground(terminal::TerminalColor::Indexed(i % 8));
			model.Print(U'x');
		}
		model.ResetAttributes();
		model.ExecuteControl(L'\r');
		model.ExecuteControl(L'\n');
	};
	write(120);
	const auto& slot = model.Scrollback()[0];
	const auto cells = slot.StoredCells().data();
	const auto runs = slot.AttributeRuns().data();
	write(24);
	write(120);
	EXPECT_EQ(cells, slot.StoredCells().data());
	EXPECT_EQ(runs, slot.AttributeRuns().data());
	EXPECT_EQ(7u, slot.AttributesAt(119).Foreground().value);
	write(24);
	write(24);
	EXPECT_LT(slot.StoredCells().capacity(), 120u);
	EXPECT_LT(slot.AttributeRuns().capacity(), 120u);
	EXPECT_EQ(120u, slot.Columns());
	EXPECT_EQ(L"x", slot.CellAt(23).Text());
	EXPECT_TRUE(slot.CellAt(24).Text().empty());
	EXPECT_EQ(terminal::TerminalAttributes{}, slot.AttributesAt(119));
}

TEST(TerminalModel, ProcessesOneMillionScrollbackLinesWithBoundedResizeStorage)
{
	constexpr std::size_t columns = 8;
	constexpr std::size_t rows = 4;
	constexpr std::size_t lines = 1'000'000;
	terminal::TerminalModel model(columns, rows, terminal::TerminalModel::kMaxScrollbackLines);
	const auto begin = std::chrono::steady_clock::now();
	for( std::size_t line = 0; line < lines; ++line ) {
		model.Print(U'x');
		model.ExecuteControl(L'\r');
		model.ExecuteControl(L'\n');
	}
	const auto elapsed = std::chrono::steady_clock::now() - begin;

	EXPECT_LT(elapsed, std::chrono::seconds(60));
	ASSERT_EQ(terminal::TerminalModel::kMaxScrollbackLines, model.ScrollbackSize());
	ASSERT_EQ(terminal::TerminalModel::kMaxScrollbackLines, model.ScrollbackLimit());
	for( const auto& row : model.Scrollback() ) {
		EXPECT_EQ(columns, row.Columns());
		EXPECT_EQ(1u, row.StoredCells().size());
		EXPECT_EQ(0u, row.DenseAttributes().capacity());
		EXPECT_EQ(1u, row.AttributeRuns().size());
	}

	// A terminal resize must update retained history as well as the visible
	// screen.  This remains bounded by the same fixed row count and must not
	// allocate a second million-line representation.
	model.Resize(16, 6);
	for( const auto& row : model.Scrollback() ) {
		EXPECT_EQ(16u, row.Columns());
		EXPECT_LE(row.StoredCells().size(), 1u);
		EXPECT_EQ(0u, row.DenseAttributes().capacity());
	}
	model.Resize(4, 2);
	EXPECT_LE(model.ScrollbackSize(), terminal::TerminalModel::kMaxScrollbackLines);
	for( const auto& row : model.Scrollback() ) {
		EXPECT_EQ(4u, row.Columns());
		EXPECT_LE(row.StoredCells().size(), 1u);
		EXPECT_EQ(0u, row.DenseAttributes().capacity());
	}
}

} // namespace
