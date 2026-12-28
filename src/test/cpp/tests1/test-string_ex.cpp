/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include <tchar.h>
#include <Windows.h>

#include <stdexcept>

#include "basis/primitive.h"
#include "util/string_ex.h"

/*!
	@brief 旧コード互換用。可能であれば使わないでください。

	代替関数は strnlen か std::char_traits<char>::length です。
 */
TEST(string_ex, auto_strlenA)
{
	ASSERT_EQ(3, auto_strlen("abc"));
}

/*!
	@brief 旧コード互換用。可能であれば使わないでください。

	代替関数は wcsnlen か std::char_traits<wchar_t>::length です。
 */
TEST(string_ex, auto_strlenW)
{
	ASSERT_EQ(3, auto_strlen(L"abc"));
}

/*!
	@brief 旧コード互換用。可能であれば使わないでください。

	代替関数はないのでロジックを見直してください。
 */
TEST(string_ex, auto_strchrA)
{
	constexpr const char test_data[] = "abc";
	ASSERT_EQ(&test_data[1], auto_strchr(test_data, test_data[1]));
}

/*!
	@brief 旧コード互換用。可能であれば使わないでください。

	代替関数はないのでロジックを見直してください。
 */
TEST(string_ex, auto_strchrW)
{
	constexpr const wchar_t test_data[] = L"abc";
	ASSERT_EQ(&test_data[1], auto_strchr(test_data, test_data[1]));
}

TEST(string_ex, BoundedPrintfCountsElementsAndProtectsAdjacentStorage)
{
	char narrow[] = "#.....!";
	auto* const destination = narrow + 1;
	EXPECT_EQ(4, auto_sprintf_s(destination, 5, "%s-%d", "ab", 7));
	EXPECT_STREQ("ab-7", destination);
	EXPECT_EQ(-1, auto_sprintf_s(destination, 5, "%s-%d", "xyz", 8));
	EXPECT_STREQ("xyz-", destination);
	EXPECT_EQ('\0', narrow[5]);
	EXPECT_EQ('#', narrow[0]);
	EXPECT_EQ('!', narrow[6]);

	wchar_t wide[] = L"#.....!";
	const std::span<WCHAR> part{ wide + 1, 5 };
	const std::wstring label = L"ab";
	EXPECT_EQ(4, auto_sprintf_s(part, L"%ls:%d", label.c_str(), 1));
	EXPECT_STREQ(L"ab:1", part.data());
	EXPECT_EQ(-1, auto_sprintf_s(part, L"%ls:%d", label.c_str(), 23));
	EXPECT_STREQ(L"ab:2", part.data());
	EXPECT_EQ(L'\0', wide[5]);
	EXPECT_EQ(L'#', wide[0]);
	EXPECT_EQ(L'!', wide[6]);
}

TEST(string_ex, BoundedPrintfPreservesArraySpanAndExplicitCountCalls)
{
	char narrow[8]{};
	EXPECT_EQ(3, auto_sprintf_s(narrow, "%s%d", "ab", 7));
	EXPECT_STREQ("ab7", narrow);
	EXPECT_EQ(1, auto_sprintf_s(std::span<ACHAR>{ narrow }, "%%"));
	EXPECT_STREQ("%", narrow);

	wchar_t wide[8]{};
	EXPECT_EQ(7, auto_sprintf_s(wide, std::size(wide), L"%d.%d.%d.%d", 1, 2, 3, 4));
	EXPECT_STREQ(L"1.2.3.4", wide);
	EXPECT_EQ(5, auto_sprintf_s(wide, L"%ls%ls%ls%ls%ls", L"a", L"b", L"c", L"d", L"e"));
	EXPECT_STREQ(L"abcde", wide);
	EXPECT_EQ(5, auto_sprintf_s(wide, std::size(wide), L"%*.*ls", 5, 3, L"abcd"));
	EXPECT_STREQ(L"  abc", wide);
	EXPECT_EQ(-1, auto_sprintf_s(wide, 1, L"%ls", L"z"));
	EXPECT_EQ(L'\0', wide[0]);
	EXPECT_EQ(L' ', wide[1]);
}

TEST(string_ex, WideCharacterSearchBorrowsTheMatchingPosition)
{
	wchar_t data[] = L"abc";
	const wchar_t* const readOnly = data;
	EXPECT_EQ(nullptr, auto_strchr(readOnly, L'd'));
	EXPECT_EQ(data + 3, auto_strchr(readOnly, L'\0'));
	wchar_t* const match = auto_strchr(data, L'b');
	ASSERT_EQ(data + 1, match);
	*match = L'd';
	EXPECT_EQ(match, auto_strchr(readOnly, L'd'));
}

