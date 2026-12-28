/*
	Copyright (C) 2023, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "pch.h"
#include "charset/codechecker.h"

TEST(JapaneseTrailBytes, ShiftJisAndEucRangesRemainDistinctForEveryByte)
{
	for (int byte = 0; byte <= 0xff; ++byte) {
		SCOPED_TRACE(byte);
		const bool sjis = (byte >= 0x40 && byte <= 0x7e) || (byte >= 0x80 && byte <= 0xfc);
		EXPECT_EQ(sjis, my_iskanji2(0x8100 | byte) != 0);
		const char supplemental[] = { static_cast<char>(0x8f), static_cast<char>(0xa1), static_cast<char>(byte) };
		const char halfWidth[] = { static_cast<char>(0x8e), static_cast<char>(byte) };
		const bool full = byte >= 0xa1 && byte <= 0xfe;
		EXPECT_EQ(full, IsEucjpZen(supplemental + 1));
		EXPECT_EQ(full, IsEucjpSupplemtal(supplemental));
		EXPECT_EQ(byte >= 0xa1 && byte <= 0xdf, IsEucjpHankata(halfWidth));
	}
}

TEST(ConvertToUtf32, SurrogatePair)
{
	// 絵文字　男性のシンボル
	const auto& s = L"\U0001f6b9";
	EXPECT_EQ(0x1f6b9, ConvertToUtf32(s));
}

TEST(ConvertToUtf32, VariationSelector)
{
	// 異体字セレクタ　VS17
	const auto& s = L"\U000e0100";
	EXPECT_EQ(0xe0100, ConvertToUtf32(s));
}

TEST(ConvertToUtf32, BinaryOnSurrogate)
{
	// 独自仕様　変換できない文字は1byteずつ下位サロゲートに詰める
	const auto& s = L"\xdcff";
	EXPECT_EQ(0, ConvertToUtf32(s));
}

TEST(IsVariationSelector, VariationSelectorCheck)
{
	// 異体字セレクタ開始
	const auto& vs1 = L"\U000E0100";
	EXPECT_TRUE(IsVariationSelector(vs1));

	// 異体字セレクタ終了
	const auto& vs2 = L"\U000E01EF";
	EXPECT_TRUE(IsVariationSelector(vs2));

	// 非該当文字列
	const auto& notvs1 = L"";
	EXPECT_FALSE(IsVariationSelector(notvs1));
	const auto& notvs2 = L"\xDB40";
	EXPECT_FALSE(IsVariationSelector(notvs2));
	const auto& notvs3 = L"\U000E00FF";
	EXPECT_FALSE(IsVariationSelector(notvs3));
	const auto& notvs4 = L"\U000E01F0";
	EXPECT_FALSE(IsVariationSelector(notvs4));
}
