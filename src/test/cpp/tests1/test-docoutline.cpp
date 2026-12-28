/*! @file */
/*
	Copyright (C) 2018-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include "doc/CDocOutline.h"
#include "doc/CEditDoc.h"
#include "doc/logic/CDocLine.h"
#include "docplus/CBookmarkManager.h"
#include "window/EditorTestSuite.hpp"
#include "workbench/outline/OutlineDocumentSnapshot.h"

#include "outline/CFuncInfo.h"
#include "outline/CFuncInfoArr.h"

#include "testing/CrtAllocHook.hpp"

namespace outline {

class LiveOutlineTest : public ::testing::Test, public window::EditorTestSuite {
protected:
	static void SetUpTestSuite() { SetUpEditor(); }
	static void TearDownTestSuite() { TearDownEditor(); }

	void TearDown() override
	{
		auto& common = pcShareData->GetDllShareDataPtr()->EditCommonSettings();
		common.m_sEdit.m_bEnableExtEol = m_originalExtendedEol;
		auto& outline = common.m_sOutline;
		outline.SetJumpOptions(outline.AutoCloseOnJump(), outline.FocusOnJump(), m_originalSkipBlank);
		std::copy(m_markers.begin(), m_markers.end(), common.m_sFormat.m_szMidashiKigou);
		auto& lines = pcEditDoc->m_cDocLineMgr;
		for (auto count = lines.GetLineCount(); count > m_initialLineCount; --count) {
			lines.DeleteLine(lines.GetDocLineBottom());
		}
	}

private:
	const CLogicInt m_initialLineCount = pcEditDoc->m_cDocLineMgr.GetLineCount();
	const std::array<wchar_t, 256> m_markers =
		std::to_array(pcShareData->GetDllShareDataPtr()->CommonSettings().m_sFormat.m_szMidashiKigou);
	const bool m_originalExtendedEol = pcShareData->GetDllShareDataPtr()->CommonSettings().m_sEdit.m_bEnableExtEol;
	const BOOL m_originalSkipBlank = pcShareData->GetDllShareDataPtr()->CommonSettings().m_sOutline.SkipBlankBookmarks();
};

TEST_F(LiveOutlineTest, HidingMemberDeclarationsKeepsTheFollowingGlobalDeclaration)
{
	auto& lines = pcEditDoc->m_cDocLineMgr;
	const auto first = lines.GetLineCount();
	for (const std::wstring_view text : { L"struct Sample {\r\n", L"  void member();\r\n",
		L"};\r\n", L"void standalone();\r\n" }) {
		auto* line = lines.AddNewLine();
		ASSERT_NE(nullptr, line);
		line->SetDocLineString(text.data(), static_cast<int>(text.size()), true);
	}
	auto& outline = pcEditDoc->m_cDocOutline;
	auto type = OUTLINE_CPP;
	CFuncInfoArr all;
	outline.MakeFuncList_C(&all, type, CDocOutline::MemberDeclarations::Include);
	CFuncInfoArr skipped;
	outline.MakeFuncList_C(&skipped, type, CDocOutline::MemberDeclarations::Skip);
	ASSERT_EQ(skipped.GetNum() + 1, all.GetNum());
	ASSERT_GT(skipped.GetNum(), 0);
	EXPECT_EQ(first + CLogicInt(2), all.GetAt(all.GetNum() - 2)->m_nFuncLineCRLF);
	EXPECT_EQ(first + CLogicInt(4), skipped.GetAt(skipped.GetNum() - 1)->m_nFuncLineCRLF);
}

TEST_F(LiveOutlineTest, RuleLimitCountsEachKeyOnTheFinalLine)
{
	class RuleFile final {
	public:
		~RuleFile() { if (m_name[0]) ::DeleteFileW(m_name); }
		bool Create()
		{
			wchar_t directory[MAX_PATH]{};
			const DWORD length = ::GetTempPathW(MAX_PATH, directory);
			if (!length || length >= MAX_PATH || !::GetTempFileNameW(directory, L"sor", 0, m_name)) {
				return false;
			}
			std::ofstream out(std::filesystem::path(m_name), std::ios::binary | std::ios::trunc);
			out << ";Title=Headings\r\n";
			for (int i = 0; i < 1023; ++i) out << "#,";
			out << "include,overflow /// Level,Lv=1\r\n";
			out.close();
			return out.good();
		}
		const wchar_t* Path() const noexcept { return m_name; }
	private:
		wchar_t m_name[MAX_PATH]{};
	} file;
	ASSERT_TRUE(file.Create());
	for (const std::wstring_view text : { L"  include last\r\n", L"overflow ignored\r\n" }) {
		auto* line = pcEditDoc->m_cDocLineMgr.AddNewLine();
		ASSERT_NE(nullptr, line);
		line->SetDocLineString(text.data(), static_cast<int>(text.size()), true);
	}
	CFuncInfoArr entries;
	std::wstring title;
	pcEditDoc->m_cDocOutline.MakeFuncList_RuleFile(&entries, file.Path(), title);
	EXPECT_EQ(L"Headings", title);
	ASSERT_EQ(1, entries.GetNum());
	EXPECT_STREQ(L"include last", entries.GetAt(0)->m_cmemFuncName.GetStringPtr());
}

TEST_F(LiveOutlineTest, PythonAndBookmarksReadTheCurrentPassSettings)
{
	auto& lines = pcEditDoc->m_cDocLineMgr;
	const auto first = lines.GetLineCount();
	for (const std::wstring_view text : { L"value = 'open\u2028", L"def conditional():\r\n", L"def common():\r\n", L"\r\n" }) {
		auto* line = lines.AddNewLine();
		ASSERT_NE(nullptr, line);
		line->SetDocLineString(text.data(), static_cast<int>(text.size()), true);
	}
	auto* blank = lines.GetLine(first + CLogicInt(3));
	ASSERT_NE(nullptr, blank);
	CBookmarkSetter(blank).SetBookmark(true);

	auto& settings = pcShareData->GetDllShareDataPtr()->EditCommonSettings();
	auto& outline = pcEditDoc->m_cDocOutline;
	const workbench::outline::OutlineDocumentSnapshot snapshot({ .extendedLineDelimiters = true });
	const CDocOutline frozen(snapshot);
	for (const bool extended : { false, true, false }) {
		SCOPED_TRACE(extended);
		settings.m_sEdit.m_bEnableExtEol = extended;
		auto& jump = settings.m_sOutline;
		jump.SetJumpOptions(jump.AutoCloseOnJump(), jump.FocusOnJump(), extended ? FALSE : TRUE);
		EXPECT_TRUE(frozen.IsExtEolEnabled());
		EXPECT_FALSE(frozen.ShouldMarkBlankLines());

		// The first unterminated string ends on U+2028 only in extended mode.
		CFuncInfoArr functions;
		outline.MakeFuncList_python(&functions);
		ASSERT_EQ(extended ? 2 : 1, functions.GetNum());
		EXPECT_STREQ(extended ? L"conditional" : L"common", functions.GetAt(0)->m_cmemFuncName.GetStringPtr());
		EXPECT_EQ(first + CLogicInt(3), functions.GetAt(functions.GetNum() - 1)->m_nFuncLineCRLF);

		CFuncInfoArr bookmarks;
		outline.MakeFuncList_BookMark(&bookmarks);
		EXPECT_EQ(extended ? 1 : 0, bookmarks.GetNum());
	}
}

TEST_F(LiveOutlineTest, ErlangPublishesOnlyCompleteHeadsAtTheirFirstLine)
{
	auto& lines = pcEditDoc->m_cDocLineMgr;
	const auto first = lines.GetLineCount();
	for (const std::wstring_view text : { L"run(A,\r\n", L"    {X, Y}) when A -> ok.\r\n",
		L"discard(X;\r\n", L"'next'() -> ok.\r\n", L"partial(" }) {
		auto* line = lines.AddNewLine();
		ASSERT_NE(nullptr, line);
		line->SetDocLineString(text.data(), static_cast<int>(text.size()), true);
	}
	CFuncInfoArr entries;
	pcEditDoc->m_cDocOutline.MakeFuncList_Erlang(&entries);
	ASSERT_EQ(2, entries.GetNum());
	EXPECT_STREQ(L"run/2", entries.GetAt(0)->m_cmemFuncName.GetStringPtr());
	EXPECT_EQ(first + CLogicInt(1), entries.GetAt(0)->m_nFuncLineCRLF);
	EXPECT_STREQ(L"next/0", entries.GetAt(1)->m_cmemFuncName.GetStringPtr());
	EXPECT_EQ(first + CLogicInt(4), entries.GetAt(1)->m_nFuncLineCRLF);
}

TEST_F(LiveOutlineTest, TextMarkersAndLanguageParsersReadTheSameLogicalLines)
{
	auto& lines = pcEditDoc->m_cDocLineMgr;
	for (const std::wstring_view text : { L"@ alpha\u2028", L"+ beta\r\n", L"sub demo::job { }\n",
		L"<h1>Heading\u2029", L"<h2 unfinished" }) {
		auto* line = lines.AddNewLine();
		ASSERT_NE(nullptr, line);
		line->SetDocLineString(text.data(), static_cast<int>(text.size()), true);
	}
	auto& settings = pcShareData->GetDllShareDataPtr()->EditCommonSettings();
	settings.m_sEdit.m_bEnableExtEol = true;
	auto& outline = pcEditDoc->m_cDocOutline;
	::wcscpy_s(settings.m_sFormat.m_szMidashiKigou, L"@");
	CFuncInfoArr first;
	outline.MakeTopicList_txt(&first);
	ASSERT_EQ(1, first.GetNum());
	EXPECT_STREQ(L"@ alpha", first.GetAt(0)->m_cmemFuncName.GetStringPtr());

	::wcscpy_s(settings.m_sFormat.m_szMidashiKigou, L"+");
	CFuncInfoArr second;
	outline.MakeTopicList_txt(&second);
	ASSERT_EQ(1, second.GetNum());
	EXPECT_STREQ(L"+ beta", second.GetAt(0)->m_cmemFuncName.GetStringPtr());
	EXPECT_STREQ(L"@ alpha", first.GetAt(0)->m_cmemFuncName.GetStringPtr());

	CFuncInfoArr perl;
	outline.MakeFuncList_Perl(&perl);
	ASSERT_EQ(1, perl.GetNum());
	EXPECT_STREQ(L"demo::job", perl.GetAt(0)->m_cmemFuncName.GetStringPtr());

	// No following line exists for the unfinished tag. Preserve earlier entries.
	CFuncInfoArr html;
	outline.MakeTopicList_html(&html, false);
	ASSERT_EQ(1, html.GetNum());
	EXPECT_STREQ(L"h1 Heading", html.GetAt(0)->m_cmemFuncName.GetStringPtr());
}

TEST(CFuncInfoArr, DeepCppBranchesRestoreOuterConditionAndIgnoreStrayEnd)
{
	workbench::outline::OutlineDocumentSnapshot snapshot({
		.filePath = L"nested.cpp",
		.cppAnonymousName = L"<anonymous>",
		.cppDefinitionPosition = L"<definition>"
	});
	ASSERT_TRUE(snapshot.AppendLine(L"#endif\r\n"));
	for (int level = 0; level < 64; ++level) {
		ASSERT_TRUE(snapshot.AppendLine(L"#if 1\r\n"));
	}
	ASSERT_TRUE(snapshot.AppendLine(L"#if 0\r\n"));
	ASSERT_TRUE(snapshot.AppendLine(L"void hidden() {}\r\n"));
	ASSERT_TRUE(snapshot.AppendLine(L"#elif 1\r\n"));
	ASSERT_TRUE(snapshot.AppendLine(L"void selected() {}\r\n"));
	ASSERT_TRUE(snapshot.AppendLine(L"#else\r\n"));
	ASSERT_TRUE(snapshot.AppendLine(L"void skipped() {}\r\n"));
	ASSERT_TRUE(snapshot.AppendLine(L"#endif\r\n"));
	for (int level = 0; level < 64; ++level) {
		ASSERT_TRUE(snapshot.AppendLine(L"#endif\r\n"));
	}
	ASSERT_TRUE(snapshot.AppendLine(L"void after() {}\r\n"));
	CFuncInfoArr entries;
	auto type = OUTLINE_C_CPP;
	CDocOutline(snapshot).MakeFuncList_C(&entries, type, CDocOutline::MemberDeclarations::Include);
	EXPECT_EQ(OUTLINE_CPP, type);
	ASSERT_EQ(2, entries.GetNum());
	EXPECT_STREQ(L"selected", entries.GetAt(0)->m_cmemFuncName.GetStringPtr());
	EXPECT_STREQ(L"after", entries.GetAt(1)->m_cmemFuncName.GetStringPtr());
}

TEST(CFuncInfo, test001)
{
	CFuncInfo info(
		CLogicInt(10),
		CLogicInt(3),
		CLayoutInt(12),
		CLayoutInt(4),
		L"funcA",
		L"test.cpp",
		FL_OBJ_FUNCTION
	);

	EXPECT_THAT(info.m_nFuncLineCRLF, Eq(CLogicInt(10)));
	EXPECT_THAT(info.m_nFuncColCRLF, Eq(CLogicInt(3)));
	EXPECT_THAT(info.m_nFuncLineLAYOUT, Eq(CLayoutInt(12)));
	EXPECT_THAT(info.m_nFuncColLAYOUT, Eq(CLayoutInt(4)));
	EXPECT_THAT(info.m_cmemFuncName.GetStringPtr(), StrEq(L"funcA"));
	EXPECT_THAT(info.m_cmemFileName.GetStringPtr(), StrEq(L"test.cpp"));
	EXPECT_THAT(info.m_nInfo, Eq(FL_OBJ_FUNCTION));
	EXPECT_THAT(info.m_nDepth, Eq(0));
	EXPECT_THAT(info.IsAddClipText(), Eq(true));
}

TEST(CFuncInfo, test002)
{
	CFuncInfo info(
		CLogicInt(20),
		CLogicInt(1),
		CLayoutInt(21),
		CLayoutInt(1),
		L"funcB",
		nullptr,
		FL_OBJ_CLASS | FUNCINFO_NOCLIPTEXT
	);

	EXPECT_THAT(info.m_cmemFuncName.GetStringPtr(), StrEq(L"funcB"));
	EXPECT_THAT(info.m_cmemFileName.GetStringPtr(), IsNull());
	EXPECT_THAT(info.m_nInfo & FUNCINFO_INFOMASK, Eq(FL_OBJ_CLASS));
	EXPECT_THAT(info.IsAddClipText(), Eq(false));
}

TEST(CFuncInfoArr, test001)
{
	CFuncInfoArr arr;

	// 初期状態
	EXPECT_THAT(arr.GetNum(), Eq(0));
	EXPECT_THAT(arr.GetAt(0), IsNull());
	EXPECT_THAT(arr.GetAppendText(1), StrEq(L""));
	EXPECT_THAT(arr.AppendTextLenMax(), Eq(0));

	// 1件追加して内容を確認
	arr.AppendData(
		CLogicInt(10),
		CLogicInt(3),
		CLayoutInt(12),
		CLayoutInt(4),
		L"funcA",
		L"test.cpp",
		FL_OBJ_FUNCTION,
		1
	);
	EXPECT_THAT(arr.GetNum(), Eq(1));

	const CFuncInfo* item = arr.GetAt(0);
	ASSERT_THAT(item, NotNull());
	EXPECT_THAT(item->m_nFuncLineCRLF, Eq(CLogicInt(10)));
	EXPECT_THAT(item->m_nFuncColCRLF, Eq(CLogicInt(3)));
	EXPECT_THAT(item->m_nFuncLineLAYOUT, Eq(CLayoutInt(12)));
	EXPECT_THAT(item->m_nFuncColLAYOUT, Eq(CLayoutInt(4)));
	EXPECT_THAT(item->m_cmemFuncName.GetStringPtr(), StrEq(L"funcA"));
	EXPECT_THAT(item->m_cmemFileName.GetStringPtr(), StrEq(L"test.cpp"));
	EXPECT_THAT(item->m_nInfo, Eq(FL_OBJ_FUNCTION));
	EXPECT_THAT(item->m_nDepth, Eq(1));

	// 5引数版のAppendData呼び出しを確認（桁は既定値1、ファイル名はnullptr）
	arr.AppendData(CLogicInt(20), CLayoutInt(22), L"funcB", FL_OBJ_CLASS, 2);
	EXPECT_THAT(arr.GetNum(), Eq(2));

	const CFuncInfo* item2 = arr.GetAt(1);
	ASSERT_THAT(item2, NotNull());
	EXPECT_THAT(item2->m_nFuncLineCRLF, Eq(CLogicInt(20)));
	EXPECT_THAT(item2->m_nFuncColCRLF, Eq(CLogicInt(1)));
	EXPECT_THAT(item2->m_nFuncLineLAYOUT, Eq(CLayoutInt(22)));
	EXPECT_THAT(item2->m_nFuncColLAYOUT, Eq(CLayoutInt(1)));
	EXPECT_THAT(item2->m_cmemFuncName.GetStringPtr(), StrEq(L"funcB"));
	EXPECT_THAT(item2->m_cmemFileName.GetStringPtr(), IsNull());
	EXPECT_THAT(item2->m_nInfo, Eq(FL_OBJ_CLASS));
	EXPECT_THAT(item2->m_nDepth, Eq(2));

	// 追加テキストの管理を確認
	arr.SetAppendText(FL_OBJ_FUNCTION, L"[F]", false);
	EXPECT_THAT(arr.GetAppendText(FL_OBJ_FUNCTION), StrEq(L"[F]"));
	EXPECT_THAT(arr.AppendTextLenMax(), Eq(3));

	arr.SetAppendText(FL_OBJ_FUNCTION, L"[FUNC]", false);
	EXPECT_THAT(arr.GetAppendText(FL_OBJ_FUNCTION), StrEq(L"[F]"));

	arr.SetAppendText(FL_OBJ_FUNCTION, L"[FUNC]", true);
	EXPECT_THAT(arr.GetAppendText(FL_OBJ_FUNCTION), StrEq(L"[FUNC]"));

	// 呼ぶだけ
	arr.DUMP();

	// 空に戻ることを確認
	arr.Empty();
	EXPECT_THAT(arr.GetNum(), Eq(0));
	EXPECT_THAT(arr.GetAt(0), IsNull());
	EXPECT_THAT(arr.GetAppendText(FL_OBJ_FUNCTION), StrEq(L""));
	EXPECT_THAT(arr.AppendTextLenMax(), Eq(0));
}

#if defined(_MSC_VER) && defined(_DEBUG)

TEST(CFuncInfoArr, AppendData1_101)
{
	// テスト対象
	CFuncInfoArr arr;

	// 追加するデータ
	auto pFunc1 = std::make_unique<CFuncInfo>(
		CLogicInt(1), CLogicInt(1),
		CLayoutInt(1), CLayoutInt(1),
		L"func1",
		L"test.cpp",
		0
	);

	// mallocを失敗させる
	const testing::CrtAllocHook<std::unique_ptr<CFuncInfo>, _HOOK_ALLOC> allocHook;

	// 例外時も配列に部分的な変更を残さない。
	EXPECT_THROW({ arr.AppendData(std::move(pFunc1)); }, std::bad_alloc);
	EXPECT_EQ(0, arr.GetNum());
	EXPECT_EQ(nullptr, arr.GetAt(0));
}

#ifdef _M_X64

TEST(CFuncInfoArr, AppendData1_102)
{
	// テスト対象
	CFuncInfoArr arr;

	// 追加するデータ
	auto pFunc1 = std::make_unique<CFuncInfo>(
		CLogicInt(1), CLogicInt(1),
		CLayoutInt(1), CLayoutInt(1),
		L"func1",
		L"test.cpp",
		0
	);

	// 1個目は普通に追加する
	arr.AppendData(std::move(pFunc1));

	// サイズが小さすぎるとメモリアロケーターのフックが誤爆するので、適当なサイズまで拡張する
	for (int i = 0; i < 63 - 1; ++i) {
		arr.AppendData(
			CLogicInt(20 + i),
			CLayoutInt(1),
			L"funcB",
			FL_OBJ_CLASS,
			2
		);
	}

	// 追加するデータ
	auto pFunc2 = std::make_unique<CFuncInfo>(
		CLogicInt(1), CLogicInt(1),
		CLayoutInt(1), CLayoutInt(1),
		L"func2",
		L"test.cpp",
		0
	);

	// reallocを失敗させる
	// std::vectorはstd::allocatorを使うので、再確保でも malloc 相当が呼ばれる。
	const testing::CrtAllocHook<std::unique_ptr<CFuncInfo>, _HOOK_ALLOC, 94> allocHook;

	// 例外時も配列に部分的な変更を残さない。
	EXPECT_THROW({ arr.AppendData(std::move(pFunc2)); }, std::bad_alloc);
	EXPECT_EQ(63, arr.GetNum());
	EXPECT_EQ(nullptr, arr.GetAt(63));
	ASSERT_NE(nullptr, arr.GetAt(0));
	EXPECT_STREQ(L"func1", arr.GetAt(0)->m_cmemFuncName.GetStringPtr());
}

#endif // ifdef _M_X64

#endif // if defined(_MSC_VER) && defined(_DEBUG)

} // namespace outline
