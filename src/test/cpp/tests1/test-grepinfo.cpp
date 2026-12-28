/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include <tchar.h>
#include <Windows.h>

#include "basis/GrepInfo.h"
#include "grep/CGrepEnumFileBase.h"
#include "remote/presentation/RemoteGrepDialog.h"

/*!
 * @brief 等価比較演算子のテスト
 *  初期値同士の等価比較を行う
 */
TEST(GrepInfo, operatorEqualSame)
{
	GrepInfo value, other;
	ASSERT_EQ(value, other);
}

/*!
 * @brief 等価比較演算子のテスト
 *  自分自身との等価比較を行う
 */
TEST(GrepInfo, operatorEqualBySelf)
{
	GrepInfo value;
	ASSERT_EQ(value, value);
}

/*!
 * @brief 否定の等価比較演算子のテスト
 *  メンバの値を変えて、等価比較を行う
 *
 *  合格条件：メンバの値が1つでも違ったら不一致を検出できること。
 */
TEST(GrepInfo, operatorNotEqual)
{
	const GrepInfo original;
	for( const auto argument : { GrepInfo::Argument::Key, GrepInfo::Argument::Replacement,
		GrepInfo::Argument::Files, GrepInfo::Argument::Folder } ) {
		GrepInfo changed;
		changed.SetArgument(argument, L"ぐれっぷ");
		EXPECT_NE(original, changed);
	}
	GrepInfo empty;
	empty.SetArgument(GrepInfo::Argument::Replacement, L"");
	EXPECT_NE(original, empty);
	for( const auto flag : std::wstring_view(L"RLWXUHSPN23FBDCO") ) {
		GrepInfo changed;
		changed.ApplyFlags({&flag, 1});
		EXPECT_NE(original, changed) << static_cast<int>(flag);
	}
	GrepInfo encoded;
	encoded.SetEncoding(CODE_EUC);
	EXPECT_NE(original, encoded);
}

/*!
 * @brief 等価比較演算子のテスト
 *  期待結果EQ,期待結果NEでは判定できない、逆条件のテストを行う
 */
TEST(GrepInfo, operatorEqualAndNotEqual)
{
	// 初期値同士の比較(等価になる)
	GrepInfo v1, v2;

	EXPECT_TRUE(v1 == v2);
	EXPECT_FALSE(v1 != v2);

	// 初期値と値を変えた値の比較(不一致になる)
	v2.ApplyFlags(L"O");
	EXPECT_FALSE(v1 == v2);
	EXPECT_TRUE(v1 != v2);
}

TEST(GrepInfo, UnescapesDoubledQuotesOnlyWithinTheArgument)
{
	GrepInfo options;
	const std::wstring_view token = L"a\"\"b-suffix";
	options.SetArgument(GrepInfo::Argument::Key, token.substr(0, 4));
	options.SetArgument(GrepInfo::Argument::Files, L"*.cpp");
	options.SetArgument(GrepInfo::Argument::Folder, L"C:\\work");
	EXPECT_STREQ(L"a\"b", options.Key().GetStringPtr());
	EXPECT_STREQ(L"*.cpp", options.Files().GetStringPtr());
	EXPECT_STREQ(L"C:\\work", options.Folder().GetStringPtr());
	EXPECT_FALSE(options.Replacement());
	options.SetArgument(GrepInfo::Argument::Replacement, L"\"\"\"\"");
	ASSERT_TRUE(options.Replacement());
	EXPECT_STREQ(L"\"\"", options.Replacement()->GetStringPtr());
}

TEST(GrepEnumKeys, ReplacingPatternsDiscardsAbsoluteExclusions)
{
	CGrepEnumKeys keys;
	ASSERT_EQ(0, keys.SetFileKeys(L"*.txt;*.txt;!temp;!C:\\skip.txt;#cache;#D:\\build"));
	EXPECT_EQ(VGrepEnumKeys{ L"*.txt" }, keys.SearchFileKeys());
	EXPECT_EQ((VGrepEnumKeys{ L"temp", L"C:\\skip.txt" }), keys.GetExcludeFiles());
	EXPECT_EQ((VGrepEnumKeys{ L"cache", L"D:\\build" }), keys.GetExcludeFolders());
	ASSERT_EQ(0, keys.SetFileKeys(L"*.cpp"));
	EXPECT_TRUE(keys.GetExcludeFiles().empty());
	EXPECT_TRUE(keys.GetExcludeFolders().empty());
	EXPECT_EQ(VGrepEnumKeys{ L"*.cpp" }, keys.SearchFileKeys());
}

TEST(GrepEnumOptions, IgnoresOnlySelectedAttributes)
{
	const CGrepEnumOptions options(true, false, true);
	EXPECT_FALSE(CGrepEnumOptions{}.Ignores(FILE_ATTRIBUTE_HIDDEN));
	EXPECT_FALSE(options.Ignores(FILE_ATTRIBUTE_READONLY));
	EXPECT_TRUE(options.Ignores(FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_READONLY));
	EXPECT_TRUE(options.Ignores(FILE_ATTRIBUTE_HIDDEN));
}