/*!
	@brief 旧コード互換用。使わないでください。

	代替関数は snprintf_s か auto_snprintf_s です。
	可能であれば 非Unicodeな文字列 を扱うコードを書かないでください。
 */
TEST(string_ex, auto_sprintfA)
{
	char szText[_MAX_PATH];
	EXPECT_EQ(8, auto_sprintf(szText, "%s-%d", "test", 101));
	ASSERT_STREQ("test-101", szText);

	char shortText[5]{};
	EXPECT_EQ(-1, auto_sprintf(shortText, "%s-%d", "test", 101));
	EXPECT_STREQ("test", shortText);
}

/*!
	@brief 旧コード互換用。使わないでください。

	代替関数は strprintf か _swnprintf_s か auto_snprintf_s です。
 */
TEST(string_ex, auto_sprintfW)
{
	wchar_t szText[_MAX_PATH];
	auto_sprintf(szText, L"%s-%d", L"test", 101);
	ASSERT_STREQ(L"test-101", szText);
}

/*!
	@brief 独自定義のフォーマット関数。

	C関数をC++に移植する作業を簡便化する目的で作成。
	CRT関数sprintf_sに関する注意点が全て当てはまるので注意。
	例)
		"%b" など、未定義のフォーマット識別子を指定すると落ちます。
		フォーマットと引数の整合がとれていないとAV例外で落ちます。
 */
TEST(string_ex, strprintf)
{
	std::wstring text = strprintf(L"%s-%d", L"test", 101);
	ASSERT_STREQ(L"test-101", text.c_str());
}

/*!
	@brief 独自定義のフォーマット関数(C-Style風)。
 */
TEST(string_ex, strprintfReusesReservedCapacityAndKeepsInteriorNulls)
{
	std::wstring wide;
	wide.reserve(512);
	EXPECT_EQ(3, strprintf(wide, L"A%lcB", 0));
	EXPECT_EQ(std::wstring(L"A\0B", 3), wide);
	EXPECT_EQ(5, strprintf(wide, L"%ls", L"again"));
	EXPECT_EQ(L"again", wide);

	std::string narrow;
	narrow.reserve(512);
	EXPECT_EQ(3, strprintf(narrow, "A%cB", 0));
	EXPECT_EQ(std::string("A\0B", 3), narrow);
	EXPECT_EQ(0, strprintf(narrow, "%s", ""));
	EXPECT_TRUE(narrow.empty());
}

TEST(string_ex, strprintfWOutputToArg)
{
	std::wstring text(1024, L'\0');
	strprintf(text, L"%s-%d", L"test", 101);
	ASSERT_STREQ(L"test-101", text.c_str());
}

/*!
	@brief 独自定義のフォーマット関数(C-Style風)。
 */
TEST(string_ex, strprintfAOutputToArg)
{
	std::string text(1024, '\0');
	strprintf(text, "%ls-of-active-codepage-%d", L"test", 101);
	ASSERT_STREQ("test-of-active-codepage-101", text.c_str());
}

/*!
	@brief 独自定義のフォーマット関数(空文字出力テスト)。
 */
TEST(string_ex, strprintfEmpty)
{
	std::wstring text = strprintf(L"%hs", "");
	ASSERT_TRUE(text.empty());
}

/*!
	@brief 独自定義のフォーマット関数(C-Style風)。

	バッファが極端に小さい場合の確認。
	wtd::wstringのスモールバッファは7文字分。
 */
TEST(string_ex, strprintfW_small_output)
{
	std::wstring text = strprintf(L"");
	EXPECT_STREQ(L"", text.c_str());

	text = strprintf(L"%d", 1);
	EXPECT_STREQ(L"1", text.c_str());

	text = strprintf(L"%d", 12);
	EXPECT_STREQ(L"12", text.c_str());

	text = strprintf(L"%d", 123);
	EXPECT_STREQ(L"123", text.c_str());

	text = strprintf(L"%d", 1234);
	EXPECT_STREQ(L"1234", text.c_str());

	text = strprintf(L"%d", 12345);
	EXPECT_STREQ(L"12345", text.c_str());

	text = strprintf(L"%d", 123456);
	EXPECT_STREQ(L"123456", text.c_str());

	text = strprintf(L"%d", 1234567);
	EXPECT_STREQ(L"1234567", text.c_str());
}

/*!
	@brief 独自定義のフォーマット関数(C-Style風)。

	バッファが極端に小さい場合の確認
	wtd::stringのスモールバッファは15文字分。
 */
