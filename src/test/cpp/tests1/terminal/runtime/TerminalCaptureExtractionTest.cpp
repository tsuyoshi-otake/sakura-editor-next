/*! @file @brief Tests for bounded parsed terminal capture extraction. */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "StdAfx.h"

#include "terminal/runtime/TerminalCaptureExtraction.h"

#include <gtest/gtest.h>

#include <chrono>
#include <string_view>

namespace terminal {
namespace {

void PrintLine( TerminalModel& model, std::u32string_view text )
{
	for( const auto codepoint : text ) model.Print(codepoint);
	model.ExecuteControl(L'\r');
	model.ExecuteControl(L'\n');
}

TerminalCaptureExtractionRequest FullCapture( bool join = false, TerminalCaptureLimits limits = {} )
{
	return { -1000, 1000, {}, join, limits, std::chrono::steady_clock::now() + std::chrono::seconds(1) };
}

TEST(TerminalCaptureExtraction, SelectsRetainedHistoryAndVisibleRowsBeforeSerializing)
{
	TerminalModel model(6, 2, 4);
	PrintLine(model, U"one");
	PrintLine(model, U"two");
	for( const auto codepoint : std::u32string_view{ U"three" } ) model.Print(codepoint);

	const TerminalCaptureExtractionRequest request{ -1, 1, {},
		false, {}, FullCapture().deadline };
	const auto result = ExtractTerminalCapture(model, request);
	ASSERT_EQ(TerminalCaptureResultCode::Succeeded, result.Code());
	ASSERT_EQ(3U, result.Lines().size());
	EXPECT_EQ(-1, result.Lines()[0].FirstRow());
	EXPECT_EQ(u"one", result.Lines()[0].Text());
	EXPECT_EQ(u"two", result.Lines()[1].Text());
	EXPECT_EQ(u"three", result.Lines()[2].Text());
	EXPECT_FALSE(result.Truncated());
}

TEST(TerminalCaptureExtraction, SelectsDisjointDeltaRangesBeforeSerializing)
{
	TerminalModel model(8, 4);
	PrintLine(model, U"zero");
	PrintLine(model, U"one");
	PrintLine(model, U"two");
	for( const auto codepoint : std::u32string_view{ U"three" } ) model.Print(codepoint);

	const TerminalCaptureExtractionRequest request{ -1000, 1000, std::vector<TerminalRowRange>{ { 0, 0 }, { 2, 2 } },
		false, {}, FullCapture().deadline };
	const auto result = ExtractTerminalCapture(model, request);
	ASSERT_EQ(TerminalCaptureResultCode::Succeeded, result.Code());
	ASSERT_EQ(2U, result.Lines().size());
	EXPECT_EQ(0, result.Lines()[0].FirstRow());
	EXPECT_EQ(u"zero", result.Lines()[0].Text());
	EXPECT_EQ(2, result.Lines()[1].FirstRow());
	EXPECT_EQ(u"two", result.Lines()[1].Text());
}

TEST(TerminalCaptureExtraction, JoinsWrappedRowsAndPreservesCellPositions)
{
	TerminalModel model(4, 3);
	for( const auto codepoint : std::u32string_view{ U"ABCDEF" } ) model.Print(codepoint);
	const auto separate = ExtractTerminalCapture(model, FullCapture(false));
	ASSERT_GE(separate.Lines().size(), 2U);
	EXPECT_EQ(u"ABCD", separate.Lines()[0].Text());
	EXPECT_EQ(u"EF", separate.Lines()[1].Text());

	const auto joined = ExtractTerminalCapture(model, FullCapture(true));
	ASSERT_GE(joined.Lines().size(), 1U);
	EXPECT_EQ(u"ABCDEF  ", joined.Lines()[0].Text());
	EXPECT_TRUE(joined.Lines()[0].Joined());
	EXPECT_EQ(0, joined.Lines()[0].FirstRow());
	EXPECT_EQ(1, joined.Lines()[0].LastRow());
}

TEST(TerminalCaptureExtraction, ExcludesMainHistoryOnAlternateScreen)
{
	TerminalModel model(4, 2, 4);
	PrintLine(model, U"old");
	PrintLine(model, U"main");
	model.SetAlternateScreen(true);
	for( const auto codepoint : std::u32string_view{ U"alt" } ) model.Print(codepoint);

	const TerminalCaptureExtractionRequest request{ -1, 1000, {},
		false, {}, FullCapture().deadline };
	const auto result = ExtractTerminalCapture(model, request);
	ASSERT_EQ(TerminalCaptureResultCode::Succeeded, result.Code());
	ASSERT_FALSE(result.Lines().empty());
	EXPECT_EQ(0, result.Lines().front().FirstRow());
	EXPECT_EQ(u"alt", result.Lines().front().Text());
	EXPECT_TRUE(result.AlternateScreen());
}

TEST(TerminalCaptureExtraction, CountsWideAndAstralGraphemesWithoutContinuationDuplicates)
{
	TerminalModel model(8, 1);
	model.Print(U'\u65e5');
	model.Print(U'\U0001f600');
	const auto result = ExtractTerminalCapture(model, FullCapture(false));
	ASSERT_EQ(1U, result.Lines().size());
	EXPECT_EQ(u"\u65e5\U0001f600", result.Lines()[0].Text());
	EXPECT_EQ(3U, result.CodeUnits());
	EXPECT_EQ(8U, result.Utf8Bytes()); // 3 + 4 UTF-8 bytes plus LF.
}

TEST(TerminalCaptureExtraction, ReportsEachHardLimitWithoutReturningAnUnmarkedPartial)
{
	TerminalModel model(4, 3);
	PrintLine(model, U"aaaa");
	PrintLine(model, U"bbbb");
	for( const auto codepoint : std::u32string_view{ U"cccc" } ) model.Print(codepoint);

	const auto rows = FullCapture(false, { .maximumPhysicalRows = 1 });
	auto result = ExtractTerminalCapture(model, rows);
	EXPECT_TRUE(result.Truncated());
	EXPECT_EQ(TerminalCaptureTruncationReason::Rows, result.TruncationReason());

	const auto codeUnits = FullCapture(false, { .maximumCodeUnits = 3 });
	result = ExtractTerminalCapture(model, codeUnits);
	EXPECT_TRUE(result.Truncated());
	EXPECT_EQ(TerminalCaptureTruncationReason::CodeUnits, result.TruncationReason());

	const auto utf8 = FullCapture(false, { .maximumUtf8Bytes = 4 });
	result = ExtractTerminalCapture(model, utf8);
	EXPECT_TRUE(result.Truncated());
	EXPECT_EQ(TerminalCaptureTruncationReason::Utf8Bytes, result.TruncationReason());
}

TEST(TerminalCaptureExtraction, RejectsReversedRange)
{
	TerminalModel model(4, 2);
	const TerminalCaptureExtractionRequest request{ 1, 0, {},
		false, {}, FullCapture().deadline };
	const auto result = ExtractTerminalCapture(model, request);
	EXPECT_EQ(TerminalCaptureResultCode::InvalidRequest, result.Code());
	EXPECT_TRUE(result.Lines().empty());
}

} // namespace
} // namespace terminal