TEST(RemoteGrepInput, ConvertsQuotedBasenamesAndExclusionsWithoutWindowsPathProcessing)
{
	const remote::RemoteConnectionOptions owner{ remote::RemoteKind::Wsl, L"Linux", L"/Repo" };
	const remote::window::RemoteGrepInput fields{
		.text = L"(名前)", .replacement = L"$1-x", .folder = L"/Repo/資料 #1",
		.files = L"*.cpp;\"two words?.h\";!local*;#build", .excludeFiles = L"*.bak,*.obj",
		.excludeFolders = L"generated;cache", .encoding = CODE_SJIS, .recursive = false,
		.matchCase = true, .wholeWord = true, .regex = true,
	};
	const auto actual = fields.Query(owner);
	ASSERT_TRUE(actual);
	workbench::search::SearchQuery expected;
	expected.SetText(L"(名前)");
	expected.SetReplaceText(L"$1-x");
	expected.SetMatchCase(true);
	expected.SetUseRegex(true);
	expected.SetEncoding(workbench::search::SearchEncoding::Cp932);
	expected.SetFileScope(L"資料 #1", { L"*.cpp", L"two words?.h" },
		{ L"local*", L"*.bak", L"*.obj" }, { L"build", L"generated", L"cache" }, false);
	EXPECT_EQ(expected, *actual);
	EXPECT_FALSE(actual->WholeWord());
}

TEST(RemoteGrepInput, BindsOnlyAnExplicitDirectoryInsideTheDisplayedRoot)
{
	const remote::RemoteConnectionOptions owner{ remote::RemoteKind::Ssh, L"target", L"/Repo" };
	const auto parse = [&](std::wstring_view folder) {
		return remote::window::RemoteGrepInput{ .text = L"x", .folder = folder, .files = L"*.*" }.Query(owner);
	};
	for (const auto* folder : { L"", L"/", L"/repo", L"/Repository", L"/Repo/../other", L"../Repo",
		L".git", L"src/.git/hooks", L"/Repo//src", L"C:\\repo", L"\\\\host\\share", L"file:///Repo" }) {
		EXPECT_FALSE(parse(folder)) << folder;
	}
	workbench::search::SearchQuery expected;
	expected.SetText(L"x");
	expected.SetFileScope(L"", { L"*" }, {}, {}, true);
	const auto root = parse(L"/Repo");
	ASSERT_TRUE(root);
	EXPECT_EQ(expected, *root);
	expected.SetFileScope(L"Src", { L"*" }, {}, {}, true);
	EXPECT_EQ(expected, parse(L"Src"));
	EXPECT_EQ(expected, parse(L"/Repo/Src"));
	const remote::RemoteConnectionOptions top{ remote::RemoteKind::Ssh, L"target", L"/" };
	const remote::window::RemoteGrepInput child{ .text = L"x", .folder = L"/Src", .files = L"*.*" };
	EXPECT_EQ(expected, child.Query(top));
}

TEST(RemoteGrepInput, MalformedOrOversizedConditionsNeverBroadenTheSearch)
{
	const remote::RemoteConnectionOptions owner{ remote::RemoteKind::Wsl, L"Linux", L"/Repo" };
	const auto parse = [&](std::wstring_view text, std::wstring_view replacement,
			std::wstring_view files, ECodeType encoding = CODE_AUTODETECT) {
		return remote::window::RemoteGrepInput{ .text = text, .replacement = replacement, .folder = L"/Repo",
			.files = files, .encoding = encoding }.Query(owner);
	};
	for (const auto* pattern : { L"!", L"#", L" ; ", L"\"bad", L"\"\"", L"src/*.cpp", L"*.cpp;!C:\\skip",
			L":HWND:00000000", L"#../other", L"dir\\path" }) {
		EXPECT_FALSE(parse(L"x", L"", pattern)) << pattern;
	}
	EXPECT_FALSE(parse(L"x", L"", std::wstring_view(L"*.h\0*.cpp", 9)));
	EXPECT_FALSE(parse(L"x", L"", std::wstring(256, L'x')));
	std::wstring list;
	for (int i = 0; i < 32; ++i) list += std::to_wstring(i) + L";";
	EXPECT_TRUE(parse(L"x", L"", list));
	EXPECT_FALSE(parse(L"x", L"", list + L"33"));
	EXPECT_FALSE(parse(L"x", L"", L"*", CODE_EUC));
	EXPECT_FALSE(parse(L"", L"x", L"*"));
	EXPECT_TRUE(parse(std::wstring(128, L'x'), std::wstring(4096, L'y'), L"*"));
	EXPECT_FALSE(parse(std::wstring(129, L'x'), L"", L"*"));
	EXPECT_FALSE(parse(L"x", std::wstring(4097, L'y'), L"*"));
}