TEST(string_ex, strprintfA_small_output)
{
	std::string text = strprintf("");
	EXPECT_STREQ("", text.c_str());

	text = strprintf("%d", 1);
	EXPECT_STREQ("1", text.c_str());

	text = strprintf("%d", 12);
	EXPECT_STREQ("12", text.c_str());

	text = strprintf("%d", 123);
	EXPECT_STREQ("123", text.c_str());

	text = strprintf("%d", 1234);
	EXPECT_STREQ("1234", text.c_str());

	text = strprintf("%d", 12345);
	EXPECT_STREQ("12345", text.c_str());

	text = strprintf("%d", 123456);
	EXPECT_STREQ("123456", text.c_str());

	text = strprintf("%d", 1234567);
	EXPECT_STREQ("1234567", text.c_str());

	text = strprintf("%d", 12345678);
	EXPECT_STREQ("12345678", text.c_str());

	text = strprintf("%d", 123456789);
	EXPECT_STREQ("123456789", text.c_str());

	text = strprintf("%d", 1234567890);
	EXPECT_STREQ("1234567890", text.c_str());

	text = strprintf("1234567890%d", 1);
	EXPECT_STREQ("12345678901", text.c_str());

	text = strprintf("1234567890%d", 12);
	EXPECT_STREQ("123456789012", text.c_str());

	text = strprintf("1234567890%d", 123);
	EXPECT_STREQ("1234567890123", text.c_str());

	text = strprintf("1234567890%d", 1234);
	EXPECT_STREQ("12345678901234", text.c_str());

	text = strprintf("1234567890%d", 12345);
	EXPECT_STREQ("123456789012345", text.c_str());

	text = strprintf("1234567890%d", 123456);
	EXPECT_STREQ("1234567890123456", text.c_str());
}

/*!
	@brief 標準文字列をu8文字列に変換する。
 */
TEST(string_ex, wcstou8s)
{
	// wcs→u8変換ができること
	ASSERT_STREQ(wcstou8s(L"This is 運命").data(), reinterpret_cast<const char*>(u8"This is 運命"));

	// 空文字列も問題なく変換できること
	ASSERT_STREQ(wcstou8s(L"").data(), reinterpret_cast<const char*>(u8""));
}

/*!
	@brief u8文字列を標準文字列に変換する。
 */
TEST(string_ex, u8stowcs)
{
	// u8→wcs変換ができること
	ASSERT_STREQ(u8stowcs(reinterpret_cast<const char*>(u8"This is 運命")).data(), L"This is 運命");

	// 空文字列も問題なく変換できること
	ASSERT_STREQ(u8stowcs(reinterpret_cast<const char*>(u8"")).data(), L"");
}

/*!
	@brief 独自定義の文字列比較関数。
 */
TEST(string_ex, strncmp_literal)
{
	constexpr const char test_data1[] = "abc";
	constexpr const char test_data2[] = "abc";
	constexpr const char test_data3[] = "xyz";
	ASSERT_EQ(0, strncmp_literal(test_data1, test_data2));
	ASSERT_GT(0, strncmp_literal(test_data1, test_data3));
	ASSERT_LT(0, strncmp_literal(test_data3, test_data1));
}

/*!
	@brief 独自定義の文字列比較関数。
 */
TEST(string_ex, wcsncmp_literal)
{
	constexpr const wchar_t test_data1[] = L"abc";
	constexpr const wchar_t test_data2[] = L"abc";
	constexpr const wchar_t test_data3[] = L"xyz";
	ASSERT_EQ(0, wcsncmp_literal(test_data1, test_data2));
	ASSERT_GT(0, wcsncmp_literal(test_data1, test_data3));
	ASSERT_LT(0, wcsncmp_literal(test_data3, test_data1));
}

/*!
	@brief 独自定義の文字列比較関数。
 */
TEST(string_ex, strnicmp_literal)
{
	constexpr const char test_data1[] = "abc";
	constexpr const char test_data2[] = "ABC";
	constexpr const char test_data3[] = "XYZ";
	ASSERT_EQ(0, strnicmp_literal(test_data1, test_data2));
	ASSERT_GT(0, strnicmp_literal(test_data1, test_data3));
	ASSERT_LT(0, strnicmp_literal(test_data3, test_data1));
}

/*!
	@brief 独自定義の文字列比較関数。
 */
TEST(string_ex, wcsnicmp_literal)
{
	constexpr const wchar_t test_data1[] = L"abc";
	constexpr const wchar_t test_data2[] = L"ABC";
	constexpr const wchar_t test_data3[] = L"XYZ";
	ASSERT_EQ(0, wcsnicmp_literal(test_data1, test_data2));
	ASSERT_GT(0, wcsnicmp_literal(test_data1, test_data3));
	ASSERT_LT(0, wcsnicmp_literal(test_data3, test_data1));
}
