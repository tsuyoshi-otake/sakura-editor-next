/*! @file */
/*
	Copyright (C) 2022-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include <stdexcept>
#include <type_traits>
#include "env/ShareDataTestSuite.hpp"
#include "recent/CRecentEditNode.h"
#include <climits>
#include "_main/CCommandLine.h"
#include "cxx/ResourceHolder.hpp"

#include "config/system_constants.h"
#include "dlg/CDialog.h"	//仮置き、本来は不要。
#include "env/CDataProfile.h" // StringBufferW
#include "env/CShareData_IO.h"
#include "env/CMarkMgr.h"
#include "env/CFileNameManager.h"
#include "env/CAppNodeManager.h"
#include "env/EditNodeFixture.h"
#include "env/CSearchKeywordManager.h"
#include "plugin/CPlugin.h"
#include "prop/CPropCommon.h"
#include "typeprop/CPropTypes.h"
#include "typeprop/CImpExpManager.h"
#include "CSelectLang.h"
#include "env/DLLSHAREDATA.h"
#include "env/SharedDataWin32Adapter.h"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include "mem/CNativeW.h"
#include "basis/CEol.h"
#include <bit>
#include "uiparts/CMenuDrawer.h"
#include "util/window.h"
#include "util/file.h"
#include "version.h"
#include "sakura_rc.h"
#include "theme/CThemeService.h"
#include "view/colors/EColorIndexType.h"

using namespace std::string_literals;
using namespace std::string_view_literals;

using SFuncCodeArray = std::array<EFunctionCode, 8>;

struct KEYDATAINIT {
	// Deduce the row width so missing modifier entries cannot silently become zero.
	template <size_t Count>
	constexpr KEYDATAINIT(short keyCode, const WCHAR* keyName, const EFunctionCode (&functions)[Count]) noexcept
		: m_nKeyCode(keyCode)
		, m_pszKeyName(keyName)
		, m_nFuncCodeArr(std::to_array(functions))
	{
	}

	const short m_nKeyCode;
	// The same Win32 representation carries a literal label or an integer resource.
	const WCHAR* const m_pszKeyName;
	const SFuncCodeArray m_nFuncCodeArr;
};

bool operator==( const SEncodingConfig& lhs, const SEncodingConfig& rhs ) {
	return lhs.PrefersCesu8() == rhs.PrefersCesu8() &&
		lhs.DefaultCode() == rhs.DefaultCode() &&
		lhs.DefaultEol() == rhs.DefaultEol() &&
		lhs.DefaultBom() == rhs.DefaultBom();
}

bool operator==(const LOGFONT& lhs, const LOGFONT& rhs) {
	return lhs.lfHeight == rhs.lfHeight &&
		   lhs.lfWidth == rhs.lfWidth &&
		   lhs.lfEscapement == rhs.lfEscapement &&
		   lhs.lfOrientation == rhs.lfOrientation &&
		   lhs.lfWeight == rhs.lfWeight &&
		   lhs.lfItalic == rhs.lfItalic &&
		   lhs.lfUnderline == rhs.lfUnderline &&
		   lhs.lfStrikeOut == rhs.lfStrikeOut &&
		   lhs.lfCharSet == rhs.lfCharSet &&
		   lhs.lfOutPrecision == rhs.lfOutPrecision &&
		   lhs.lfClipPrecision == rhs.lfClipPrecision &&
		   lhs.lfQuality == rhs.lfQuality &&
		   lhs.lfPitchAndFamily == rhs.lfPitchAndFamily &&
		   0 == wcscmp(lhs.lfFaceName, rhs.lfFaceName);
}

bool operator==(const RECT& lhs, const RECT& rhs) {
	return lhs.left == rhs.left &&
		lhs.top == rhs.top &&
		lhs.right == rhs.right &&
		lhs.bottom == rhs.bottom;
}

BOOL WritePrivateProfileStringW(
	_In_ LPCWSTR lpAppName,
	_In_ LPCWSTR lpKeyName,
	_In_ LPCWSTR lpString,
	std::optional<std::filesystem::path> iniPath
)
{
	return ::WritePrivateProfileStringW(lpAppName, lpKeyName, lpString, iniPath.has_value() ? iniPath.value().c_str() : nullptr);
}

BOOL ReadDarkModeFromProfile(const std::optional<std::wstring_view> persistedValue)
{
	CDataProfile profile;
	profile.SetReadingMode();
	if (persistedValue) {
		profile.SetProfileData(L"Common", L"bDarkMode", *persistedValue);
	}

	// This is the same default and read operation used by CShareData::InitShareData
	// and CShareData_IO::ShareData_IO_Common, respectively.
	BOOL darkMode = TRUE;
	profile.IOProfileData(L"Common", L"bDarkMode", darkMode);
	return darkMode;
}

MATCHER_P(EqSTypeConfig, expected, "Checks if STypeConfig is equal to the expected value") {
    const STypeConfig& actual = arg;

    // プロパティごとに等価評価を行う
	EXPECT_THAT(actual.Index(), expected.Index());
	EXPECT_THAT(actual.Id(), expected.Id());
	EXPECT_THAT(actual.Name(), StrEq(expected.Name()));
	EXPECT_THAT(actual.Extensions(), StrEq(expected.Extensions()));
	EXPECT_THAT(actual.Layout().WrapMethod(), expected.Layout().WrapMethod());
	EXPECT_THAT(actual.Layout().WrapWidth(), expected.Layout().WrapWidth());
	EXPECT_THAT(actual.Layout().ColumnSpace(), expected.Layout().ColumnSpace());
	EXPECT_THAT(actual.Layout().LineSpace(), expected.Layout().LineSpace());
	EXPECT_THAT(actual.Layout().TabWidth(), expected.Layout().TabWidth());
	EXPECT_THAT(actual.Layout().TabArrow(), expected.Layout().TabArrow());
	EXPECT_THAT(actual.Layout().TabLabel(), StrEq(expected.Layout().TabLabel()));
	EXPECT_THAT(actual.Indentation().InsertsSpaces(), expected.Indentation().InsertsSpaces());
	EXPECT_THAT(actual.Layout().TsvMode(), expected.Layout().TsvMode());
	for (size_t i = 0; i < std::size(actual.Syntax().KeywordSets()); ++i) {
		EXPECT_THAT(actual.Syntax().KeywordSets()[i], expected.Syntax().KeywordSets()[i]) << L"Unexpected value at index " << i;
	}
	for (int i = 0; i < COMMENT_DELIMITER_NUM; ++i) {
		EXPECT_THAT(actual.Syntax().LineComment().getLineComment(i),    StrEq(expected.Syntax().LineComment().getLineComment(i)));
		EXPECT_THAT(actual.Syntax().LineComment().getLineCommentPos(i), expected.Syntax().LineComment().getLineCommentPos(i));
	}
	for (size_t i = 0; i < std::size(actual.Syntax().BlockComments() ); ++i) {
		EXPECT_THAT(actual.Syntax().BlockComments()[i].getBlockCommentFrom(), StrEq(expected.Syntax().BlockComments()[i].getBlockCommentFrom())) << L"Unexpected value at index " << i;
		EXPECT_THAT(actual.Syntax().BlockComments()[i].getBlockFromLen(),     expected.Syntax().BlockComments()[i].getBlockFromLen())            << L"Unexpected value at index " << i;
		EXPECT_THAT(actual.Syntax().BlockComments()[i].getBlockCommentTo(),   StrEq(expected.Syntax().BlockComments()[i].getBlockCommentTo()))   << L"Unexpected value at index " << i;
		EXPECT_THAT(actual.Syntax().BlockComments()[i].getBlockToLen(),       expected.Syntax().BlockComments()[i].getBlockToLen())              << L"Unexpected value at index " << i;
	}
	EXPECT_THAT(actual.Syntax().StringType(), expected.Syntax().StringType());
	EXPECT_THAT(actual.Syntax().SingleLineStrings(), expected.Syntax().SingleLineStrings());
	EXPECT_THAT(actual.Syntax().ColorToLineEnd(), expected.Syntax().ColorToLineEnd());
	EXPECT_THAT(actual.Syntax().HeredocType(), expected.Syntax().HeredocType());
	EXPECT_THAT(actual.Indentation().Characters(), StrEq(expected.Indentation().Characters()));
	EXPECT_THAT(actual.Syntax().ColorCount(), expected.Syntax().ColorCount());
	for (size_t i = 0; i < std::size(actual.Syntax().Colors()); ++i) {
		EXPECT_THAT(actual.Syntax().Colors()[i].Visible(),                  expected.Syntax().Colors()[i].Visible())                  << L"Unexpected value at index " << i;
		EXPECT_THAT(actual.Syntax().Colors()[i].Font().Bold(),  expected.Syntax().Colors()[i].Font().Bold())  << L"Unexpected value at index " << i;
		EXPECT_THAT(actual.Syntax().Colors()[i].Font().Underline(), expected.Syntax().Colors()[i].Font().Underline()) << L"Unexpected value at index " << i;
		EXPECT_THAT(actual.Syntax().Colors()[i].Colors().Text(),     expected.Syntax().Colors()[i].Colors().Text())     << L"Unexpected value at index " << i;
		EXPECT_THAT(actual.Syntax().Colors()[i].Colors().Background(),     expected.Syntax().Colors()[i].Colors().Background())     << L"Unexpected value at index " << i;
	}
	EXPECT_THAT(actual.Background().Path(), StrEq(expected.Background().Path().c_str()));
	EXPECT_THAT(actual.Background().Placement(), expected.Background().Placement());
	EXPECT_THAT(actual.Background().RepeatX(), expected.Background().RepeatX());
	EXPECT_THAT(actual.Background().RepeatY(), expected.Background().RepeatY());
	EXPECT_THAT(actual.Background().ScrollX(), expected.Background().ScrollX());
	EXPECT_THAT(actual.Background().ScrollY(), expected.Background().ScrollY());
	EXPECT_THAT(actual.Background().Offset().x, expected.Background().Offset().x);
	EXPECT_THAT(actual.Background().Offset().y, expected.Background().Offset().y);
	EXPECT_THAT(actual.Background().Opacity(), expected.Background().Opacity());
	EXPECT_THAT(actual.Layout().UsesLogicalLineNumbers(), expected.Layout().UsesLogicalLineNumbers());
	EXPECT_THAT(actual.Layout().LineSeparatorStyle(), expected.Layout().LineSeparatorStyle());
	EXPECT_THAT(actual.Layout().LineSeparator(), expected.Layout().LineSeparator());
	for (size_t i = 0; i < std::size(actual.Layout().VerticalGuides()); ++i) {
		EXPECT_THAT(actual.Layout().VerticalGuides()[i], expected.Layout().VerticalGuides()[i]) << L"Unexpected value at index " << i;
	}
	EXPECT_THAT(actual.Layout().NoteLineOffset(), expected.Layout().NoteLineOffset());
	EXPECT_THAT(actual.Wrapping().WordWrap(), expected.Wrapping().WordWrap());
	EXPECT_THAT(actual.Wrapping().AvoidLineStart(), expected.Wrapping().AvoidLineStart());
	EXPECT_THAT(actual.Wrapping().AvoidLineEnd(), expected.Wrapping().AvoidLineEnd());
	EXPECT_THAT(actual.Wrapping().HangNewline(), expected.Wrapping().HangNewline());
	EXPECT_THAT(actual.Wrapping().HangPunctuation(), expected.Wrapping().HangPunctuation());
	EXPECT_THAT(actual.Wrapping().HideHangingText(), expected.Wrapping().HideHangingText());
	EXPECT_THAT(actual.Wrapping().LineStartExclusions(), StrEq(expected.Wrapping().LineStartExclusions()));
	EXPECT_THAT(actual.Wrapping().LineEndExclusions(), StrEq(expected.Wrapping().LineEndExclusions()));
	EXPECT_THAT(actual.Wrapping().HangingPunctuation(), StrEq(expected.Wrapping().HangingPunctuation()));
	EXPECT_THAT(actual.PrintSetting(), expected.PrintSetting());
	EXPECT_THAT(actual.Outline().Visible(), expected.Outline().Visible());
	EXPECT_THAT(actual.Outline().DockSide(), expected.Outline().DockSide());
	EXPECT_THAT(actual.Outline().LeftWidth(), expected.Outline().LeftWidth());
	EXPECT_THAT(actual.Outline().TopHeight(), expected.Outline().TopHeight());
	EXPECT_THAT(actual.Outline().RightWidth(), expected.Outline().RightWidth());
	EXPECT_THAT(actual.Outline().BottomHeight(), expected.Outline().BottomHeight());
	EXPECT_THAT(actual.Outline().DockedMode(), expected.Outline().DockedMode());
	EXPECT_THAT(actual.Outline().DefaultParser(), expected.Outline().DefaultParser());
	EXPECT_THAT(actual.Outline().RuleFile(), StrEq(expected.Outline().RuleFile().c_str()));
	EXPECT_THAT(actual.Outline().SortColumn(), expected.Outline().SortColumn());
	EXPECT_THAT(actual.Outline().SortDescending(), expected.Outline().SortDescending());
	EXPECT_THAT(actual.Outline().SortType(), expected.Outline().SortType());
	EXPECT_THAT(actual.Outline().FileTree().UsesProject(),     expected.Outline().FileTree().UsesProject());
	EXPECT_THAT(actual.Outline().FileTree().ProjectIni(), StrEq(expected.Outline().FileTree().ProjectIni().c_str()));
	EXPECT_THAT(actual.Outline().FileTree().Items().size(),   expected.Outline().FileTree().Items().size());
	for (size_t i = 0; i < std::size(actual.Outline().FileTree().Slots()); ++i) {
		EXPECT_THAT(actual.Outline().FileTree().Slots()[i].Type(), expected.Outline().FileTree().Slots()[i].Type())           << L"Unexpected value at index " << i;
		EXPECT_THAT(actual.Outline().FileTree().Slots()[i].Target(),      StrEq(expected.Outline().FileTree().Slots()[i].Target().c_str())) << L"Unexpected value at index " << i;
		EXPECT_THAT(actual.Outline().FileTree().Slots()[i].Label(),       StrEq(expected.Outline().FileTree().Slots()[i].Label().c_str()))  << L"Unexpected value at index " << i;
		EXPECT_THAT(actual.Outline().FileTree().Slots()[i].Depth(),            expected.Outline().FileTree().Slots()[i].Depth())                      << L"Unexpected value at index " << i;
		EXPECT_THAT(actual.Outline().FileTree().Slots()[i].Pattern(),      StrEq(expected.Outline().FileTree().Slots()[i].Pattern().c_str())) << L"Unexpected value at index " << i;
		EXPECT_THAT(actual.Outline().FileTree().Slots()[i].IgnoreHidden(),     expected.Outline().FileTree().Slots()[i].IgnoreHidden())               << L"Unexpected value at index " << i;
		EXPECT_THAT(actual.Outline().FileTree().Slots()[i].IgnoreReadOnly(),   expected.Outline().FileTree().Slots()[i].IgnoreReadOnly())             << L"Unexpected value at index " << i;
		EXPECT_THAT(actual.Outline().FileTree().Slots()[i].IgnoreSystem(),     expected.Outline().FileTree().Slots()[i].IgnoreSystem())               << L"Unexpected value at index " << i;
	}
	EXPECT_THAT(actual.Indentation().SmartMode(), expected.Indentation().SmartMode());
	EXPECT_THAT(actual.Indentation().IgnoreCppStrings(), expected.Indentation().IgnoreCppStrings());
	EXPECT_THAT(actual.Indentation().IgnoreCppComments(), expected.Indentation().IgnoreCppComments());
	EXPECT_THAT(actual.Indentation().SeparateCppUndo(), expected.Indentation().SeparateCppUndo());
	EXPECT_THAT(actual.Indentation().DetectOnLoad(), expected.Indentation().DetectOnLoad());
	EXPECT_THAT(actual.ImeState(), expected.ImeState());
	EXPECT_THAT(actual.Completion().Dictionary(), StrEq(expected.Completion().Dictionary().c_str()));
	EXPECT_THAT(actual.Completion().Method(), expected.Completion().Method());
	EXPECT_THAT(actual.Completion().UsesDocument(), expected.Completion().UsesDocument());
	EXPECT_THAT(actual.Completion().UsesKeywords(), expected.Completion().UsesKeywords());
	EXPECT_THAT(actual.Completion().IgnoreCase(), expected.Completion().IgnoreCase());
	EXPECT_THAT(actual.Help().ExternalFile(), StrEq(expected.Help().ExternalFile().c_str()));
	EXPECT_THAT(actual.Help().HtmlFile(), StrEq(expected.Help().HtmlFile().c_str()));
	EXPECT_THAT(actual.Help().SingleHtmlViewer(), expected.Help().SingleHtmlViewer());
	EXPECT_THAT(actual.ChecksLineEndingsOnSave(), expected.ChecksLineEndingsOnSave());
	EXPECT_THAT(actual.Encoding(), expected.Encoding());
	EXPECT_THAT(actual.Syntax().UsesRegexKeywords(), expected.Syntax().UsesRegexKeywords());
	EXPECT_THAT(actual.Syntax().RegexRevision(), expected.Syntax().RegexRevision());
	for (size_t i = 0; i < std::size(actual.Syntax().RegexStyles()); ++i) {
		EXPECT_THAT(actual.Syntax().RegexStyles()[i].ColorIndex(), expected.Syntax().RegexStyles()[i].ColorIndex()) << L"Unexpected value at index " << i;
	}
	EXPECT_THAT(actual.Syntax().RegexPatterns(), StrEq(expected.Syntax().RegexPatterns()));
	EXPECT_THAT(actual.Help().UsesKeywordHelp(), expected.Help().UsesKeywordHelp());
	EXPECT_THAT(actual.Help().DictionaryCount(), expected.Help().DictionaryCount());
	for (size_t i = 0; i < std::size(actual.Help().Dictionaries()); ++i) {
		EXPECT_THAT(actual.Help().Dictionaries()[i].Enabled(),    expected.Help().Dictionaries()[i].Enabled())                  << L"Unexpected value at index " << i;
		EXPECT_THAT(actual.Help().Dictionaries()[i].Description(), StrEq(expected.Help().Dictionaries()[i].Description()))        << L"Unexpected value at index " << i;
		EXPECT_THAT(actual.Help().Dictionaries()[i].Path(),  StrEq(expected.Help().Dictionaries()[i].Path().c_str())) << L"Unexpected value at index " << i;
	}
	EXPECT_THAT(actual.Help().SearchAll(), expected.Help().SearchAll());
	EXPECT_THAT(actual.Help().ShowsKeyword(), expected.Help().ShowsKeyword());
	EXPECT_THAT(actual.Help().PrefixMatch(), expected.Help().PrefixMatch());
	EXPECT_THAT(actual.Help().MenuPlacement(), expected.Help().MenuPlacement());
	EXPECT_THAT(actual.Indentation().Automatic(), expected.Indentation().Automatic());
	EXPECT_THAT(actual.Indentation().IncludesFullWidthSpace(), expected.Indentation().IncludesFullWidthSpace());
	EXPECT_THAT(actual.Indentation().TrimPreviousLine(), expected.Indentation().TrimPreviousLine());
	EXPECT_THAT(actual.Indentation().ContinuationIndent(), expected.Indentation().ContinuationIndent());
	EXPECT_THAT(actual.UsesDocumentIcon(), expected.UsesDocumentIcon());
	EXPECT_THAT(actual.Layout().UsesTypeFont(), expected.Layout().UsesTypeFont());
	EXPECT_THAT(actual.Layout().LogFont(), expected.Layout().LogFont());
	EXPECT_THAT(actual.Layout().PointSize(), expected.Layout().PointSize());
	EXPECT_THAT(actual.Layout().LineNumberWidth(), expected.Layout().LineNumberWidth());

    // 常に true を返す
    return true;
}

namespace env {

using WindowHolder = cxx::ResourceHolder<&::DestroyWindow>;

/*!
 * @brief トップメニュー項目の機能ID
 *
 * メニュー項目がトップメニューかどうかの判定に使う。
 * namespace nsFuncCodeには未定義。
 */
const std::set<int> topFuncCodes = {
	F_FILE_TOPMENU,
	F_EDIT_TOPMENU,
	F_CONVERT_TOPMENU,
	F_SEARCH_TOPMENU,
	F_TOOL_TOPMENU,
	F_OPTION_TOPMENU,
	F_WINDOW_TOPMENU,
	F_HELP_TOPMENU,
};

/*!
 * @brief ポップアップメニュー項目の機能ID
 *
 * メニュー項目がポップアップメニューかどうかの判定に使う。
 * namespace nsFuncCodeには未定義。
 */
const std::set<int> popupFuncCodes = {
	F_TEXTWRAPMETHOD,
	F_FILE_REOPEN_SUBMENU,
	F_FILE_OPENRECENT_SUBMENU,
	F_FILE_RCNTFILE_SUBMENU,
	F_FILE_RCNTFLDR_SUBMENU,
	F_EDIT_INS_SUBMENU,
	F_EDIT_HLV_SUBMENU,
	F_EDIT_MOV_SUBMENU,
	F_EDIT_SEL_SUBMENU,
	F_EDIT_BOX_SEL_SUBMENU,
	F_EDIT_COS_SUBMENU,
	F_CONV_ENCODE_SUBMENU,
	F_ISEARCH_SUBMENU,
	F_BOOKMARK_SUBMENU,
	F_EXECKEYMACRO_REGD,
	F_TOOL_CUSTOM_SUBMENU,
	F_CHGMOD_EOL_SUBMENU,
	F_TAB_MANIP_SUBMENU,
	F_WINDOW_LIST_SUBMENU,
};

/*!
 * @brief 特殊メニュー項目の機能ID
 *
 * メニュー項目が特殊メニューかどうかの判定に使う。
 * サクラエディタの特殊メニューは、動的なサブメニューを生成するもの。
 * namespace nsFuncCodeに似た定義がある。
 */
const std::set<int> specialFuncCodes = {
	F_RECENT_WORKSPACE_LIST,
	F_FILE_USED_RECENTLY,
	F_FOLDER_USED_RECENTLY,
	F_USERMACRO_LIST,
	F_PLUGIN_LIST,
	F_CUSTMENU_LIST,
	F_WINDOW_LIST,
};

/*!
 * @brief メニュー項目構造体
 */
struct SMenuItem {
	const EFunctionCode m_eFuncCode;   //!< 機能コード
	const int m_nLevel = 1;            //!< メニュー階層。トップ、メニューバー項目なら0。
	const char m_chAccessKey = '\0';   //!< メニュー項目のアクセスキー。\0は「なし」。

	/*!
	 * @brief メインメニュー用コンストラクター
	 *
	 * メニューの階層構造を表現できる形式。
	 */
	constexpr SMenuItem(
		int nLevel,
		int nFuncCode,
		char accessKey = '\0'
	) noexcept
		: m_eFuncCode(EFunctionCode(nFuncCode))
		, m_nLevel(nLevel)
		, m_chAccessKey(accessKey)
	{
	}

	/*!
	 * @brief カスタムメニュー用コンストラクター
	 *
	 * 階層構造のないポップアップメニューを表現する形式。
	 */
	constexpr explicit SMenuItem(
		EFunctionCode eFuncCode,
		char accessKey = '\0'
	) noexcept
		: m_eFuncCode(eFuncCode)
		, m_chAccessKey(accessKey)
	{
	}

	EMainMenuType GetType() const noexcept;
};

EMainMenuType SMenuItem::GetType() const noexcept
{
	// セパレーター
	if (F_SEPARATOR == m_eFuncCode) return T_SEPARATOR;

	// 特殊メニュー
	if (const auto found = specialFuncCodes.find(static_cast<int>(m_eFuncCode)); found != specialFuncCodes.cend()) return T_SPECIAL;

	// 最上位ポップアップメニュー
	if (const auto found = topFuncCodes.find(static_cast<int>(m_eFuncCode)); found != topFuncCodes.cend()) return T_NODE;

	// ポップアップメニュー
	if (const auto found = popupFuncCodes.find(static_cast<int>(m_eFuncCode)); found != popupFuncCodes.cend()) return T_NODE;

	return T_LEAF;
}

// [全般]タブ
MATCHER(IsInitializedCommonSettingGeneral, "Checks if CommonSetting_General is properly initialized") {
    const CommonSetting_General& sGeneral = arg;

	EXPECT_THAT(sGeneral.m_nMRUArrNum_MAX, 15);
	EXPECT_THAT(sGeneral.m_nOPENFOLDERArrNum_MAX, 15);
	EXPECT_THAT(sGeneral.m_nCaretType, 0);
	EXPECT_THAT(sGeneral.m_bIsINSMode, IsTrue());
	EXPECT_THAT(sGeneral.m_bIsFreeCursorMode, IsFalse());
	EXPECT_THAT(sGeneral.m_bStopsBothEndsWhenSearchWord, IsFalse());
	EXPECT_THAT(sGeneral.m_bStopsBothEndsWhenSearchParagraph, IsFalse());
	EXPECT_THAT(sGeneral.m_bCloseAllConfirm, IsFalse());
	EXPECT_THAT(sGeneral.m_bExitConfirm, IsFalse());
	EXPECT_THAT(sGeneral.m_nRepeatedScrollLineNum, CLayoutInt(3));
	EXPECT_THAT(sGeneral.m_nRepeatedMoveCaretNum, 2);
	EXPECT_THAT(sGeneral.m_nRepeatedScroll_Smooth, IsFalse());
	EXPECT_THAT(sGeneral.m_nPageScrollByWheel, 0);
	EXPECT_THAT(sGeneral.m_nHorizontalScrollByWheel, 0);
	EXPECT_THAT(sGeneral.m_bUseTaskTray, IsTrue());
	EXPECT_THAT(sGeneral.m_bStayTaskTray, IsFalse());
	EXPECT_THAT(sGeneral.m_wTrayMenuHotKeyCode, L'Z');
	EXPECT_THAT(sGeneral.m_wTrayMenuHotKeyMods, HOTKEYF_ALT | HOTKEYF_CONTROL);
	EXPECT_THAT(sGeneral.m_bDispExitingDialog, IsFalse());
	EXPECT_THAT(sGeneral.m_bNoCaretMoveByActivation, IsFalse());

	return true;
}

// [ウィンドウ]タブ
MATCHER(IsInitializedCommonSettingWindow, "Checks if CommonSetting_Window is properly initialized") {
    const CommonSetting_Window& sWindow = arg;

	EXPECT_THAT(sWindow.m_bDispTOOLBAR, IsFalse());
	EXPECT_THAT(sWindow.m_bDispSTATUSBAR, IsTrue());
	EXPECT_THAT(sWindow.m_bDispFUNCKEYWND, IsFalse());
	EXPECT_THAT(sWindow.m_bDispMiniMap, IsTrue());
	EXPECT_THAT(sWindow.m_nFUNCKEYWND_Place, 1);
	EXPECT_THAT(sWindow.m_nFUNCKEYWND_GroupNum, 4);
	EXPECT_THAT(sWindow.m_nMiniMapFontSize, -2);
	EXPECT_THAT(sWindow.m_nMiniMapQuality, NONANTIALIASED_QUALITY);
	EXPECT_THAT(sWindow.m_nMiniMapWidth, 100);
	EXPECT_THAT(sWindow.m_bDarkMode, IsTrue());
	EXPECT_THAT(sWindow.m_bSplitterWndHScroll, IsTrue());
	EXPECT_THAT(sWindow.m_bSplitterWndVScroll, IsTrue());
	EXPECT_THAT(sWindow.m_eSaveWindowSize, WINSIZEMODE_SAVE);
	EXPECT_THAT(sWindow.m_nWinSizeType, SIZE_RESTORED);
	EXPECT_THAT(sWindow.m_nWinSizeCX, CW_USEDEFAULT);
	EXPECT_THAT(sWindow.m_nWinSizeCY, 0);
	EXPECT_THAT(sWindow.m_bScrollBarHorz, IsTrue());
	EXPECT_THAT(sWindow.m_eSaveWindowPos, WINSIZEMODE_DEF);
	EXPECT_THAT(sWindow.m_nWinPosX, CW_USEDEFAULT);
	EXPECT_THAT(sWindow.m_nWinPosY, 0);
	EXPECT_THAT(sWindow.m_nRulerHeight, 13);
	EXPECT_THAT(sWindow.m_nRulerBottomSpace, 0);
	EXPECT_THAT(sWindow.m_nLineNumRightSpace, 0);
	EXPECT_THAT(sWindow.m_nVertLineOffset, -1);
	EXPECT_THAT(sWindow.m_bUseCompatibleBMP, IsTrue());
	EXPECT_THAT(sWindow.m_bMenuIcon, IsFalse());

	// The VS Code-shaped default: the file's own name, then the opened
	// folder's own name, and never a path. Active and inactive are the same
	// string, so this asserts one literal twice rather than two variants.
	EXPECT_THAT(sWindow.m_szWindowCaptionActive, StrEq(
		L"${U?● $}${w?$h$:アウトプット$:$f$}${W? - $W$} -"
		L" $A${R?  (ビューモード)$:  (上書き禁止)$}${M?  【キーマクロの記録中】$}"));

	EXPECT_THAT(sWindow.m_szWindowCaptionInactive, StrEq(
		L"${U?● $}${w?$h$:アウトプット$:$f$}${W? - $W$} -"
		L" $A${R?  (ビューモード)$:  (上書き禁止)$}${M?  【キーマクロの記録中】$}"));

	return true;
}

// [タブバー]タブ
MATCHER_P2(IsInitializedCommonSettingTabBar, lfIconTitle, nIconPointSize, "Checks if CommonSetting_TabBar is properly initialized") {
    const CommonSetting_TabBar& sTabBar = arg;

	EXPECT_THAT(sTabBar.m_bDispTabWnd, IsTrue());
	EXPECT_THAT(sTabBar.m_bDispTabWndMultiWin, IsFalse());

	EXPECT_THAT(sTabBar.m_szTabWndCaption, StrEq(L"${w?【Grep】$h$:【アウトプット】$:$f$}${U?(更新)$}${R?(ビューモード)$:(上書き禁止)$}${M?【キーマクロの記録中】$}"));	// 👈バグ。 STR_ERR_CSHAREDATA10を更新して使うべき。

	EXPECT_THAT(sTabBar.m_bSameTabWidth, IsFalse());
	EXPECT_THAT(sTabBar.m_bDispTabIcon, IsFalse());
	EXPECT_THAT(sTabBar.m_bDispTabClose, DISPTABCLOSE_AUTO);
	EXPECT_THAT(sTabBar.m_bSortTabList, IsTrue());
	EXPECT_THAT(sTabBar.m_bTab_RetainEmptyWin, IsTrue());
	EXPECT_THAT(sTabBar.m_bTab_CloseOneWin, IsFalse());
	EXPECT_THAT(sTabBar.m_bTab_ListFull, IsFalse());
	EXPECT_THAT(sTabBar.m_bChgWndByWheel, IsFalse());
	EXPECT_THAT(sTabBar.m_bNewWindow, IsFalse());
	EXPECT_THAT(sTabBar.m_bTabMultiLine, IsFalse());
	EXPECT_THAT(sTabBar.m_eTabPosition, TabPosition_Top);

	EXPECT_THAT(sTabBar.m_lf, lfIconTitle);
	EXPECT_THAT(sTabBar.m_nPointSize, nIconPointSize);
	EXPECT_THAT(sTabBar.m_nTabMaxWidth, 200);
	EXPECT_THAT(sTabBar.m_nTabMinWidth, 120);
	EXPECT_THAT(sTabBar.m_nTabMinWidthOnMulti, 100);

	return true;
}

// [編集]タブ
MATCHER(IsInitializedCommonSettingEdit, "Checks if CommonSetting_Edit is properly initialized") {
    const CommonSetting_Edit& sEdit = arg;

	EXPECT_THAT(sEdit.m_bAddCRLFWhenCopy, IsFalse());

	EXPECT_THAT(sEdit.m_bUseOLE_DragDrop, IsTrue());
	EXPECT_THAT(sEdit.m_bUseOLE_DropSource, IsTrue());
	EXPECT_THAT(sEdit.m_bSelectClickedURL, IsTrue());
	EXPECT_THAT(sEdit.m_bCopyAndDisablSelection, IsFalse());
	EXPECT_THAT(sEdit.m_bEnableNoSelectCopy, IsTrue());
	EXPECT_THAT(sEdit.m_bEnableLineModePaste, IsTrue());
	EXPECT_THAT(sEdit.m_bConvertEOLPaste, IsFalse());
	EXPECT_THAT(sEdit.m_bEnableExtEol, IsFalse());
	EXPECT_THAT(sEdit.m_bBoxSelectLock, IsTrue());
	EXPECT_THAT(sEdit.m_bVistaStyleFileDialog, IsTrue());
	EXPECT_THAT(sEdit.m_bNotOverWriteCRLF, IsTrue());
	EXPECT_THAT(sEdit.m_bOverWriteFixMode, IsFalse());

	EXPECT_THAT(sEdit.m_bOverWriteBoxDelete, IsFalse());
	EXPECT_THAT(sEdit.m_eOpenDialogDir, OPENDIALOGDIR_CUR);
	EXPECT_THAT(sEdit.m_OpenDialogSelDir, StrEq(LR"(%Personal%\)"));
	EXPECT_THAT(sEdit.m_bAutoColumnPaste, IsTrue());

	return true;
}

// [ファイル]タブ
MATCHER(IsInitializedCommonSettingFile, "Checks if CommonSetting_File is properly initialized") {
    const CommonSetting_File&sFile = arg;

	EXPECT_THAT(sFile.m_nFileShareMode, SHAREMODE_NOT_EXCLUSIVE);
	EXPECT_THAT(sFile.m_bCheckFileTimeStamp, IsTrue());
	EXPECT_THAT(sFile.m_nAutoloadDelay, 0);
	EXPECT_THAT(sFile.m_bUneditableIfUnwritable, IsTrue());

	EXPECT_THAT(sFile.m_bEnableUnmodifiedOverwrite, IsFalse());

	EXPECT_THAT(sFile.m_bNoFilterSaveNew, IsTrue());
	EXPECT_THAT(sFile.m_bNoFilterSaveFile, IsTrue());

	EXPECT_THAT(sFile.m_bDropFileAndClose, IsFalse());
	EXPECT_THAT(sFile.m_nDropFileNumMax, 8);
	EXPECT_THAT(sFile.m_bRestoreCurPosition, IsTrue());
	EXPECT_THAT(sFile.m_bRestoreBookmarks, IsTrue());
	EXPECT_THAT(sFile.m_bAutoMIMEdecode, IsFalse());
	EXPECT_THAT(sFile.m_bQueryIfCodeChange, IsTrue());
	EXPECT_THAT(sFile.m_bAlertIfFileNotExist, IsFalse());
	EXPECT_THAT(sFile.m_bAlertIfLargeFile, IsFalse());
	EXPECT_THAT(sFile.m_nAlertFileSize, 10);

	return true;
}

// [バックアップ]タブ
MATCHER(IsInitializedCommonSettingBackup, "Checks if CommonSetting_Backup is properly initialized") {
    const CommonSetting_Backup& sBackup = arg;

	EXPECT_THAT(sBackup.m_bBackUp, IsFalse());
	EXPECT_THAT(sBackup.m_bBackUpDialog, IsTrue());
	EXPECT_THAT(sBackup.m_bBackUpFolder, IsFalse());
	EXPECT_THAT(sBackup.m_szBackUpFolder, StrEq(L""));
	EXPECT_THAT(sBackup.m_nBackUpType, 2);
	EXPECT_THAT(sBackup.m_nBackUpType_Opt1, BKUP_YEAR | BKUP_MONTH | BKUP_DAY);
	EXPECT_THAT(sBackup.m_nBackUpType_Opt2, ('b' << 16 ) + 10);
	EXPECT_THAT(sBackup.m_nBackUpType_Opt3, 5);
	EXPECT_THAT(sBackup.m_nBackUpType_Opt4, 0);
	EXPECT_THAT(sBackup.m_nBackUpType_Opt5, 0);
	EXPECT_THAT(sBackup.m_nBackUpType_Opt6, 0);
	EXPECT_THAT(sBackup.m_bBackUpDustBox, IsFalse());
	EXPECT_THAT(sBackup.m_bBackUpPathAdvanced, IsFalse());
	EXPECT_THAT(sBackup.m_szBackUpPathAdvanced, StrEq(L""));

	return true;
}

// [書式]タブ
MATCHER(IsInitializedCommonSettingFormat, "Checks if CommonSetting_Format is properly initialized") {
	const CommonSetting_Format& sFormat = arg;

	EXPECT_THAT(sFormat.m_szMidashiKigou, StrEq(LS(STR_ERR_CSHAREDATA14)));
	EXPECT_THAT(sFormat.m_szInyouKigou, StrEq(L"> "));
	EXPECT_THAT(sFormat.m_nDateFormatType, 0);
	EXPECT_THAT(sFormat.m_szDateFormat, StrEq(LS(STR_ERR_CSHAREDATA15)));
	EXPECT_THAT(sFormat.m_nTimeFormatType, 0);
	EXPECT_THAT(sFormat.m_szTimeFormat, StrEq(LS(STR_ERR_CSHAREDATA16)));

	return true;
}

// [検索]タブ
MATCHER(IsInitializedCommonSettingSearch, "Checks if CommonSetting_Search is properly initialized") {
	const CommonSetting_Search& sSearch = arg;

	EXPECT_THAT(sSearch.m_sSearchOption.UsesRegex(), IsFalse());
	EXPECT_THAT(sSearch.m_sSearchOption.MatchCase(), IsFalse());
	EXPECT_THAT(sSearch.m_sSearchOption.WholeWords(), IsFalse());

	EXPECT_THAT(sSearch.m_bConsecutiveAll, 0);
	EXPECT_THAT(sSearch.m_bSelectedArea, IsFalse());
	EXPECT_THAT(sSearch.m_bNOTIFYNOTFOUND, IsTrue());

	EXPECT_THAT(sSearch.m_bGrepSubFolder, IsTrue());
	EXPECT_THAT(sSearch.m_nGrepOutputLineType, 1);
	EXPECT_THAT(sSearch.m_nGrepOutputStyle, 1);
	EXPECT_THAT(sSearch.m_bGrepOutputFileOnly, IsFalse());
	EXPECT_THAT(sSearch.m_bGrepOutputBaseFolder, IsFalse());
	EXPECT_THAT(sSearch.m_bGrepSeparateFolder, IsFalse());
	EXPECT_THAT(sSearch.m_bGrepBackup, IsTrue());
	EXPECT_THAT(sSearch.m_bGrepDefaultFolder, IsFalse());
	EXPECT_THAT(sSearch.m_nGrepCharSet, CODE_AUTODETECT);
	EXPECT_THAT(sSearch.m_bGrepRealTimeView, IsFalse());
	EXPECT_THAT(sSearch.m_bCaretTextForSearch, IsTrue());
	EXPECT_THAT(sSearch.m_bInheritKeyOtherView, IsTrue());
	EXPECT_THAT(sSearch.m_szRegexpLib, StrEq(L""));
	EXPECT_THAT(sSearch.m_bGTJW_RETURN, IsTrue());
	EXPECT_THAT(sSearch.m_bGTJW_LDBLCLK, IsTrue());

	EXPECT_THAT(sSearch.m_bGrepExitConfirm, IsFalse());

	EXPECT_THAT(sSearch.m_bAutoCloseDlgFind, IsTrue());
	EXPECT_THAT(sSearch.m_bSearchAll, IsFalse());
	EXPECT_THAT(sSearch.m_bAutoCloseDlgReplace, IsTrue());

	EXPECT_THAT(sSearch.m_nTagJumpMode, 1);
	EXPECT_THAT(sSearch.m_nTagJumpModeKeyword, 3);

	return true;
}

// [キー割り当て]タブ
MATCHER(IsInitializedCommonSettingKeyBind, "Checks if CommonSetting_KeyBind is properly initialized") {
    const CommonSetting_KeyBind& sKeyBind = arg;

#pragma push_macro("KEY_NAME")

#define KEY_NAME(name)	MAKEINTRESOURCEW(STR_KEY_BIND_##name)

	constexpr auto _SQL_RUN	= F_PLSQL_COMPILE_ON_SQLPLUS;
	constexpr auto _COPYWITHLINENUM = F_COPYLINESWITHLINENUMBER;

	const std::array<KEYDATAINIT, 100> KeyDataInit = {{

		/* マウスボタン */
		//keycode,	keyname,					なし,				Shitf+,				Ctrl+,					Shift+Ctrl+,		Alt+,					Shit+Alt+,			Ctrl+Alt+,				Shift+Ctrl+Alt+
		{ 0x0100,	{ KEY_NAME(DBL_CLICK) },	{ F_SELECTWORD,		F_SELECTWORD,		F_SELECTWORD,			F_SELECTWORD,		F_SELECTWORD,			F_SELECTWORD,		F_SELECTWORD,			F_SELECTWORD }, },
		{ 0x0101,	{ KEY_NAME(R_CLICK) },		{ F_MENU_RBUTTON,	F_MENU_RBUTTON,		F_MENU_RBUTTON,			F_MENU_RBUTTON,		F_0,					F_0,				F_0,					F_0 }, },
		{ 0x0102,	{ KEY_NAME(MID_CLICK) },	{ F_AUTOSCROLL,		F_0,				F_0,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ 0x0103,	{ KEY_NAME(LSD_CLICK) },	{ F_0,				F_0,				F_0,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ 0x0104,	{ KEY_NAME(RSD_CLICK) },	{ F_0,				F_0,				F_0,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ 0x0105,	{ KEY_NAME(TRI_CLICK) },	{ F_SELECTLINE,		F_SELECTLINE,		F_SELECTLINE,			F_SELECTLINE,		F_SELECTLINE,			F_SELECTLINE,		F_SELECTLINE,			F_SELECTLINE }, },
		{ 0x0106,	{ KEY_NAME(QUA_CLICK) },	{ F_SELECTALL,		F_SELECTALL,		F_SELECTALL,			F_SELECTALL,		F_SELECTALL,			F_SELECTALL,		F_SELECTALL,			F_SELECTALL }, },
		{ 0x0107,	{ KEY_NAME(WHEEL_UP) },		{ F_WHEELUP,		F_WHEELUP,			F_SETFONTSIZEUP,		F_WHEELUP,			F_WHEELUP,				F_WHEELUP,			F_WHEELUP,				F_WHEELUP }, },
		{ 0x0108,	{ KEY_NAME(WHEEL_DOWN) },	{ F_WHEELDOWN,		F_WHEELDOWN,		F_SETFONTSIZEDOWN,		F_WHEELDOWN,		F_WHEELDOWN,			F_WHEELDOWN,		F_WHEELDOWN,			F_WHEELDOWN }, },
		{ 0x0109,	{ KEY_NAME(WHEEL_LEFT) },	{ F_WHEELLEFT,		F_WHEELLEFT,		F_WHEELLEFT,			F_WHEELLEFT,		F_WHEELLEFT,			F_WHEELLEFT,		F_WHEELLEFT,			F_WHEELLEFT }, },
		{ 0x010A,	{ KEY_NAME(WHEEL_RIGHT) },	{ F_WHEELRIGHT,		F_WHEELRIGHT,		F_WHEELRIGHT,			F_WHEELRIGHT,		F_WHEELRIGHT,			F_WHEELRIGHT,		F_WHEELRIGHT,			F_WHEELRIGHT }, },

		/* ファンクションキー */
		//keycode,	keyname,					なし,				Shitf+,				Ctrl+,					Shift+Ctrl+,		Alt+,					Shit+Alt+,			Ctrl+Alt+,				Shift+Ctrl+Alt+
		{ VK_F1,	{ L"F1" },					{ F_EXTHTMLHELP,	F_MENU_ALLFUNC,		F_EXTHELP1,				F_ABOUT,			F_HELP_CONTENTS,		F_HELP_SEARCH,		F_0,					F_0 }, },
		{ VK_F2,	{ L"F2" },					{ F_BOOKMARK_NEXT,	F_BOOKMARK_PREV,	F_BOOKMARK_SET,			F_BOOKMARK_RESET,	F_BOOKMARK_VIEW,		F_0,				F_0,					F_0 }, },
		{ VK_F3,	{ L"F3" },					{ F_SEARCH_NEXT,	F_SEARCH_PREV,		F_SEARCH_CLEARMARK,		F_JUMP_SRCHSTARTPOS,F_0,					F_0,				F_0,					F_0 }, },
		{ VK_F4,	{ L"F4" },					{ F_SPLIT_V,		F_SPLIT_H,			F_0,					F_FILECLOSE_OPEN,	F_0,					F_EXITALLEDITORS,	F_EXITALL,				F_0 }, },
		{ VK_F5,	{ L"F5" },					{ F_REDRAW,			F_0,				F_EXECMD_DIALOG,		F_0,				F_UUDECODE,				F_0,				F_TABTOSPACE,			F_SPACETOTAB }, },
		{ VK_F6,	{ L"F6" },					{ F_BEGIN_SEL,		F_BEGIN_BOX,		F_TOLOWER,				F_0,				F_BASE64DECODE,			F_0,				F_0,					F_0 }, },
		{ VK_F7,	{ L"F7" },					{ F_CUT,			F_0,				F_TOUPPER,				F_0,				F_CODECNV_UTF72SJIS,	F_CODECNV_SJIS2UTF7,F_FILE_REOPEN_UTF7,		F_0 }, },
		{ VK_F8,	{ L"F8" },					{ F_MARKER_NEXT_IN_FILES,F_MARKER_PREV_IN_FILES,F_TOHANKAKU,		F_0,				F_MARKER_NEXT,		F_MARKER_PREV,		F_FILE_REOPEN_UTF8,		F_0 }, },
		{ VK_F9,	{ L"F9" },					{ F_PASTE,			F_PASTEBOX,			F_TOZENKAKUKATA,		F_0,				F_CODECNV_UNICODE2SJIS,	F_0,				F_FILE_REOPEN_UNICODE,	F_0 }, },
		{ VK_F10,	{ L"F10" },					{ _SQL_RUN,			F_DUPLICATELINE,	F_TOZENKAKUHIRA,		F_0,				F_CODECNV_EUC2SJIS,		F_CODECNV_SJIS2EUC,	F_FILE_REOPEN_EUC,		F_0 }, },
		{ VK_F11,	{ L"F11" },					{ F_OUTLINE,		F_ACTIVATE_SQLPLUS,	F_HANKATATOZENKATA,		F_0,				F_CODECNV_EMAIL,		F_CODECNV_SJIS2JIS,	F_FILE_REOPEN_JIS,		F_0 }, },
		{ VK_F12,	{ L"F12" },					{ F_TAGJUMP,		F_TAGJUMPBACK,		F_HANKATATOZENHIRA,		F_0,				F_CODECNV_AUTO2SJIS,	F_0,				F_FILE_REOPEN_SJIS,		F_0 }, },
		{ VK_F13,	{ L"F13" },					{ F_0,				F_0,				F_0,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ VK_F14,	{ L"F14" },					{ F_0,				F_0,				F_0,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ VK_F15,	{ L"F15" },					{ F_0,				F_0,				F_0,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ VK_F16,	{ L"F16" },					{ F_0,				F_0,				F_0,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ VK_F17,	{ L"F17" },					{ F_0,				F_0,				F_0,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ VK_F18,	{ L"F18" },					{ F_0,				F_0,				F_0,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ VK_F19,	{ L"F19" },					{ F_0,				F_0,				F_0,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ VK_F20,	{ L"F20" },					{ F_0,				F_0,				F_0,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ VK_F21,	{ L"F21" },					{ F_0,				F_0,				F_0,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ VK_F22,	{ L"F22" },					{ F_0,				F_0,				F_0,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ VK_F23,	{ L"F23" },					{ F_0,				F_0,				F_0,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ VK_F24,	{ L"F24" },					{ F_0,				F_0,				F_0,					F_0,				F_0,					F_0,				F_0,					F_0 }, },

		/* 特殊キー */
		//keycode,	keyname,					なし,				Shitf+,				Ctrl+,					Shift+Ctrl+,		Alt+,					Shit+Alt+,			Ctrl+Alt+,				Shift+Ctrl+Alt+
		{ VK_TAB,	{ L"Tab" },					{ F_INDENT_TAB,		F_UNINDENT_TAB,		F_NEXTWINDOW,			F_PREVWINDOW,		F_0,					F_0,				F_0,					F_0 }, },
		{ VK_RETURN,{ L"Enter" },				{ F_0,				F_0,				F_COMPARE,				F_0,				F_PROPERTY_FILE,		F_0,				F_0,					F_0 }, },
		{ VK_ESCAPE,{ L"Esc" },					{ F_CANCEL_MODE,	F_0,				F_0,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ VK_BACK,	{ L"BkSp" },				{ F_DELETE_BACK,	F_0,				F_WordDeleteToStart,	F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ VK_INSERT,{ L"Ins" },					{ F_CHGMOD_INS,		F_PASTE,			F_COPY,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ VK_DELETE,{ L"Del" },					{ F_DELETE,			F_CUT,				F_WordDeleteToEnd,		F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ VK_HOME,	{ L"Home" },				{ F_GOLINETOP,		F_GOLINETOP_SEL,	F_GOFILETOP,			F_GOFILETOP_SEL,	F_GOLINETOP_BOX,		F_0,				F_GOFILETOP_BOX,		F_0 }, },
		{ VK_END,	{ L"End(Help)" },			{ F_GOLINEEND,		F_GOLINEEND_SEL,	F_GOFILEEND,			F_GOFILEEND_SEL,	F_GOLINEEND_BOX,		F_0,				F_GOFILEEND_BOX,		F_0 }, },
		{ VK_LEFT,	{ L"←" },					{ F_LEFT,			F_LEFT_SEL,			F_WORDLEFT,				F_WORDLEFT_SEL,		F_LEFT_BOX,				F_0,				F_WORDLEFT_BOX,			F_0 }, },
		{ VK_UP,	{ L"↑" },					{ F_UP,				F_UP_SEL,			F_WndScrollDown,		F_UP2_SEL,			F_UP_BOX,				F_0,				F_UP2_BOX,				F_MAXIMIZE_V },}, 
		{ VK_RIGHT,	{ L"→" },					{ F_RIGHT,			F_RIGHT_SEL,		F_WORDRIGHT,			F_WORDRIGHT_SEL,	F_RIGHT_BOX,			F_0,				F_WORDRIGHT_BOX,		F_MAXIMIZE_H },}, 
		{ VK_DOWN,	{ L"↓" },					{ F_DOWN,			F_DOWN_SEL,			F_WndScrollUp,			F_DOWN2_SEL,		F_DOWN_BOX,				F_0,				F_DOWN2_BOX,			F_MINIMIZE_ALL },}, 
		{ VK_NEXT,	{ L"PgDn(RollUp)" },		{ F_1PageDown,		F_1PageDown_Sel,	F_HalfPageDown,			F_HalfPageDown_Sel,	F_1PageDown_BOX,		F_0,				F_HalfPageDown_BOX,		F_0 }, },
		{ VK_PRIOR,	{ L"PgUp(RollDn)" },		{ F_1PageUp,		F_1PageUp_Sel,		F_HalfPageUp,			F_HalfPageUp_Sel,	F_1PageUp_BOX,			F_0,				F_HalfPageUp_BOX,		F_0 }, },
		{ VK_SPACE,	{ L"Space" },				{ F_INDENT_SPACE,	F_UNINDENT_SPACE,	F_HOKAN,				F_0,				F_0,					F_0,				F_0,					F_0 }, },

		/* 数字 */
		//keycode,	keyname,					なし,				Shitf+,				Ctrl+,					Shift+Ctrl+,		Alt+,					Shit+Alt+,			Ctrl+Alt+,				Shift+Ctrl+Alt+
		{ '0',		{ L"0" },					{ F_0,				F_0,				F_0,					F_0,				F_CUSTMENU_10,			F_CUSTMENU_20,		F_0,					F_0 }, },
		{ '1',		{ L"1" },					{ F_0,				F_0,				F_SHOWTOOLBAR,			F_CUSTMENU_21,		F_CUSTMENU_1,			F_CUSTMENU_11,		F_0,					F_0 }, },
		{ '2',		{ L"2" },					{ F_0,				F_0,				F_SHOWFUNCKEY,			F_CUSTMENU_22,		F_CUSTMENU_2,			F_CUSTMENU_12,		F_0,					F_0 }, },
		{ '3',		{ L"3" },					{ F_0,				F_0,				F_SHOWSTATUSBAR,		F_CUSTMENU_23,		F_CUSTMENU_3,			F_CUSTMENU_13,		F_0,					F_0 }, },
		{ '4',		{ L"4" },					{ F_0,				F_0,				F_TYPE_LIST,			F_CUSTMENU_24,		F_CUSTMENU_4,			F_CUSTMENU_14,		F_0,					F_0 }, },
		{ '5',		{ L"5" },					{ F_0,				F_0,				F_OPTION_TYPE,			F_0,				F_CUSTMENU_5,			F_CUSTMENU_15,		F_0,					F_0 }, },
		{ '6',		{ L"6" },					{ F_0,				F_0,				F_OPTION,				F_0,				F_CUSTMENU_6,			F_CUSTMENU_16,		F_0,					F_0 }, },
		{ '7',		{ L"7" },					{ F_0,				F_0,				F_FONT,					F_0,				F_CUSTMENU_7,			F_CUSTMENU_17,		F_0,					F_0 }, },
		{ '8',		{ L"8" },					{ F_0,				F_0,				F_0,					F_0,				F_CUSTMENU_8,			F_CUSTMENU_18,		F_0,					F_0 }, },
		{ '9',		{ L"9" },					{ F_0,				F_0,				F_0,					F_0,				F_CUSTMENU_9,			F_CUSTMENU_19,		F_0,					F_0 }, },

		/* アルファベット */
		//keycode,	keyname,					なし,				Shitf+,				Ctrl+,					Shift+Ctrl+,		Alt+,					Shit+Alt+,			Ctrl+Alt+,				Shift+Ctrl+Alt+
		{ 'A',		{ L"A" },					{ F_0,				F_0,				F_SELECTALL,			F_0,				F_SORT_ASC,				F_0,				F_0,					F_0 }, },
		{ 'B',		{ L"B" },					{ F_0,				F_0,				F_TOGGLE_LEFT_EXPLORER,	F_RUN_BUILD_TASK,	F_0,					F_0,				F_TOGGLE_SECONDARY_SIDEBAR,	F_0 }, },
		{ 'C',		{ L"C" },					{ F_0,				F_0,				F_COPY,					F_OPEN_HfromtoC,	F_0,					F_0,				F_0,					F_0 }, },
		{ 'D',		{ L"D" },					{ F_0,				F_0,				F_WordCut,				F_WordDelete,		F_SORT_DESC,			F_0,				F_0,					F_0 }, },
		{ 'E',		{ L"E" },					{ F_0,				F_0,				F_CUT_LINE,				F_DELETE_LINE,		F_0,					F_0,				F_CASCADE,				F_0 }, },
		{ 'F',		{ L"F" },					{ F_0,				F_0,				F_SEARCH_DIALOG,		F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ 'G',		{ L"G" },					{ F_0,				F_0,				F_GREP_DIALOG,			F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ 'H',		{ L"H" },					{ F_0,				F_0,				F_CURLINECENTER,		F_OPEN_HfromtoC,	F_0,					F_0,				F_TILE_V,				F_0 }, },
		{ 'I',		{ L"I" },					{ F_0,				F_0,				F_DUPLICATELINE,		F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ 'J',		{ L"J" },					{ F_0,				F_0,				F_TOGGLE_BOTTOM_PANEL,	F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ 'K',		{ L"K" },					{ F_0,				F_0,				F_LineCutToEnd,			F_LineDeleteToEnd,	F_0,					F_0,				F_0,					F_0 }, },
		{ 'L',		{ L"L" },					{ F_0,				F_0,				F_LOADKEYMACRO,			F_EXECKEYMACRO,		F_LTRIM,				F_0,				F_TOLOWER,				F_TOUPPER }, },
		{ 'M',		{ L"M" },					{ F_0,				F_0,				F_SAVEKEYMACRO,			F_SHOW_PROBLEMS,	F_MERGE,				F_0,				F_0,					F_0 }, },
		{ 'N',		{ L"N" },					{ F_0,				F_0,				F_FILENEW,				F_0,				F_JUMPHIST_NEXT,		F_0,				F_0,					F_0 }, },
		{ 'O',		{ L"O" },					{ F_0,				F_0,				F_FILEOPEN,				F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ 'P',		{ L"P" },					{ F_0,				F_0,				F_PRINT,				F_PRINT_PREVIEW,	F_JUMPHIST_PREV,		F_0,				F_PRINT_PAGESETUP,		F_0 }, },
		{ 'Q',		{ L"Q" },					{ F_0,				F_0,				F_CREATEKEYBINDLIST,	F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ 'R',		{ L"R" },					{ F_0,				F_0,				F_REPLACE_DIALOG,		F_0,				F_RTRIM,				F_0,				F_0,					F_0 }, },
		{ 'S',		{ L"S" },					{ F_0,				F_0,				F_FILESAVE,				F_FILESAVEAS_DIALOG,F_0,					F_0,				F_TMPWRAPSETTING,		F_0 }, },
		{ 'T',		{ L"T" },					{ F_0,				F_0,				F_TAGJUMP,				F_TAGJUMPBACK,		F_0,					F_0,				F_TILE_H,				F_0 }, },
		{ 'U',		{ L"U" },					{ F_0,				F_0,				F_LineCutToStart,		F_TOGGLE_OUTPUT,	F_0,					F_0,				F_WRAPWINDOWWIDTH,		F_0 }, },
		{ 'V',		{ L"V" },					{ F_0,				F_0,				F_PASTE,				F_TOGGLE_MARKDOWN_PREVIEW,F_0,					F_0,				F_0,					F_0 }, },
		{ 'W',		{ L"W" },					{ F_0,				F_0,				F_SELECTWORD,			F_0,				F_0,					F_0,				F_TMPWRAPWINDOW,		F_0 }, },
		{ 'X',		{ L"X" },					{ F_0,				F_0,				F_CUT,					F_0,				F_0,					F_0,				F_TMPWRAPNOWRAP,		F_0 }, },
		{ 'Y',		{ L"Y" },					{ F_0,				F_0,				F_REDO,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ 'Z',		{ L"Z" },					{ F_0,				F_0,				F_UNDO,					F_0,				F_0,					F_0,				F_0,					F_0 }, },

		/* 記号 */
		//keycode,	keyname,					なし,				Shitf+,				Ctrl+,					Shift+Ctrl+,		Alt+,					Shit+Alt+,			Ctrl+Alt+,				Shift+Ctrl+Alt+
		{ 0x00bd,	{ L"-" },					{ F_0,				F_0,				F_COPYFNAME,			F_SPLIT_V,			F_0,					F_0,				F_0,					F_0 }, },
		{ 0x00de,	{ KEY_NAME(HAT_ENG_QT) },	{ F_0,				F_0,				F_COPYTAG,				F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ 0x00dc,	{ L"\\" },					{ F_0,				F_0,				F_COPYPATH,				F_SPLIT_H,			F_0,					F_0,				F_0,					F_0 }, },
		{ 0x00c0,	{ KEY_NAME(AT_ENG_BQ) },	{ F_0,				F_0,				F_SHOW_FOCUS_TERMINAL,	F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ 0x00db,	{ L"[" },					{ F_0,				F_0,				F_BRACKETPAIR,			F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ 0x00bb,	{ L";" },					{ F_0,				F_0,				F_0,					F_SPLIT_VH,			F_INS_DATE,				F_0,				F_0,					F_0 }, },
		{ 0x00ba,	{ L":" },					{ F_0,				F_0,				_COPYWITHLINENUM,		F_0,				F_INS_TIME,				F_0,				F_0,					F_0 }, },
		{ 0x00dd,	{ L"]" },					{ F_0,				F_0,				F_BRACKETPAIR,			F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ 0x00bc,	{ L"," },					{ F_0,				F_0,				F_0,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ 0x00be,	{ L"." },					{ F_0,				F_0,				F_COPYLINESASPASSAGE,	F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ 0x00bf,	{ L"/" },					{ F_0,				F_0,				F_HOKAN,				F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ 0x00e2,	{ L"_" },					{ F_0,				F_0,				F_UNDO,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ 0x00df,	{ L"_(PC-98)" },			{ F_0,				F_0,				F_UNDO,					F_0,				F_0,					F_0,				F_0,					F_0 }, },
		{ VK_APPS,	{ KEY_NAME(APLI) },			{ F_MENU_RBUTTON,	F_MENU_RBUTTON,		F_MENU_RBUTTON,			F_MENU_RBUTTON,		F_MENU_RBUTTON,			F_MENU_RBUTTON,		F_MENU_RBUTTON,			F_MENU_RBUTTON }, }
	}};

#pragma pop_macro("KEY_NAME")

	EXPECT_THAT(sKeyBind.m_nKeyNameArrNum, std::size(KeyDataInit));

	//InitKeyAssign
	for (size_t i = 0; i < std::size(KeyDataInit); ++i) {
		const auto& keydata = sKeyBind.m_pKeyNameArr[i];
		const auto& initData = KeyDataInit[i];
		EXPECT_THAT(keydata.KeyCode(), initData.m_nKeyCode);
		if (!IS_INTRESOURCE(initData.m_pszKeyName)) {
			EXPECT_THAT(keydata.Name(), StrEq(initData.m_pszKeyName));
		}
		for (size_t j = 0; j < std::size(initData.m_nFuncCodeArr); ++j) {
			EXPECT_THAT(keydata.Function(j), initData.m_nFuncCodeArr[j]);
		}
	}

	for (size_t i = 0; i < std::size(KeyDataInit); ++i) {
		EXPECT_THAT(sKeyBind.m_VKeyToKeyNameArr[KeyDataInit[i].m_nKeyCode], BYTE(i));
	}

	return true;
}

// [カスタムメニュー]タブ
MATCHER(IsInitializedCommonSettingCustomMenu, "Checks if CommonSetting_CustomMenu is properly initialized") {
    const CommonSetting_CustomMenu& sCustomMenu = arg;

	constexpr int EDIT_RMENU = 0;
	constexpr int CUST_MENU = 1;
	constexpr int TAB_RMENU = CUSTMENU_INDEX_FOR_TABWND;

	constexpr std::array editRMenu = {
		SMenuItem{ F_UNDO, 'U' },
		SMenuItem{ F_REDO, 'R' },
		SMenuItem{ F_0 },
		SMenuItem{ F_CUT, 'T' },
		SMenuItem{ F_COPY, 'C' },
		SMenuItem{ F_PASTE, 'P' },
		SMenuItem{ F_DELETE, 'D' },
		SMenuItem{ F_0 },
		SMenuItem{ F_COPY_CRLF, 'L' },
		SMenuItem{ F_COPY_ADDCRLF, 'H' },
		SMenuItem{ F_PASTEBOX, 'X' },
		SMenuItem{ F_0 },
		SMenuItem{ F_SELECTALL, 'A' },
		SMenuItem{ F_0 },
		SMenuItem{ F_TAGJUMP, 'G' },
		SMenuItem{ F_TAGJUMPBACK, 'B' },
		SMenuItem{ F_0 },
		SMenuItem{ F_COPYLINES, '@' },
		SMenuItem{ F_COPYLINESASPASSAGE, '.' },
		SMenuItem{ F_0 },
		SMenuItem{ F_COPYFNAME, 'F' },
		SMenuItem{ F_COPYPATH, '\\' },
		SMenuItem{ F_COPYDIRPATH, 'O' },
		SMenuItem{ F_0 },
		SMenuItem{ F_OPEN_FOLDER_IN_EXPLORER, 'E' },
		SMenuItem{ F_OPEN_COMMAND_PROMPT, 'W' },
		SMenuItem{ F_OPEN_COMMAND_PROMPT_AS_ADMIN, 'w' },
		SMenuItem{ F_OPEN_POWERSHELL, 'P' },
		SMenuItem{ F_OPEN_POWERSHELL_AS_ADMIN, 'p' },
		SMenuItem{ F_PROPERTY_FILE, 'F' },
	};

	constexpr std::array custMenu = {
		SMenuItem{ F_FILEOPEN, 'O' },
		SMenuItem{ F_FILESAVE, 'S' },
		SMenuItem{ F_NEXTWINDOW, 'N' },
		SMenuItem{ F_TOLOWER, 'L' },
		SMenuItem{ F_TOUPPER, 'U' },
		SMenuItem{ F_0 },
		SMenuItem{ F_WINCLOSE, 'C' },
	};

	constexpr std::array tabRMenu = {
		SMenuItem{ F_FILESAVE, 'S' },
		SMenuItem{ F_FILESAVEAS_DIALOG, 'A' },
		SMenuItem{ F_FILECLOSE, 'R' },
		SMenuItem{ F_FILECLOSE_OPEN, 'L' },
		SMenuItem{ F_WINCLOSE, 'C' },
		SMenuItem{ F_FILE_REOPEN, 'W' },
		SMenuItem{ F_0 },
		SMenuItem{ F_COPYFNAME, 'F' },
		SMenuItem{ F_COPYPATH },
		SMenuItem{ F_COPYDIRPATH },
		SMenuItem{ F_0 },
		SMenuItem{ F_OPEN_FOLDER_IN_EXPLORER, 'F' },
		SMenuItem{ F_OPEN_COMMAND_PROMPT, 'W' },
		SMenuItem{ F_OPEN_COMMAND_PROMPT_AS_ADMIN, 'w' },
		SMenuItem{ F_OPEN_POWERSHELL, 'P' },
		SMenuItem{ F_OPEN_POWERSHELL_AS_ADMIN, 'p' },
		SMenuItem{ F_0 },
		SMenuItem{ F_GROUPCLOSE, 'G' },
		SMenuItem{ F_TAB_CLOSEOTHER, 'O' },
		SMenuItem{ F_TAB_CLOSELEFT, 'H' },
		SMenuItem{ F_TAB_CLOSERIGHT, 'M' },
		SMenuItem{ F_0 },
		SMenuItem{ F_TAB_MOVERIGHT, '0' },
		SMenuItem{ F_TAB_MOVELEFT, '1' },
		SMenuItem{ F_TAB_SEPARATE, 'E' },
		SMenuItem{ F_TAB_JOINTNEXT, 'X' },
		SMenuItem{ F_TAB_JOINTPREV, 'V' },
	};

	for (int i = 0; i < MAX_CUSTOM_MENU; ++i) {
		EXPECT_THAT(sCustomMenu.m_szCustMenuNameArr[i], StrEq(L""));
		EXPECT_THAT(sCustomMenu.m_bCustMenuPopupArr[i], IsTrue());
	}

	/* 右クリックメニュー */
	EXPECT_THAT(sCustomMenu.m_nCustMenuItemNumArr[EDIT_RMENU], std::size(editRMenu));
	for (size_t i = 0; i < std::size(editRMenu); ++i) {
		EXPECT_THAT(sCustomMenu.m_nCustMenuItemFuncArr[EDIT_RMENU][i], editRMenu[i].m_eFuncCode);
		EXPECT_THAT(sCustomMenu.m_nCustMenuItemKeyArr [EDIT_RMENU][i], editRMenu[i].m_chAccessKey);
	}

	/* カスタムメニュー１ */
	EXPECT_THAT(sCustomMenu.m_nCustMenuItemNumArr[CUST_MENU], std::size(custMenu));
	for (size_t i = 0; i < std::size(custMenu); ++i) {
		EXPECT_THAT(sCustomMenu.m_nCustMenuItemFuncArr[CUST_MENU][i], custMenu[i].m_eFuncCode);
		EXPECT_THAT(sCustomMenu.m_nCustMenuItemKeyArr [CUST_MENU][i], custMenu[i].m_chAccessKey);
	}

	/* タブメニュー */
	EXPECT_THAT(sCustomMenu.m_nCustMenuItemNumArr[TAB_RMENU], std::size(tabRMenu));
	for (size_t i = 0; i < std::size(tabRMenu); ++i) {
		EXPECT_THAT(sCustomMenu.m_nCustMenuItemFuncArr[TAB_RMENU][i], tabRMenu[i].m_eFuncCode);
		EXPECT_THAT(sCustomMenu.m_nCustMenuItemKeyArr [TAB_RMENU][i], tabRMenu[i].m_chAccessKey);
	}

	return true;
}

// [ツールバー]タブ
MATCHER(IsInitializedCommonSettingToolBar, "Checks if CommonSetting_ToolBar is properly initialized") {
	const CommonSetting_ToolBar& sToolBar = arg;

	constexpr std::array defaultTools = {
		1,		//F_FILENEW,			//新規作成
		25,		//F_FILEOPEN_DROPDOWN,	//ファイルを開く(DropDown)
		3,		//F_FILESAVE,			//上書き保存
		4,		//F_FILESAVEAS_DIALOG,	//名前を付けて保存
		0,		//F_SEPARATOR,

		33,		//F_UNDO,				//元に戻す(Undo)
		34,		//F_REDO,				//やり直し(Redo)
		0,		//F_SEPARATOR,

		87,		//F_JUMPHIST_PREV,		//移動履歴: 前へ
		88,		//F_JUMPHIST_NEXT,		//移動履歴: 次へ
		0,		//F_SEPARATOR,

		225,	//F_SEARCH_DIALOG,		//検索
		226,	//F_SEARCH_NEXT,		//次を検索
		227,	//F_SEARCH_PREV,		//前を検索
		228,	//F_REPLACE_DIALOG,		//置換
		229,	//F_SEARCH_CLEARMARK,	//検索マークのクリア
		230,	//F_GREP_DIALOG,		//Grep
		0,		//F_SEPARATOR,

		232,	//F_OUTLINE,			//アウトライン解析
		0,		//F_SEPARATOR,

		264,	//F_TYPE_LIST,			//タイプ別設定一覧
		265,	//F_OPTION_TYPE,			//タイプ別設定
		266,	//F_OPTION,				//共通設定
		0,		//F_SEPARATOR,

		346,	//F_MENU_ALLFUNC,			//コマンド一覧
	};

	EXPECT_THAT(sToolBar.m_nToolBarButtonNum, std::size(defaultTools));
	for (size_t i = 0; i < std::size(defaultTools); ++i) {
		EXPECT_THAT(sToolBar.m_nToolBarButtonIdxArr[i], Eq(defaultTools[i]));
	}

	EXPECT_THAT(sToolBar.m_bToolBarIsFlat, IsFalse());

	return true;
}

// [強調キーワード]タブ
MATCHER(IsInitializedCommonSettingSpecialKeyword, "Checks if CommonSetting_SpecialKeyword is properly initialized") {
	const CommonSetting_SpecialKeyword& sSpecialKeyword = arg;
	const auto& cKeyWordSetMgr = sSpecialKeyword.m_CKeyWordSetMgr;

	EXPECT_THAT(cKeyWordSetMgr.m_nCurrentKeyWordSetIdx, 0);

	//InitKeyword( m_pShareData );
	size_t nIdx = 0;

	// 不具合。 構造体がプライベートメンバーを含むため、まともにテストできない。
#define CheckKeyword(name,case_sensitive) \
	EXPECT_THAT(cKeyWordSetMgr.m_szSetNameArr[nIdx], StrEq((name))); \
	EXPECT_THAT(cKeyWordSetMgr.m_bKEYWORDCASEArr[nIdx], (case_sensitive)); \
	++nIdx;

	CheckKeyword(L"C/C++",			true);
	CheckKeyword(L"HTML",			false);
	CheckKeyword(L"PL/SQL",			false);
	CheckKeyword(L"COBOL",			true);
	CheckKeyword(L"Java",			true);
	CheckKeyword(L"CORBA IDL",		true);
	CheckKeyword(L"AWK",			true);
	CheckKeyword(L"MS-DOS batch",	false);
	CheckKeyword(L"Pascal",			false);
	CheckKeyword(L"TeX",			true);
	CheckKeyword(L"TeX2",			true);
	CheckKeyword(L"Perl",			true);
	CheckKeyword(L"Perl2",			true);
	CheckKeyword(L"Visual Basic",	false);
	CheckKeyword(L"Visual Basic2",	false);
	CheckKeyword(L"Rich Text",		true);
	CheckKeyword(L"Python",			true);

#undef CheckKeyword
	EXPECT_EQ(static_cast<int>(nIdx), cKeyWordSetMgr.m_nKeyWordSetNum);

	EXPECT_THAT(sSpecialKeyword.m_szKeyWordSetDir, StrEq(""));	//未使用。削除可？

	return true;
}

// [支援]タブ
MATCHER_P2(IsInitializedCommonSettingHelper, lfIconTitle, nIconPointSize, "Checks if CommonSetting_Helper is properly initialized") {
    const CommonSetting_Helper& sHelper = arg;

	EXPECT_THAT(sHelper.m_lf, lfIconTitle);
	EXPECT_THAT(sHelper.m_nPointSize, nIconPointSize);

	EXPECT_THAT(sHelper.m_szExtHelp, StrEq(L""));
	EXPECT_THAT(sHelper.m_szExtHtmlHelp, StrEq(L""));
		
	EXPECT_THAT(sHelper.m_szMigemoDll, StrEq(L""));
	EXPECT_THAT(sHelper.m_szMigemoDict, StrEq(L""));

	EXPECT_THAT(sHelper.m_bHtmlHelpIsSingle, IsTrue());

	EXPECT_THAT(sHelper.m_bHokanKey_RETURN, IsTrue());
	EXPECT_THAT(sHelper.m_bHokanKey_TAB, IsFalse());
	EXPECT_THAT(sHelper.m_bHokanKey_RIGHT, IsTrue());

	return true;
}

// [アウトライン]タブ
MATCHER(IsInitializedCommonSettingOutLine, "Checks if CommonSetting_OutLine is properly initialized") {
	const CommonSetting_OutLine& sOutline = arg;

	EXPECT_THAT(sOutline.DockProfile(), 0);
	EXPECT_THAT(sOutline.SyncsDocking(), IsTrue());
	EXPECT_THAT(sOutline.DockVisible(), IsFalse());
	EXPECT_THAT(sOutline.DockSide(), DOCKSIDE_FLOAT);
	EXPECT_THAT(sOutline.DockLeftWidth(), 0);
	EXPECT_THAT(sOutline.DockTopHeight(), 0);
	EXPECT_THAT(sOutline.DockRightWidth(), 0);
	EXPECT_THAT(sOutline.DockBottomHeight(), 0);
	EXPECT_THAT(sOutline.DockedMode(), OUTLINE_TEXT);
	EXPECT_THAT(sOutline.AutoCloseOnJump(), IsFalse());
	EXPECT_THAT(sOutline.SkipBlankBookmarks(), IsFalse());
	EXPECT_THAT(sOutline.FocusOnJump(), IsFalse());

	EXPECT_THAT(sOutline.FileTree().UsesProject(), IsTrue());
	EXPECT_THAT(sOutline.FileTree().Items().size(), 1);
	EXPECT_THAT(sOutline.FileTree().Slots()[0].Type(), EFileTreeItemType_Grep );
	EXPECT_THAT(sOutline.FileTree().Slots()[0].Target(), StrEq(L"."));
	EXPECT_THAT(sOutline.FileTree().Slots()[0].Label(), StrEq(L""));
	EXPECT_THAT(sOutline.FileTree().Slots()[0].Depth(), 0);
	EXPECT_THAT(sOutline.FileTree().Slots()[0].Pattern(), StrEq(L"*.*"));
	EXPECT_THAT(sOutline.FileTree().Slots()[0].IgnoreHidden(), IsTrue());
	EXPECT_THAT(sOutline.FileTree().Slots()[0].IgnoreReadOnly(), IsFalse());
	EXPECT_THAT(sOutline.FileTree().Slots()[0].IgnoreSystem(), IsFalse());

	for (size_t i = 1; i < std::size(sOutline.FileTree().Slots()); ++i) {
		const auto& item = sOutline.FileTree().Slots()[i];
		EXPECT_THAT(item.Type(), EFileTreeItemType_Grep );
		EXPECT_THAT(item.Target(), StrEq(L""));
		EXPECT_THAT(item.Label(), StrEq(L""));
		EXPECT_THAT(item.Depth(), 0);
		EXPECT_THAT(item.Pattern(), StrEq(L""));
		EXPECT_THAT(item.IgnoreHidden(), IsTrue());
		EXPECT_THAT(item.IgnoreReadOnly(), IsFalse());
		EXPECT_THAT(item.IgnoreSystem(), IsFalse());
	}

	EXPECT_THAT(sOutline.DefaultFileTreeIni(), StrEq(L"_sakurafiletree.ini"));

	return true;
}

// [ファイル内容比較]タブ
MATCHER(IsInitializedCommonSettingCompare, "Checks if CommonSetting_Compare is properly initialized") {
    const CommonSetting_Compare& sCompare = arg;

	EXPECT_THAT(sCompare.m_bCompareAndTileHorz, IsTrue());

	return true;
}

// [ビュー]タブ
MATCHER_P(IsInitializedCommonSettingView, lf, "Checks if CommonSetting_View is properly initialized") {
    const CommonSetting_View& sView = arg;

	EXPECT_THAT(sView.m_lf, lf);
	EXPECT_THAT(sView.m_nPointSize,
		theme::CThemeService::FontSpec(theme::ThemeFontKind::Editor).pointSize * 10);
	EXPECT_THAT(sView.m_bFontIs_FIXED_PITCH, IsTrue());

	return true;
}

// [マクロ]タブ
MATCHER_P(IsInitializedCommonSettingMacro, iniFolder, "Checks if CommonSetting_Macro is properly initialized") {
    const CommonSetting_Macro& sMacro = arg;

	EXPECT_THAT(sMacro.m_szKeyMacroFileName, StrEq(L""));

	EXPECT_THAT(sMacro.m_szMACROFOLDER, StrEq(iniFolder));

	EXPECT_THAT(sMacro.m_nMacroOnOpened, -1);
	EXPECT_THAT(sMacro.m_nMacroOnTypeChanged, -1);
	EXPECT_THAT(sMacro.m_nMacroOnSave, -1);
	EXPECT_THAT(sMacro.m_nMacroCancelTimer, 10);

	return true;
}

// [ファイル名表示]タブ
MATCHER(IsInitializedCommonSettingFileName, "Checks if CommonSetting_FileName is properly initialized") {
    const CommonSetting_FileName& sFileName = arg;

	EXPECT_THAT(sFileName.m_bTransformShortPath, IsTrue());
	EXPECT_THAT(sFileName.m_nTransformShortMaxWidth, 100);

	const std::array defaultConversions = {
		std::make_pair<std::wstring, std::wstring>( LR"(%DeskTop%\)",           LS(STR_TRANSNAME_DESKTOP) ),
		std::make_pair<std::wstring, std::wstring>( LR"(%Personal%\)",          LS(STR_TRANSNAME_MYDOC) ),
		std::make_pair<std::wstring, std::wstring>( LR"(%Cache%\Content.IE5\)", LS(STR_TRANSNAME_IE) ),
		std::make_pair<std::wstring, std::wstring>( LR"(%TEMP%\)",              LS(STR_TRANSNAME_TEMP) ),
		std::make_pair<std::wstring, std::wstring>( LR"(%Common DeskTop%\)",    LS(STR_TRANSNAME_COMDESKTOP) ),
		std::make_pair<std::wstring, std::wstring>( LR"(%Common Documents%\)",  LS(STR_TRANSNAME_COMDOC) ),
		std::make_pair<std::wstring, std::wstring>( LR"(%AppData%\)",           LS(STR_TRANSNAME_APPDATA) )
	};

	EXPECT_THAT(sFileName.m_nTransformFileNameArrNum, defaultConversions.size());

	for (size_t i = 0; i < defaultConversions.size(); ++i) {
		EXPECT_THAT(sFileName.m_szTransformFileNameFrom[i], StrEq(defaultConversions[i].first));
		EXPECT_THAT(sFileName.m_szTransformFileNameTo[i], StrEq(defaultConversions[i].second));
	}

	for (size_t i = defaultConversions.size(); i < MAX_TRANSFORM_FILENAME; ++i) {
		EXPECT_THAT(sFileName.m_szTransformFileNameFrom[i], StrEq(L""));
		EXPECT_THAT(sFileName.m_szTransformFileNameTo[i], StrEq(L""));
	}

	return true;
}

// [その他]タブ
MATCHER(IsInitializedCommonSettingOthers, "Checks if CommonSetting_Others is properly initialized") {
    const CommonSetting_Others& sOthers = arg;

	EXPECT_THAT(sOthers.m_rcOpenDialog,       RECT{});
	EXPECT_THAT(sOthers.m_rcCompareDialog,    RECT{});
	EXPECT_THAT(sOthers.m_rcDiffDialog,       RECT{});
	EXPECT_THAT(sOthers.m_rcFavoriteDialog,   RECT{});
	EXPECT_THAT(sOthers.m_rcTagJumpDialog,    RECT{});
	EXPECT_THAT(sOthers.m_rcWindowListDialog, RECT{});

	EXPECT_THAT(sOthers.m_bIniReadOnly, IsFalse());

	return true;
}

// [ステータスバー]タブ
MATCHER(IsInitializedCommonSettingStatusbar, "Checks if CommonSetting_Statusbar is properly initialized") {
    const CommonSetting_Statusbar& sStatusbar = arg;

	EXPECT_THAT(sStatusbar.m_bDispUniInSjis, IsFalse());
	EXPECT_THAT(sStatusbar.m_bDispUniInJis, IsFalse());
	EXPECT_THAT(sStatusbar.m_bDispUniInEuc, IsFalse());
	EXPECT_THAT(sStatusbar.m_bDispUtf8Codepoint, IsTrue());
	EXPECT_THAT(sStatusbar.m_bDispSPCodepoint, IsTrue());
	EXPECT_THAT(sStatusbar.m_bDispSelCountByByte, IsFalse());
	EXPECT_THAT(sStatusbar.m_bDispColByChar, IsFalse());

	return true;
}

// [プラグイン]タブ
MATCHER(IsInitializedCommonSettingPlugin, "Checks if CommonSetting_Plugin is properly initialized") {
    const CommonSetting_Plugin& sPlugin = arg;

	EXPECT_THAT(sPlugin.m_bEnablePlugin, IsFalse());

	for (int nPlugin = 0; nPlugin < MAX_PLUGIN; ++nPlugin) {
		EXPECT_THAT(sPlugin.m_PluginTable[nPlugin].m_szName, StrEq(L""));
		EXPECT_THAT(sPlugin.m_PluginTable[nPlugin].m_szId, StrEq(L""));
		EXPECT_THAT(sPlugin.m_PluginTable[nPlugin].m_state, PLS_NONE);
	}

	return true;
}

// [メインメニュー]タブ
MATCHER(IsInitializedCommonSettingMainMenu, "Checks if CommonSetting_MainMenu is properly initialized") {
    const CommonSetting_MainMenu& sMainMenu = arg;

	constexpr std::array mainMenuTable = {
		SMenuItem{ 0, 34052, 'F' },
		SMenuItem{ 1, 30101, 'N' },
		SMenuItem{ 1, 30110, 'W' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 30102, 'O' },
		SMenuItem{ 1, 30997, 'F' },
		SMenuItem{ 1, 31002, 'W' },
		SMenuItem{ 1, 34061, 'R' },
		SMenuItem{ 2, 29007 },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 31003, 'A' },
		SMenuItem{ 1, 31004, 'S' },
		SMenuItem{ 1, 31005, 'D' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 30103, 'S' },
		SMenuItem{ 1, 30104, 'A' },
		SMenuItem{ 1, 30120, 'L' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 31007, 'C' },
		SMenuItem{ 1, 31006, 'F' },
		SMenuItem{ 1, 31320, 'W' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 30195, 'X' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 30109, 'E' },
		SMenuItem{ 1, 30105, 'C' },
		SMenuItem{ 1, 30107, 'L' },
		SMenuItem{ 1, 34005, 'W' },
		SMenuItem{ 2, 30119, 'W' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30111, 'S' },
		SMenuItem{ 2, 30112, 'J' },
		SMenuItem{ 2, 30113, 'E' },
		SMenuItem{ 2, 30122, 'L' },
		SMenuItem{ 2, 30114, 'U' },
		SMenuItem{ 2, 30117, 'N' },
		SMenuItem{ 2, 30115, '8' },
		SMenuItem{ 2, 30118, 'C' },
		SMenuItem{ 2, 30116, '7' },
		SMenuItem{ 1, 30150, 'P' },
		SMenuItem{ 1, 30151, 'V' },
		SMenuItem{ 1, 30152, 'U' },
		SMenuItem{ 1, 30190, 'T' },
		SMenuItem{ 1, 30180, 'B' },
		SMenuItem{ 1, 31380, 'G' },
		SMenuItem{ 1, 30194, 'Q' },
		SMenuItem{ 0, 34053, 'E' },
		SMenuItem{ 1, 30210, 'U' },
		SMenuItem{ 1, 30211, 'R' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 30601, 'T' },
		SMenuItem{ 1, 30602, 'C' },
		SMenuItem{ 1, 30604, 'P' },
		SMenuItem{ 1, 30221, 'D' },
		SMenuItem{ 1, 30401, 'A' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 30285, 'R' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 30603, 'L' },
		SMenuItem{ 1, 30608, 'H' },
		SMenuItem{ 1, 30605, 'X' },
		SMenuItem{ 1, 30222, 'B' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 34008, 'I' },
		SMenuItem{ 2, 30790, 'D' },
		SMenuItem{ 2, 30791, 'T' },
		SMenuItem{ 2, 30792, 'C' },
		SMenuItem{ 2, 30794, 'F' },
		SMenuItem{ 2, 30795, 'O' },
		SMenuItem{ 1, 34012, 'V' },
		SMenuItem{ 2, 30230, 'L' },
		SMenuItem{ 2, 30231, 'R' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30400, 'W' },
		SMenuItem{ 2, 30232, 'T' },
		SMenuItem{ 2, 30233, 'D' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30240, 'U' },
		SMenuItem{ 2, 30241, 'K' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30242, 'H' },
		SMenuItem{ 2, 30243, 'E' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30244, 'X' },
		SMenuItem{ 2, 30245, 'Y' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30250, '2' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30260, 'A' },
		SMenuItem{ 2, 30261, 'B' },
		SMenuItem{ 2, 30262, 'S' },
		SMenuItem{ 2, 30263, 'P' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30610, '@' },
		SMenuItem{ 2, 30611, '.' },
		SMenuItem{ 2, 30612, ':' },
		SMenuItem{ 2, 30613, 'C' },
		SMenuItem{ 2, 30614, 'F' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30622, '-' },
		SMenuItem{ 2, 30620, '\\' },
		SMenuItem{ 2, 30621, '^' },
		SMenuItem{ 1, 34010, 'O' },
		SMenuItem{ 2, 30315, 'Q' },
		SMenuItem{ 2, 30316, 'K' },
		SMenuItem{ 2, 30320, 'L' },
		SMenuItem{ 2, 30321, 'R' },
		SMenuItem{ 2, 30383, 'A' },
		SMenuItem{ 2, 30382, 'Z' },
		SMenuItem{ 2, 30332, 'H' },
		SMenuItem{ 2, 30333, 'E' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30342, 'U' },
		SMenuItem{ 2, 30343, 'D' },
		SMenuItem{ 2, 30350, 'T' },
		SMenuItem{ 2, 30351, 'B' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30360, 'C' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30920, 'J' },
		SMenuItem{ 2, 30909, 'I' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30370, 'P' },
		SMenuItem{ 2, 30371, 'N' },
		SMenuItem{ 2, 30372, 'S' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30988 },
		SMenuItem{ 2, 30989 },
		SMenuItem{ 2, 30393 },
		SMenuItem{ 2, 30394 },
		SMenuItem{ 1, 34011, 'S' },
		SMenuItem{ 2, 30400, 'W' },
		SMenuItem{ 2, 30401, 'A' },
		SMenuItem{ 2, 30410, 'S' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30415, 'Q' },
		SMenuItem{ 2, 30416, 'K' },
		SMenuItem{ 2, 30420, 'L' },
		SMenuItem{ 2, 30421, 'R' },
		SMenuItem{ 2, 30483, '2' },
		SMenuItem{ 2, 30482, '8' },
		SMenuItem{ 2, 30432, 'H' },
		SMenuItem{ 2, 30433, 'T' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30442, 'U' },
		SMenuItem{ 2, 30443, 'D' },
		SMenuItem{ 2, 30450, '1' },
		SMenuItem{ 2, 30451, '9' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30484 },
		SMenuItem{ 2, 30485 },
		SMenuItem{ 1, 34051, 'F' },
		SMenuItem{ 2, 30510, 'S' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30515, 'Q' },
		SMenuItem{ 2, 30516, 'K' },
		SMenuItem{ 2, 30520, 'L' },
		SMenuItem{ 2, 30521, 'R' },
		SMenuItem{ 2, 30530, 'A' },
		SMenuItem{ 2, 30532, 'H' },
		SMenuItem{ 2, 30533, 'T' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30542, 'U' },
		SMenuItem{ 2, 30543, 'D' },
		SMenuItem{ 2, 30550, '1' },
		SMenuItem{ 2, 30551, '9' },
		SMenuItem{ 1, 34009, 'K' },
		SMenuItem{ 2, 30280, 'L' },
		SMenuItem{ 2, 30281, 'R' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30282, 'A' },
		SMenuItem{ 2, 30283, 'D' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30284, 'U' },
		SMenuItem{ 0, 34054, 'C' },
		SMenuItem{ 1, 30800, 'L' },
		SMenuItem{ 1, 30801, 'U' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 30810, 'F' },
		SMenuItem{ 1, 30811, 'Z' },
		SMenuItem{ 1, 30812, 'N' },
		SMenuItem{ 1, 30816, 'A' },
		SMenuItem{ 1, 30815, 'M' },
		SMenuItem{ 1, 30817, 'J' },
		SMenuItem{ 1, 30813, 'K' },
		SMenuItem{ 1, 30814, 'H' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 30830, 'S' },
		SMenuItem{ 1, 30831, 'T' },
		SMenuItem{ 1, 34013, 'C' },
		SMenuItem{ 2, 30850, 'A' },
		SMenuItem{ 2, 30851, 'M' },
		SMenuItem{ 2, 30852, 'W' },
		SMenuItem{ 2, 30853, 'U' },
		SMenuItem{ 2, 30856, 'N' },
		SMenuItem{ 2, 30854, 'T' },
		SMenuItem{ 2, 30855, 'F' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30860, 'J' },
		SMenuItem{ 2, 30861, 'E' },
		SMenuItem{ 2, 30862, '8' },
		SMenuItem{ 2, 30863, '7' },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 30870, 'B' },
		SMenuItem{ 2, 30880, 'D' },
		SMenuItem{ 0, 34055, 'S' },
		SMenuItem{ 1, 30901, 'F' },
		SMenuItem{ 1, 30902, 'N' },
		SMenuItem{ 1, 30903, 'P' },
		SMenuItem{ 1, 30904, 'R' },
		SMenuItem{ 1, 30905, 'C' },
		SMenuItem{ 1, 30909, 'I' },
		SMenuItem{ 1, 34048, 'S' },
		SMenuItem{ 2, 30981, 'F' },
		SMenuItem{ 2, 30982, 'B' },
		SMenuItem{ 2, 30983, 'R' },
		SMenuItem{ 2, 30984, 'X' },
		SMenuItem{ 2, 30985, 'M' },
		SMenuItem{ 2, 30986, 'N' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 34047, 'M' },
		SMenuItem{ 2, 30970, 'S' },
		SMenuItem{ 2, 30971, 'A' },
		SMenuItem{ 2, 30972, 'Z' },
		SMenuItem{ 2, 30973, 'X' },
		SMenuItem{ 2, 30974, 'V' },
		SMenuItem{ 1, 30910, 'G' },
		SMenuItem{ 1, 30912 },
		SMenuItem{ 1, 30920, 'J' },
		SMenuItem{ 1, 30930, 'L' },
		SMenuItem{ 1, 30990, 'E' },
		SMenuItem{ 1, 30940, 'T' },
		SMenuItem{ 1, 30941, 'B' },
		SMenuItem{ 1, 30943 },
		SMenuItem{ 1, 30944 },
		SMenuItem{ 1, 30946 },
		SMenuItem{ 1, 30162, 'C' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 30950, '@' },
		SMenuItem{ 1, 30976, 'D' },
		SMenuItem{ 1, 30978 },
		SMenuItem{ 1, 30979 },
		SMenuItem{ 1, 30980 },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 30960, '[' },
		SMenuItem{ 0, 34056, 'T' },
		SMenuItem{ 1, 31250, 'R' },
		SMenuItem{ 1, 31251, 'M' },
		SMenuItem{ 1, 31252, 'A' },
		SMenuItem{ 1, 31253, 'D' },
		SMenuItem{ 1, 34022, 'B' },
		SMenuItem{ 2, 29005 },
		SMenuItem{ 1, 31254, 'E' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 31270, 'X' },
		SMenuItem{ 1, 30170, 'P' },
		SMenuItem{ 1, 30171, 'S' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 31430, '/' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 29006 },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 34023, 'U' },
		SMenuItem{ 2, 29004 },
		SMenuItem{ 0, 34057, 'O' },
		SMenuItem{ 1, 31100, 'T' },
		SMenuItem{ 1, 31101, 'K' },
		SMenuItem{ 1, 31103, 'M' },
		SMenuItem{ 1, 31102, 'S' },
		SMenuItem{ 1, 31104, 'N' },
		SMenuItem{ 1, 30991, 'V' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 31110, 'L' },
		SMenuItem{ 1, 31111, 'Y' },
		SMenuItem{ 1, 31112, 'C' },
		SMenuItem{ 1, 31120, 'F' },
		SMenuItem{ 1, 31113, 'O' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 32805, 'X' },
		SMenuItem{ 2, 31141, 'X' },
		SMenuItem{ 2, 31142, 'S' },
		SMenuItem{ 2, 31143, 'W' },
		SMenuItem{ 1, 31140, 'W' },
		SMenuItem{ 1, 31144, 'B' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 31001, 'I' },
		SMenuItem{ 1, 30185, 'R' },
		SMenuItem{ 1, 31431, 'H' },
		SMenuItem{ 1, 31010, 'A' },
		SMenuItem{ 1, 34044, 'E' },
		SMenuItem{ 2, 31081, 'C' },
		SMenuItem{ 2, 31082, 'L' },
		SMenuItem{ 2, 31083, 'R' },
		SMenuItem{ 0, 34058, 'W' },
		SMenuItem{ 1, 31310, '-' },
		SMenuItem{ 1, 31311, 'I' },
		SMenuItem{ 1, 31312, 'S' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 31320, 'C' },
		SMenuItem{ 1, 31321, 'Q' },
		SMenuItem{ 1, 31388, 'O' },
		SMenuItem{ 1, 31340, 'N' },
		SMenuItem{ 1, 31341, 'P' },
		SMenuItem{ 1, 31336, 'W' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 31330, 'E' },
		SMenuItem{ 1, 31331, 'H' },
		SMenuItem{ 1, 31332, 'T' },
		SMenuItem{ 1, 31334, 'F' },
		SMenuItem{ 1, 34000, 'B' },
		SMenuItem{ 2, 31333, 'B' },
		SMenuItem{ 2, 31380, 'G' },
		SMenuItem{ 2, 31389, 'H' },
		SMenuItem{ 2, 31390, 'M' },
		SMenuItem{ 2, 31381, 'N' },
		SMenuItem{ 2, 31382, 'P' },
		SMenuItem{ 2, 31383, 'R' },
		SMenuItem{ 2, 31384, 'L' },
		SMenuItem{ 2, 31385, 'E' },
		SMenuItem{ 2, 31386, 'X' },
		SMenuItem{ 2, 31387, 'V' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 31350, 'V' },
		SMenuItem{ 1, 31352, 'Y' },
		SMenuItem{ 1, 31351, 'M' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 31360, 'R' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 31370, 'U' },
		SMenuItem{ 1, 31337, 'D' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 34060, 'A' },
		SMenuItem{ 2, 29001 },
		SMenuItem{ 0, 34059, 'H' },
		SMenuItem{ 1, 31440, 'O' },
		SMenuItem{ 1, 31441, 'S' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 31445, 'M' },
		SMenuItem{ 1, 30630, 'Q' },
		SMenuItem{ 1, 31450, 'E' },
		SMenuItem{ 1, 31451, 'H' },
		SMenuItem{ 1, 1 },
		SMenuItem{ 1, 31455, 'A' },
	};

	EXPECT_THAT(sMainMenu.m_nVersion, 0);
	EXPECT_THAT(sMainMenu.m_nMainMenuNum, std::size(mainMenuTable));
	for (size_t i = 0; i < std::size(mainMenuTable); ++i) {
		EXPECT_THAT(sMainMenu.m_cMainMenuTbl[i].Level(),  mainMenuTable[i].m_nLevel)      << L"Unexpected value at index " << i << L", funccode " << mainMenuTable[i].m_eFuncCode << L"("  << int(mainMenuTable[i].m_eFuncCode) << L")";
		EXPECT_THAT(sMainMenu.m_cMainMenuTbl[i].Type(),   mainMenuTable[i].GetType())     << L"Unexpected value at index " << i << L", funccode " << mainMenuTable[i].m_eFuncCode << L"("  << int(mainMenuTable[i].m_eFuncCode) << L")";
		EXPECT_THAT(sMainMenu.m_cMainMenuTbl[i].Command(),   mainMenuTable[i].m_eFuncCode)   << L"Unexpected value at index " << i << L", funccode " << mainMenuTable[i].m_eFuncCode << L"("  << int(mainMenuTable[i].m_eFuncCode) << L")";
		EXPECT_THAT(sMainMenu.m_cMainMenuTbl[i].Key()[0], mainMenuTable[i].m_chAccessKey) << L"Unexpected value at index " << i << L", funccode " << mainMenuTable[i].m_eFuncCode << L"("  << int(mainMenuTable[i].m_eFuncCode) << L")";
		EXPECT_THAT(sMainMenu.m_cMainMenuTbl[i].Name(),   StrEq(L""));
	}
	for (size_t i = std::size(mainMenuTable); i < std::size(sMainMenu.m_cMainMenuTbl); ++i) {
		EXPECT_THAT(sMainMenu.m_cMainMenuTbl[i].Level(),  0);
		EXPECT_THAT(sMainMenu.m_cMainMenuTbl[i].Type(),   T_NODE);
		EXPECT_THAT(sMainMenu.m_cMainMenuTbl[i].Command(),   F_0);
		EXPECT_THAT(sMainMenu.m_cMainMenuTbl[i].Key()[0], '\0');
		EXPECT_THAT(sMainMenu.m_cMainMenuTbl[i].Name(),   StrEq(L""));
	}

	constexpr std::array mainMenuTopIdxs = {
		0,
		46,
		174,
		205,
		245,
		264,
		293,
		333,
	};

	for (size_t i = 0; i < std::size(mainMenuTopIdxs); ++i) {
		EXPECT_THAT(sMainMenu.m_nMenuTopIdx[i], mainMenuTopIdxs[i]) << L"Unexpected value at index " << i;
	}
	for (size_t i = std::size(mainMenuTopIdxs); i < std::size(sMainMenu.m_nMenuTopIdx); ++i) {
		EXPECT_THAT(sMainMenu.m_nMenuTopIdx[i], -1);
	}

	EXPECT_THAT(sMainMenu.m_bMainMenuKeyParentheses, IsTrue());

	return true;
}

// CommonSetting型のマッチャー
MATCHER_P(IsInitializedCommonSetting, iniFolder, "Checks if CommonSetting is properly initialized") {
    const CommonSetting& commonSetting = arg;

	LOGFONT lf{};
	const auto editorFontSpec = theme::CThemeService::FontSpec(theme::ThemeFontKind::Editor);
	lf.lfHeight			= DpiPointsToPixels(-editorFontSpec.pointSize);
	lf.lfWidth			= 0;
	lf.lfEscapement		= 0;
	lf.lfOrientation	= 0;
	lf.lfWeight			= 400;
	lf.lfItalic			= 0x0;
	lf.lfUnderline		= 0x0;
	lf.lfStrikeOut		= 0x0;
	lf.lfCharSet		= DEFAULT_CHARSET;
	lf.lfOutPrecision	= OUT_TT_PRECIS;
	lf.lfClipPrecision	= CLIP_DEFAULT_PRECIS;
	lf.lfQuality		= CLEARTYPE_QUALITY;
	lf.lfPitchAndFamily	= FIXED_PITCH | FF_MODERN;

	::wcsncpy_s(lf.lfFaceName, theme::CThemeService::ResolveFontFamily(theme::ThemeFontKind::Editor), _TRUNCATE);

	LOGFONT lfIconTitle{};
	::SystemParametersInfoW(
		SPI_GETICONTITLELOGFONT,
		sizeof(LOGFONT),
		&lfIconTitle,
		0
	);
	INT nIconPointSize = lfIconTitle.lfHeight >= 0 ? lfIconTitle.lfHeight : DpiPixelsToPoints(-lfIconTitle.lfHeight, 10);
	LOGFONT lfTab = lfIconTitle;
	const auto chromeFontSpec = theme::CThemeService::FontSpec(theme::ThemeFontKind::Chrome);
	lfTab.lfHeight = DpiPointsToPixels(-chromeFontSpec.pointSize);
	lfTab.lfWeight = chromeFontSpec.weight;
	lfTab.lfCharSet = DEFAULT_CHARSET;
	lfTab.lfOutPrecision = OUT_TT_PRECIS;
	lfTab.lfClipPrecision = CLIP_DEFAULT_PRECIS;
	lfTab.lfQuality = CLEARTYPE_QUALITY;
	lfTab.lfPitchAndFamily = DEFAULT_PITCH | FF_DONTCARE;
	::wcsncpy_s(lfTab.lfFaceName, theme::CThemeService::ResolveFontFamily(theme::ThemeFontKind::Chrome), _TRUNCATE);
	const INT nTabPointSize = chromeFontSpec.pointSize * 10;

	// CommonSettingのプロパティを検証
	EXPECT_THAT(commonSetting.m_sWorkbench.m_bAuxiliaryBarVisible, IsFalse());
	EXPECT_THAT(commonSetting.m_sWorkbench.m_nAuxiliaryBarExtent96, Eq(320));
    return true
		&& ExplainMatchResult(IsInitializedCommonSettingGeneral(), commonSetting.m_sGeneral, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingWindow(),  commonSetting.m_sWindow, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingTabBar(lfTab, nTabPointSize),  commonSetting.m_sTabBar, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingEdit(),  commonSetting.m_sEdit, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingFile(),  commonSetting.m_sFile, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingBackup(),  commonSetting.m_sBackup, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingFormat(),  commonSetting.m_sFormat, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingSearch(),  commonSetting.m_sSearch, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingKeyBind(),  commonSetting.m_sKeyBind, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingCustomMenu(),  commonSetting.m_sCustomMenu, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingToolBar(),  commonSetting.m_sToolBar, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingSpecialKeyword(),  commonSetting.m_sSpecialKeyword, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingHelper(lfIconTitle, nIconPointSize),  commonSetting.m_sHelper, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingOutLine(),  commonSetting.m_sOutline, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingCompare(),  commonSetting.m_sCompare, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingView(lf),  commonSetting.m_sView, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingMacro(iniFolder),  commonSetting.m_sMacro, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingFileName(),  commonSetting.m_sFileName, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingOthers(),  commonSetting.m_sOthers, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingStatusbar(),  commonSetting.m_sStatusbar, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingPlugin(),  commonSetting.m_sPlugin, result_listener)
		&& ExplainMatchResult(IsInitializedCommonSettingMainMenu(),  commonSetting.m_sMainMenu, result_listener)
		&& true;
}

// 独自マッチャー: DLLSHAREDATAの初期化を確認
MATCHER_P4(IsInitializedShareData, pszProfileName, isMultiUserSettings, userRootFolder, userSubFolder, "Checks if DLLSHAREDATA is properly initialized") {
    const DLLSHAREDATA& shareData = arg;

	// exe基準のiniファイルパスを得る
	const auto iniPath = GetExeFileName().replace_extension(L".ini");

	// 設定ファイルフォルダー
	auto iniFolder = iniPath;
	iniFolder.remove_filename();

	// iniファイル名を得る
	const auto filename = iniPath.filename();

	// マルチユーザー用のiniファイルパスを組み立てる
	auto& privateIniPath = iniPath; // CShareData::BuildPrivateIniFileName( iniPath, pszProfileName );

	EXPECT_THAT(shareData.StructureVersion(), N_SHAREDATA_VERSION);
	EXPECT_THAT(shareData.MappingSize(), sizeof(DLLSHAREDATA));

	EXPECT_THAT(shareData.ProductVersion().MostSignificant(), MAKELONG(VER_B, VER_A));
	EXPECT_THAT(shareData.ProductVersion().LeastSignificant(), MAKELONG(VER_D, VER_C));
	const SShare_Version example{ MAKELONG(2, 1), MAKELONG(4, 3) };
	WCHAR rendered[32]{};
	example.Format(rendered);
	EXPECT_STREQ(L"1.2.3.4", rendered);
	EXPECT_TRUE(example.IsNewerThan(MAKELONG(1, 1), MAXDWORD));
	EXPECT_TRUE(example.IsNewerThan(MAKELONG(2, 1), MAKELONG(3, 3)));
	EXPECT_FALSE(example.IsNewerThan(MAKELONG(2, 1), MAKELONG(4, 3)));

	//EXPECT_THAT(shareData.Exchange().FileInfo(), Eq(EditInfo()));
	EXPECT_THAT(shareData.Exchange().Caret(), Eq(CLogicPoint()));
	//auto pTypeConfig = std::make_unique<STypeConfig>();
	//EXPECT_THAT(shareData.Exchange().DocumentType(), EqSTypeConfig(*pTypeConfig));

	EXPECT_THAT(shareData.MacroState().IsEditWindowChanging(), IsFalse());
	EXPECT_THAT(shareData.MacroState().IsRecording(), IsFalse());
	EXPECT_THAT(shareData.MacroState().RecordingWindow(), nullptr);

	EXPECT_THAT(EditNodeFixture::Sequence(shareData.WindowNodes()), 0);
	EXPECT_THAT(EditNodeFixture::UntitledSequence(shareData.WindowNodes()), 0);
	EXPECT_THAT(shareData.WindowNodes().GroupSequence(), 0);
	EXPECT_THAT(shareData.WindowNodes().Count(), 0);

	EXPECT_THAT(shareData.Endpoints().TrayWindow(), nullptr);
	EXPECT_THAT(shareData.Endpoints().DebugWindow(), nullptr);

	EXPECT_THAT(shareData.CharacterWidths().HalfFaceName(), StrEq(L""));
	EXPECT_THAT(shareData.CharacterWidths().FullFaceName(), StrEq(L""));
	for (int i = 0; i < std::ssize(shareData.CharacterWidths().PixelWidths()); ++i) {
		EXPECT_THAT(shareData.CharacterWidths().PixelWidths()[i], 0) << L"Unexpected value at index " << i;
	}
	EXPECT_THAT(shareData.CharacterWidths().OverflowMarker(), 0);

	for (int i = 0; i < std::ssize(shareData.CustomColors()); ++i) {
		EXPECT_THAT(shareData.CustomColors()[i], RGB(255, 255, 255)) << L"Unexpected value at index " << i;
	}

	EXPECT_THAT(shareData.PrivateIniFile(), StrEq(privateIniPath));
	EXPECT_THAT(shareData.IniFile(), StrEq(iniPath));

	for (int i = 0; i < std::ssize(shareData.PluginIcons()); ++i) {
		EXPECT_THAT(shareData.PluginIcons()[i], 0) << L"Unexpected value at index " << i;
	}

	EXPECT_THAT(shareData.ToolbarSize(), 0);

	//InitTypeConfigs
	const std::array<std::unique_ptr<CType>, 18> table = {{
		std::make_unique<CType_Basis>(),
		std::make_unique<CType_Text>(),
		std::make_unique<CType_Cpp>(),
		std::make_unique<CType_Html>(),
		std::make_unique<CType_Sql>(),
		std::make_unique<CType_Cobol>(),
		std::make_unique<CType_Java>(),
		std::make_unique<CType_Asm>(),
		std::make_unique<CType_Awk>(),
		std::make_unique<CType_Dos>(),
		std::make_unique<CType_Pascal>(),
		std::make_unique<CType_Tex>(),
		std::make_unique<CType_Perl>(),
		std::make_unique<CType_Python>(),
		std::make_unique<CType_Vb>(),
		std::make_unique<CType_Rich>(),
		std::make_unique<CType_Ini>(),
		std::make_unique<CType_Markdown>()
	}};

	EXPECT_THAT(shareData.TypeCount(), std::size(table));

	{
		constexpr size_t i = 0;
		auto type = std::make_unique<STypeConfig>();
		table[i]->InitTypeConfig(i, *type);
		EXPECT_THAT(shareData.TypeSummaries()[i].Id(), type->Id());
		EXPECT_THAT(shareData.TypeSummaries()[i].Name(), StrEq(type->Name()));
		EXPECT_THAT(shareData.TypeSummaries()[i].Extensions(), StrEq(type->Extensions()));
		EXPECT_THAT(shareData.TypeSummaries()[i].Encoding(), type->Encoding());

		EXPECT_THAT(shareData.BaseType().Index(), type->Index());
		EXPECT_THAT(shareData.BaseType(), EqSTypeConfig(*type));
	}

	static_assert(std::size(table) <= INT_MAX);
	for (size_t i = 1; i < std::size(table); ++i) {
		auto type = std::make_unique<STypeConfig>();
		table[i]->InitTypeConfig(static_cast<int>(i), *type);
		EXPECT_THAT(shareData.TypeSummaries()[i].Id(), type->Id());
		EXPECT_THAT(shareData.TypeSummaries()[i].Name(), StrEq(type->Name()));
		EXPECT_THAT(shareData.TypeSummaries()[i].Extensions(), StrEq(type->Extensions()));
		EXPECT_THAT(shareData.TypeSummaries()[i].Encoding(), type->Encoding());
	}

	for (int i = 0; i < std::ssize(shareData.PrintSettings()); ++i) {
		EXPECT_THAT(shareData.PrintSettings()[i].Name(), StrEq(std::format(L"{:s} {:d}", LS(STR_PRINT_SET_NAME), i + 1))) << L"Unexpected value at index " << i;
		EXPECT_THAT(shareData.PrintSettings()[i].HalfWidthFont(), StrEq(L"ＭＳ 明朝"));
		EXPECT_THAT(shareData.PrintSettings()[i].FullWidthFont(), StrEq(L"ＭＳ 明朝"));
		EXPECT_THAT(shareData.PrintSettings()[i].UseColor(), IsFalse());
		EXPECT_THAT(shareData.PrintSettings()[i].FontWidth(), 12);
		EXPECT_THAT(shareData.PrintSettings()[i].FontHeight(), shareData.PrintSettings()[i].FontWidth() * 2);
		EXPECT_THAT(shareData.PrintSettings()[i].Columns(), 1);
		EXPECT_THAT(shareData.PrintSettings()[i].ColumnGap(), 70);
		EXPECT_THAT(shareData.PrintSettings()[i].WordWrap(), IsTrue());
		EXPECT_THAT(shareData.PrintSettings()[i].KinsokuHead(), IsFalse());
		EXPECT_THAT(shareData.PrintSettings()[i].KinsokuTail(), IsFalse());
		EXPECT_THAT(shareData.PrintSettings()[i].KinsokuReturn(), IsFalse());
		EXPECT_THAT(shareData.PrintSettings()[i].KinsokuPunctuation(), IsFalse());
		EXPECT_THAT(shareData.PrintSettings()[i].ShowLineNumbers(), IsFalse());
		EXPECT_THAT(shareData.PrintSettings()[i].LineSpacing(), 30);
		EXPECT_THAT(shareData.PrintSettings()[i].TopMargin(), 100);
		EXPECT_THAT(shareData.PrintSettings()[i].BottomMargin(), 200);
		EXPECT_THAT(shareData.PrintSettings()[i].LeftMargin(), 200);
		EXPECT_THAT(shareData.PrintSettings()[i].RightMargin(), 100);
		EXPECT_THAT(shareData.PrintSettings()[i].PaperOrientation(), DMORIENT_PORTRAIT);
		EXPECT_THAT(shareData.PrintSettings()[i].PaperSize(), DMPAPER_A4);
		EXPECT_THAT(shareData.PrintSettings()[i].EnabledPositions(true)[0], IsTrue());
		EXPECT_THAT(shareData.PrintSettings()[i].EnabledPositions(true)[1], IsFalse());
		EXPECT_THAT(shareData.PrintSettings()[i].EnabledPositions(true)[2], IsFalse());
		EXPECT_THAT(shareData.PrintSettings()[i].Forms(true)[0], StrEq(L"$f"));
		EXPECT_THAT(shareData.PrintSettings()[i].Forms(true)[1], StrEq(L""));
		EXPECT_THAT(shareData.PrintSettings()[i].Forms(true)[2], StrEq(L""));
		EXPECT_THAT(shareData.PrintSettings()[i].EnabledPositions(false)[0], IsTrue());
		EXPECT_THAT(shareData.PrintSettings()[i].EnabledPositions(false)[1], IsFalse());
		EXPECT_THAT(shareData.PrintSettings()[i].EnabledPositions(false)[2], IsFalse());
		EXPECT_THAT(shareData.PrintSettings()[i].Forms(false)[0], StrEq(L""));
		EXPECT_THAT(shareData.PrintSettings()[i].Forms(false)[1], StrEq(L"- $p -"));
		EXPECT_THAT(shareData.PrintSettings()[i].Forms(false)[2], StrEq(L""));
	}

	EXPECT_THAT(shareData.SettingsLockCount(), 0);

	EXPECT_THAT(shareData.SearchHistory().m_aSearchKeys.size(), 0);
	EXPECT_THAT(shareData.SearchHistory().m_aReplaceKeys.size(), 0);
	EXPECT_THAT(shareData.SearchHistory().m_aGrepFiles.size(), 1);
	EXPECT_THAT(shareData.SearchHistory().m_aGrepFiles[0], StrEq(L"*.*"));
	EXPECT_THAT(shareData.SearchHistory().m_aGrepFolders.size(), 0);

	EXPECT_THAT(shareData.TagJumps().Count(), 0);
	EXPECT_THAT(shareData.TagJumps().Top(), 0);
	EXPECT_THAT(shareData.TagJumps().KeywordCount(), 0);
	EXPECT_THAT(shareData.TagJumps().IgnoreCase(), IsFalse());
	EXPECT_THAT(shareData.TagJumps().PartialMatch(), IsFalse());

	EXPECT_THAT(shareData.History().ExcludedPaths().size(), 0);
	EXPECT_THAT(shareData.History().ImportFolder(), StrEq(iniFolder));
	EXPECT_THAT(shareData.History().Commands().size(), 0);
	EXPECT_THAT(shareData.History().CurrentDirectories().size(), 0);

	EXPECT_THAT(shareData.ExecutionOptions(), 1);
	EXPECT_THAT(shareData.DiffOptions(), 0);
	EXPECT_THAT(shareData.TagCommandLine(), StrEq(L""));
	EXPECT_THAT(shareData.TagOptions(), 0);
	EXPECT_THAT(shareData.JumpUsesLogicalLines(), IsTrue());

	// 期待するプロパティの値を検証
	return shareData.StructureVersion() == N_SHAREDATA_VERSION
		&& shareData.MappingSize() == sizeof(DLLSHAREDATA)
		&& ExplainMatchResult(IsInitializedCommonSetting(iniFolder), shareData.CommonSettings(), result_listener)
		&& true;
}

TEST(DialogBounds, PersistsTheNormalRectangleAndPreservesTheLastUsablePlacement)
{
	struct ResizableDialog final : CDialog {
		ResizableDialog() : CDialog(true, false) {}
		using CDialog::RestoreSavedBounds;
		using CDialog::SaveBounds;
	} dialog;

	const RECT previous{ -960, 20, -320, 500 };
	RECT saved = previous;
	dialog.SaveBounds(saved);
	EXPECT_THAT(saved, previous);

	dialog.RestoreSavedBounds(previous);
	dialog.RestoreSavedBounds({});
	dialog.RestoreSavedBounds({ 100, 80, 50, 90 });
	dialog.RestoreSavedBounds({ LONG_MIN, 10, LONG_MAX, 200 });
	saved = {};
	dialog.SaveBounds(saved);
	EXPECT_THAT(saved, previous);

	const RECT next{ 0, 80, 640, 560 };
	dialog.RestoreSavedBounds(next);
	dialog.SaveBounds(saved);
	EXPECT_THAT(saved, next);
}

TEST(CShareDataMapping, RejectsShortAndIncompatibleViewsWithoutRetainingTheMapping)
{
	CCommandLine commandLine;
	const auto profile = L"RejectedMapping" + std::to_wstring(::GetCurrentProcessId());
	commandLine.SetProfileName(profile.c_str());
	const auto name = GSTR_SHAREDATA + profile;
	using FileMap = cxx::ResourceHolder<&::CloseHandle>;

	// The first object is too small for a complete view. The second can be
	// mapped, but its zero-filled header is incompatible with this version.
	for (const DWORD size : std::array<DWORD, 2>{ 1, sizeof(DLLSHAREDATA) }) {
		SCOPED_TRACE(size);
		CShareData owner;
		{
			FileMap previous{ ::CreateFileMappingW(
				INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_COMMIT, 0, size, name.c_str()) };
			ASSERT_NE(nullptr, previous.get());
			ASSERT_FALSE(owner.InitShareData());
			EXPECT_FALSE(owner.CreatedSharedMemory());
			EXPECT_EQ(nullptr, owner.GetDllShareDataPtr());
			EXPECT_EQ(nullptr, GetDllShareDataPtr());
		}
		// A rejected mapping must be gone even before the failed owner is destroyed.
		const auto handle = ::OpenFileMappingW(FILE_MAP_READ, FALSE, name.c_str());
		const auto error = ::GetLastError();
		FileMap remaining{ handle };
		EXPECT_EQ(nullptr, remaining.get());
		EXPECT_EQ(ERROR_FILE_NOT_FOUND, error);
	}
}

struct CShareDataTest : public ::testing::Test, public env::ShareDataTestSuite {
	/*!
	 * テストスイートの開始前に1回だけ呼ばれる関数
	 */
	static void SetUpTestSuite()
	{
		// CanBeMoveリージョンをテストケースに分割する。（すぐ対応できないのでコメント残し）

		// 共有データがなくてもエラーにならない
		EXPECT_THAT(GetDllShareDataPtr(), IsNull());

		// 共有データがないのでエラー
		EXPECT_FALSE(legacy::shareddata::TryOpenSharedDataCapabilities().has_value());
		EXPECT_THROW((void)legacy::shareddata::RequireSharedDataCapabilities(), std::domain_error);

#pragma region CanBeMove
		struct DialogProbe final : CDialog {
			using CDialog::CDialog;
			static_assert(std::is_const_v<decltype(m_pShareData)>);
			const DLLSHAREDATA* Mapping() const noexcept { return m_pShareData; }
		};

		// 共有データがないのでエラー
		EXPECT_THROW(CRecentEditNode{}, std::domain_error);
		EXPECT_THROW(CDialog(false, true), std::domain_error);	//2つ目の引数がtrueなら共有データ必須

		// 共有データがなくてもエラーにならない
		EXPECT_NO_THROW({
			DialogProbe optional(false, false);
			EXPECT_EQ(nullptr, optional.Mapping());
			EXPECT_EQ(nullptr, optional.GetHwnd());
		});

#pragma endregion CanBeMove

		// 共有データを生成して初期化する
		SetUpShareData();

		// 共有データがあるので値を返す
		EXPECT_THAT(GetDllShareDataPtr(), pcShareData->GetDllShareDataPtr());

#pragma region CanBeMove
		// 必須・任意のどちらも CShareData が所有する同じマッピングを借用する。
		EXPECT_NO_THROW({
			CRecentEditNode recent;
			EXPECT_EQ(pcShareData->GetDllShareDataPtr(), recent.GetShareData());
			DialogProbe dialog(false, true);
			EXPECT_EQ(pcShareData->GetDllShareDataPtr(), dialog.Mapping());
			EXPECT_EQ(nullptr, dialog.GetHwnd());
			DialogProbe optional(false, false);
			EXPECT_EQ(dialog.Mapping(), optional.Mapping());
		});

#pragma endregion CanBeMove
	}

	/*!
	 * テストスイートの終了後に1回だけ呼ばれる関数
	 */
	static void TearDownTestSuite()
	{
		// 共有データを破棄する
		TearDownShareData();

		// 共有データがなくなってもエラーにならない
		EXPECT_THAT(GetDllShareDataPtr(), IsNull());

		// 共有データがなくなったのでエラー
		EXPECT_FALSE(legacy::shareddata::TryOpenSharedDataCapabilities().has_value());
		EXPECT_THROW((void)legacy::shareddata::RequireSharedDataCapabilities(), std::domain_error);
	}
};

/*!
 * @brief CShareData初期化のテスト
 */
TEST_F(CShareDataTest, InitShareData001)
{
	const auto& pszProfileName = L"";
	const auto isMultiUserSettings = false;
	const auto userRootFolder = 0;
	const auto& userSubFolder = L"sakura";

	auto& shareData = *pcShareData->GetDllShareDataPtr();
	EXPECT_THAT(shareData, IsInitializedShareData(pszProfileName, isMultiUserSettings, userRootFolder, userSubFolder));

	EXPECT_THAT(shareData.Exchange().GetBuffer<WCHAR>(), ::testing::SizeIs(Eq(size_t(32000))));
}

TEST_F(CShareDataTest, StandaloneFileLabelsOnlyEscapeAmpersandsInMenuText)
{
	cxx::ResourceHolder<&::DeleteDC> dc{ ::CreateCompatibleDC(nullptr) };
	ASSERT_NE(nullptr, dc.get());
	auto* names = CFileNameManager::getInstance();
	wchar_t caption[_MAX_PATH * 2]{};
	constexpr int capacity = static_cast<int>(std::size(caption));
	ASSERT_TRUE(names->GetMenuFullLabel_File(caption, capacity, L"R&D.txt", 4, dc.get()));
	EXPECT_STREQ(L"R&&D.txt", caption);
	ASSERT_TRUE(names->GetMenuFullLabel_FileNoEscape(caption, capacity, L"R&D.txt", 4, dc.get()));
	EXPECT_STREQ(L"R&D.txt", caption);
	ASSERT_TRUE(names->GetMenuFullLabel_File(caption, capacity, L"", 4, dc.get()));
	EXPECT_STREQ(L"Untitled-4", caption);
}

TEST(KeyWordSet, SortingUsesEachSetsCaseRuleAndPreservesNeighboringRows)
{
	auto keywords = std::make_unique<CKeyWordSetMgr>();
	ASSERT_TRUE(keywords->AddKeyWordSet(L"case sensitive", true));
	ASSERT_TRUE(keywords->AddKeyWordSet(L"case insensitive", false));
	for (int set = 0; set < 2; ++set) {
		ASSERT_EQ(0, keywords->AddKeyWord(set, L"beta"));
		ASSERT_EQ(0, keywords->AddKeyWord(set, L"Zoo"));
		ASSERT_EQ(0, keywords->AddKeyWord(set, L"alphabet"));
	}
	keywords->SortKeyWord(0);
	EXPECT_STREQ(L"Zoo", keywords->GetKeyWord(0, 0));
	EXPECT_STREQ(L"alphabet", keywords->GetKeyWord(0, 1));
	EXPECT_STREQ(L"beta", keywords->GetKeyWord(1, 0));
	keywords->SortKeyWord(1);
	EXPECT_STREQ(L"beta", keywords->GetKeyWord(0, 2));
	EXPECT_STREQ(L"alphabet", keywords->GetKeyWord(1, 0));
	EXPECT_STREQ(L"beta", keywords->GetKeyWord(1, 1));
	EXPECT_STREQ(L"Zoo", keywords->GetKeyWord(1, 2));
}

TEST(SharedDataSettings, RejectedUpdatesKeepThePublishedCommandAndToolbar)
{
	auto data = std::make_unique<DLLSHAREDATA>();
	const auto& published = *data;
	static_assert(std::is_same_v<decltype(data->CommonSettings()), const CommonSetting&>);
	static_assert(std::is_same_v<decltype(data->Endpoints()), const SShare_Handles&>);
	WCHAR command[_MAX_PATH]{L"-R"};
	ASSERT_TRUE(data->SetTagOptions(7, command));
	std::fill(std::begin(command), std::end(command), L'x');
	EXPECT_FALSE(data->SetTagOptions(8, command));
	EXPECT_EQ(7, published.TagOptions());
	EXPECT_STREQ(L"-R", published.TagCommandLine());

	data->IncludeToolbar(12);
	data->IncludeToolbar(9);
	EXPECT_EQ(12, published.ToolbarSize());
	ASSERT_TRUE(data->AssignPluginIcon(0, 11));
	EXPECT_FALSE(data->AssignPluginIcon(-1, 1));
	EXPECT_FALSE(data->AssignPluginIcon(static_cast<int>(std::size(published.PluginIcons())), 1));
	EXPECT_FALSE(data->AssignPluginIcon(0, static_cast<size_t>((std::numeric_limits<short>::max)()) + 1));
	EXPECT_EQ(11, published.PluginIcons()[0]);
}

TEST(SharedDataSettings, BackupAndAutoSaveOptionsDoNotChangeDuringAConfirmation)
{
	auto data = std::make_unique<DLLSHAREDATA>();
	auto& backup = data->EditCommonSettings().m_sBackup;
	backup.m_bBackUp = true;
	backup.SetBackupCount(3);
	backup.EnableAutoBackup(true);
	backup.SetAutoBackupInterval(5);

	const auto reader = legacy::shareddata::OpenSharedDataCapabilities(*data).Settings();
	const auto settings = reader.BackupSettings();
	backup.m_bBackUp = false;
	backup.SetBackupCount(2);
	backup.EnableAutoBackup(false);
	backup.SetAutoBackupInterval(10);

	EXPECT_TRUE(settings.m_bBackUp);
	EXPECT_EQ(3, settings.GetBackupCount());
	EXPECT_TRUE(settings.IsAutoBackupEnabled());
	EXPECT_EQ(5, settings.GetAutoBackupInterval());
	EXPECT_FALSE(reader.BackupSettings().m_bBackUp);
	EXPECT_EQ(10, reader.BackupSettings().GetAutoBackupInterval());
}

TEST(SharedDataSettings, FileWatchAndWarningThresholdsRemainStableForOneDecision)
{
	auto data = std::make_unique<DLLSHAREDATA>();
	const auto readers = legacy::shareddata::OpenSharedDataCapabilities(*data);
	auto& file = data->EditCommonSettings().m_sFile;
	file.m_bCheckFileTimeStamp = true;
	file.m_nFileShareMode = SHAREMODE_NOT_EXCLUSIVE;
	file.m_nAutoloadDelay = 7;
	file.SetAlertIfFileNotExist(true);
	file.m_bAlertIfLargeFile = true;
	file.m_nAlertFileSize = 17;
	const auto settings = readers.Settings();
	const auto watch = settings.FileWatch();
	const auto threshold = settings.LargeFileWarningMiB();

	file.m_nFileShareMode = SHAREMODE_DENY_WRITE;
	file.m_nAutoloadDelay = 3;
	file.m_bAlertIfLargeFile = false;
	file.m_nAlertFileSize = 200;
	EXPECT_TRUE(watch.Enabled());
	EXPECT_EQ(7, watch.DelayTicks());
	EXPECT_TRUE(settings.WarnIfMissing());
	EXPECT_EQ(17, threshold);
	EXPECT_FALSE(settings.FileWatch().Enabled());
	EXPECT_EQ(3, settings.FileWatch().DelayTicks());
	EXPECT_FALSE(settings.LargeFileWarningMiB());
	file.m_nFileShareMode = SHAREMODE_NOT_EXCLUSIVE;
	file.m_bCheckFileTimeStamp = false;
	EXPECT_FALSE(settings.FileWatch().Enabled());

	auto& tab = data->EditCommonSettings().m_sTabBar;
	tab.m_bNewWindow = TRUE;
	tab.m_bDispTabWnd = TRUE;
	tab.m_bDispTabWndMultiWin = FALSE;
	data->EditCommonSettings().m_sGeneral.m_bExitConfirm = TRUE;
	data->EditCommonSettings().m_sSearch.m_bGrepExitConfirm = FALSE;
	data->EditCommonSettings().m_sMacro.m_nMacroOnTypeChanged = 11;
	EXPECT_TRUE(settings.OpenInNewWindow());
	EXPECT_TRUE(settings.GroupsTabsInOneWindow());
	EXPECT_TRUE(settings.ConfirmExit());
	data->EditCommonSettings().m_sGeneral.m_bCloseAllConfirm = FALSE;
	EXPECT_FALSE(settings.ConfirmCloseAll());
	data->EditCommonSettings().m_sGeneral.m_bCloseAllConfirm = TRUE;
	EXPECT_TRUE(settings.ConfirmCloseAll());
	EXPECT_FALSE(readers.SearchSettings().ConfirmGrepExit());
	EXPECT_EQ(11, readers.Macro().OnTypeChanged());
	auto& page = data->PrintSettings()[0];
	ASSERT_TRUE(page.Rename(L"header"));
	auto& macroBuffer = data->EditCommonSettings().m_sMacro.m_szKeyMacroFileName;
	::wcscpy_s(macroBuffer, std::size(macroBuffer), L"key.mac");
	const auto pageName = settings.PrintSettingName(0);
	const auto macroPath = readers.Macro().KeyMacroFileName();
	EXPECT_FALSE(page.Rename(std::wstring(std::size(page.Name()), L'X')));
	EXPECT_FALSE(page.Rename(std::wstring_view(L"X\0y", 3)));
	EXPECT_EQ(L"header", settings.PrintSettingName(0));
	ASSERT_TRUE(page.Rename(L"Xeader"));
	macroBuffer[0] = L'X';
	EXPECT_EQ(L"header", pageName);
	EXPECT_EQ(L"key.mac", macroPath);
	EXPECT_TRUE(settings.PrintSettingName(-1).empty());
	EXPECT_TRUE(settings.PrintSettingName(MAX_PRINTSETTINGARR).empty());
	tab.m_bDispTabWndMultiWin = TRUE;
	EXPECT_FALSE(settings.GroupsTabsInOneWindow());
	tab.m_bDispTabWnd = FALSE;
	tab.m_bDispTabWndMultiWin = FALSE;
	EXPECT_FALSE(settings.GroupsTabsInOneWindow());
}

static LRESULT CALLBACK ReplyToWindowRead(cxx::WindowMessage::Handle window, UINT message,
	cxx::WindowMessage::Word line, cxx::WindowMessage::Long offset, UINT_PTR, DWORD_PTR context)
{
	auto& work = *std::bit_cast<SShare_WorkBuffer*>(context);
	if (message == MYWM_GETFILEINFO) {
		work.FileInfo().SetModified(true);
		return 0;
	}
	if (message != MYWM_GETLINEDATA) return ::DefSubclassProc(window, message, line, offset);
	auto data = work.GetBuffer<wchar_t>();
	if (offset == 0) {
		std::ranges::fill(data, L'x');
		data.back() = L'\r';
		return static_cast<LRESULT>(data.size() + 1);
	}
	if (line == 1 || offset != cxx::WindowMessage::ToLong(data.size())) return -1;
	if (line == 2) return 2; // The source grew after the first chunk.
	data.front() = L'\n';
	return 1;
}

TEST_F(CShareDataTest, PopupActivationDoesNotOwnAnInProgressTabSwitch)
{
	WindowHolder popup{ ::CreateWindowExW(WS_EX_NOACTIVATE, WC_STATIC, L"", WS_POPUP, 0, 0, 1, 1,
		nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_TRUE(popup);
	auto& flags = pcShareData->GetDllShareDataPtr()->MacroState();
	const bool changing = flags.IsEditWindowChanging();
	flags.SetEditWindowChanging(true);
	ActivateFrameWindow(popup.get());
	EXPECT_TRUE(flags.IsEditWindowChanging());
	flags.SetEditWindowChanging(changing);
}

TEST_F(CShareDataTest, ResetImportDirectoryReplacesOnlyTheImportHistory)
{
	auto& history = pcShareData->GetDllShareDataPtr()->History();
	const auto initial = history.ImportFolder();
	const auto commands = history.Commands().size();
	WCHAR expected[_MAX_PATH]{};
	GetInidir(expected);
	std::wstring folder(expected);
	if (!folder.ends_with(L'\\') && folder.size() + 1 < std::size(expected)) folder += L'\\';

	ASSERT_TRUE(history.SetImportFolder(L"temporary"));
	EXPECT_FALSE(history.SetImportFolder(std::wstring(_MAX_PATH, L'x')));
	EXPECT_STREQ(L"temporary", history.ImportFolder().c_str());
	legacy::shareddata::win32::ResetImportDirectory();
	EXPECT_THAT(history.ImportFolder(), StrEq(folder));
	EXPECT_EQ(commands, history.Commands().size());
	EXPECT_TRUE(history.SetImportFolder(initial.c_str()));
}

TEST_F(CShareDataTest, WindowReadCopiesEditInfoAndCombinesSplitCrLfWithoutPublishingPartialLines)
{
	auto& work = pcShareData->GetDllShareDataPtr()->Exchange();
	WindowHolder window{ ::CreateWindowExW(0, WC_STATIC, L"", 0, 0, 0, 1, 1,
		nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_TRUE(window);
	ASSERT_TRUE(::SetWindowSubclass(window.get(), ReplyToWindowRead, 1, std::bit_cast<DWORD_PTR>(&work)));
	const auto before = work.FileInfo().IsModified();
	auto info = legacy::shareddata::win32::ReadWindowEditInfo(window.get());
	EXPECT_TRUE(info.IsModified());
	info.SetModified(false);
	EXPECT_TRUE(work.FileInfo().IsModified());
	work.FileInfo().SetModified(before);
	CNativeW line;
	CEol eol;
	ASSERT_TRUE(legacy::shareddata::win32::ReadWindowLine(window.get(), 0, line, eol));
	const int size = static_cast<int>(work.GetWorkBufferCount<wchar_t>());
	ASSERT_EQ(size + 1, line.GetStringLength());
	EXPECT_EQ(L'x', line[0]);
	EXPECT_EQ(L'\r', line[size - 1]);
	EXPECT_EQ(L'\n', line[size]);
	EXPECT_EQ(EEolType::cr_and_lf, eol.GetType());
	EXPECT_FALSE(legacy::shareddata::win32::ReadWindowLine(window.get(), 1, line, eol));
	EXPECT_EQ(0, line.GetStringLength());
	EXPECT_EQ(EEolType::none, eol.GetType());
	EXPECT_FALSE(legacy::shareddata::win32::ReadWindowLine(window.get(), 2, line, eol));
	EXPECT_EQ(0, line.GetStringLength());
	EXPECT_EQ(EEolType::none, eol.GetType());
}

static LRESULT CALLBACK ReorderDuringFileQuery(cxx::WindowMessage::Handle window, UINT message,
	cxx::WindowMessage::Word word, cxx::WindowMessage::Long param, UINT_PTR, DWORD_PTR context)
{
	if (message != MYWM_GETFILEINFO) return ::DefSubclassProc(window, message, word, param);
	auto& data = *std::bit_cast<DLLSHAREDATA*>(context);
	const auto first = EditNodeFixture::Slot(data.WindowNodes(), 0);
	EditNodeFixture::Set(data.WindowNodes(), 0, EditNodeFixture::Slot(data.WindowNodes(), 1));
	EditNodeFixture::Set(data.WindowNodes(), 1, first);
	EXPECT_TRUE(data.Exchange().FileInfo().TrySetPath(L"C:\\sample.txt"));
	return 0;
}

TEST_F(CShareDataTest, FileOwnerComesFromTheReplyEvenIfTheNodeOrderChanges)
{
	WNDCLASSW wc{};
	wc.lpfnWndProc = ::DefWindowProcW;
	wc.hInstance = ::GetModuleHandleW(nullptr);
	wc.lpszClassName = GSTR_EDITWINDOWNAME;
	ASSERT_NE(0, ::RegisterClassW(&wc));
	struct UnregisterEditorClass final {
		~UnregisterEditorClass() { ::UnregisterClassW(GSTR_EDITWINDOWNAME, ::GetModuleHandleW(nullptr)); }
	} registration;
	const auto createEditor = [&] {
		return WindowHolder{ ::CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0,
			HWND_MESSAGE, nullptr, wc.hInstance, nullptr) };
	};
	const auto first = createEditor();
	const auto second = createEditor();
	const auto third = createEditor();
	ASSERT_TRUE(first && second && third);
	auto& data = *pcShareData->GetDllShareDataPtr();
	ASSERT_TRUE(::SetWindowSubclass(first.get(), ReorderDuringFileQuery, 1, std::bit_cast<DWORD_PTR>(&data)));

	auto& nodes = data.WindowNodes();
	const auto savedNodes = std::make_unique<SShare_Nodes>(nodes);
	const auto savedReply = data.Exchange().FileInfo();
	EditNodeFixture::SetCount(nodes, 3);
	const auto setNode = [&](int i, cxx::WindowMessage::Handle window, int group) {
		auto node = EditNodeFixture::Node(window, group);
		node.MarkClosing();
		EditNodeFixture::Set(nodes, i, node);
	};
	setNode(0, first.get(), 3);
	setNode(1, second.get(), 1);
	setNode(2, third.get(), 3);
	cxx::WindowMessage::Handle owner = first.get();
	EXPECT_FALSE(pcShareData->IsPathOpened(L"C:\\sample.txt", &owner));
	EXPECT_EQ(nullptr, owner);
	EditNodeFixture::Set(nodes, 1, EditNodeFixture::Node(second.get(), 1));
	EXPECT_THAT(CAppNodeManager::OpenFileCandidates(nodes), ::testing::ElementsAre(first.get(), second.get(), third.get()));
	EXPECT_TRUE(pcShareData->IsPathOpened(L"C:\\sample.txt", &owner));
	EXPECT_EQ(first.get(), owner);
	EXPECT_EQ(second.get(), nodes.At(0)->GetHwnd());
	EditNodeFixture::SetCount(nodes, MAX_EDITWINDOWS + 1);
	EXPECT_EQ(nullptr, nodes.At(MAX_EDITWINDOWS));
	EXPECT_TRUE(CAppNodeManager::OpenFileCandidates(nodes).empty());
	nodes = *savedNodes;
	data.Exchange().FileInfo() = savedReply;
}

static LRESULT CALLBACK RejectMenuInsert(cxx::WindowMessage::Handle tree, UINT message,
	cxx::WindowMessage::Word word, cxx::WindowMessage::Long param, UINT_PTR, DWORD_PTR context)
{
	if (message == TVM_INSERTITEMW) {
		*std::bit_cast<bool*>(context) = true;
		return 0;
	}
	return ::DefSubclassProc(tree, message, word, param);
}

TEST_F(CShareDataTest, MenuDeleteTargetsOnlyThePageThatReceivedTheKey)
{
	struct Draft final : CPropCommon {
		CPropMainMenu menuPage{ *this };
		WindowHolder Open()
		{
			Create(nullptr, nullptr, nullptr);
			auto& menu = m_Common.m_sMainMenu;
			menu.m_nMainMenuNum = 2;
			menu.m_bMainMenuKeyParentheses = true;
			menu.m_cMainMenuTbl[0] = CMainMenu::Create(T_LEAF, F_OPTION, 0, L'O');
			menu.m_cMainMenuTbl[1] = CMainMenu::Create(T_LEAF, F_FILEOPEN, 0, L'F');
			const auto page = menuPage.Describe(STR_PROPCOMMON_MAINMENU, IDD_PROP_MAINMENU);
			return WindowHolder{ ::CreateDialogParamW(page.hInstance, page.pszTemplate, nullptr, page.pfnDlgProc,
				cxx::WindowMessage::ToLong(&page)) };
		}
	};

	INITCOMMONCONTROLSEX controls{ sizeof(controls), ICC_TREEVIEW_CLASSES };
	ASSERT_TRUE(::InitCommonControlsEx(&controls));
	bool rejected = false;
	const auto firstDraft = std::make_unique<Draft>();
	const auto secondDraft = std::make_unique<Draft>();
	const auto firstPage = firstDraft->Open();
	const auto secondPage = secondDraft->Open();
	ASSERT_TRUE(firstPage && secondPage);
	const auto firstTree = ::GetDlgItem(firstPage.get(), IDC_TREE_RES);
	const auto secondTree = ::GetDlgItem(secondPage.get(), IDC_TREE_RES);
	ASSERT_EQ(2u, TreeView_GetCount(firstTree));
	ASSERT_EQ(2u, TreeView_GetCount(secondTree));
	const auto source = TreeView_GetRoot(firstTree);
	TreeView_SelectItem(firstTree, source);
	TreeView_SelectItem(secondTree, TreeView_GetRoot(secondTree));

	ASSERT_TRUE(::SetWindowSubclass(firstTree, RejectMenuInsert, 1, std::bit_cast<DWORD_PTR>(&rejected)));
	const auto down = ::GetDlgItem(firstPage.get(), IDC_BUTTON_DOWN);
	::SendMessageW(firstPage.get(), WM_COMMAND, IDC_BUTTON_DOWN, cxx::WindowMessage::ToLong(down));
	EXPECT_TRUE(rejected);
	EXPECT_EQ(2u, TreeView_GetCount(firstTree));
	EXPECT_EQ(source, TreeView_GetSelection(firstTree));
	ASSERT_TRUE(::RemoveWindowSubclass(firstTree, RejectMenuInsert, 1));
	::SendMessageW(firstPage.get(), WM_COMMAND, IDC_BUTTON_DOWN, cxx::WindowMessage::ToLong(down));
	EXPECT_EQ(2u, TreeView_GetCount(firstTree));
	EXPECT_NE(TreeView_GetRoot(firstTree), TreeView_GetSelection(firstTree));

	::SendMessageW(firstTree, WM_KEYDOWN, VK_DELETE, 0);
	EXPECT_EQ(1u, TreeView_GetCount(firstTree));
	EXPECT_EQ(2u, TreeView_GetCount(secondTree));
}

TEST_F(CShareDataTest, TypePageKeepsTheDisplayedMethodIdUntilTheDialogIsReopened)
{
	class Registration final {
	public:
		explicit Registration(int id, const WCHAR* name) : m_id(id)
		{
			CPropTypesSupport::AddHokanMethod(id, name);
		}
		~Registration() { CPropTypesSupport::RemoveHokanMethod(m_id, nullptr); }
		Registration(const Registration&) = delete;
		Registration& operator=(const Registration&) = delete;
	private:
		const int m_id;
	};

	constexpr int selected = 12341;
	auto method = std::make_unique<Registration>(selected, L"first completion");
	const Registration other(selected + 1, L"second completion");
	const auto sheet = std::make_unique<CPropTypes>();
	const auto type = std::make_unique<STypeConfig>();
	type->SetCompletionMethod(selected);
	sheet->SetTypeData(*type);
	CPropTypesSupport support(*sheet);
	const auto descriptor = support.Describe(STR_PROPTYPE_SUPPORT, IDD_PROP_SUPPORT);
	const auto open = [&] {
		return WindowHolder{ ::CreateDialogParamW(descriptor.hInstance, descriptor.pszTemplate,
			nullptr, descriptor.pfnDlgProc, cxx::WindowMessage::ToLong(&descriptor)) };
	};

	{
		const auto page = open();
		ASSERT_TRUE(page);
		const auto combo = ::GetDlgItem(page.get(), IDC_COMBO_HOKAN_TYPE);
		ASSERT_TRUE(combo);
		ASSERT_EQ(selected, TypeMethodList::Selected(combo));
		EXPECT_EQ(FALSE, descriptor.pfnDlgProc(page.get(), WM_INITDIALOG, 0, 0));
		EXPECT_EQ(FALSE, descriptor.pfnDlgProc(page.get(), WM_NOTIFY, 0, 0));
		NMHDR notification{};
		notification.code = PSN_SETACTIVE;
		::SendMessageW(page.get(), WM_NOTIFY, 0, cxx::WindowMessage::ToLong(&notification));
		EXPECT_EQ(ID_PROPTYPE_PAGENUM_SUPPORT, sheet->GetPageNum());

		method.reset();
		notification.code = PSN_KILLACTIVE;
		::SendMessageW(page.get(), WM_NOTIFY, 0, cxx::WindowMessage::ToLong(&notification));
		sheet->GetTypeData(*type);
		EXPECT_EQ(selected, type->Completion().Method());
	}

	const auto reopened = open();
	ASSERT_TRUE(reopened);
	const auto combo = ::GetDlgItem(reopened.get(), IDC_COMBO_HOKAN_TYPE);
	EXPECT_EQ(0, TypeMethodList::Selected(combo));
	::SendMessageW(combo, CB_SETCURSEL, cxx::WindowMessage::ToWord(-1), 0);
	EXPECT_FALSE(TypeMethodList::Selected(combo).has_value());
}

TEST_F(CShareDataTest, CommonSettingsRetryReplacesTheTemporaryKeywordSnapshot)
{
	struct Draft final : CPropCommon {
		void DeleteSet(int set)
		{
			for (auto& assignment : m_keywordAssignments) assignment.Remove(set);
		}
		void ToggleGrouping()
		{
			auto& tabs = m_Common.m_sTabBar;
			tabs.m_bDispTabWnd = !AppliedTabsGrouped();
			tabs.m_bDispTabWndMultiWin = FALSE;
		}
	};

	auto& data = *pcShareData->GetDllShareDataPtr();
	const int savedCount = data.TypeCount();
	const auto savedTabs = data.CommonSettings().m_sTabBar;
	legacy::shareddata::OpenSharedDataCapabilities(data).SettingsWriter().SetTypeCount(0); // The standalone dialog has only its temporary type.
	const auto draft = std::make_unique<Draft>();
	const bool grouped = legacy::shareddata::OpenSharedDataCapabilities(data).Settings().GroupsTabsInOneWindow();
	ASSERT_EQ(grouped, draft->AppliedTabsGrouped());
	int sets[MAX_KEYWORDSET_PER_TYPE]{ 1, 2, 3 };
	EXPECT_TRUE(draft->InitData(sets, L"first", L"txt"));
	draft->DeleteSet(1);
	sets[0] = 4;
	EXPECT_TRUE(draft->InitData(sets, L"second", L"log"));
	draft->DeleteSet(2);
	draft->ToggleGrouping();
	EXPECT_EQ(grouped, draft->AppliedTabsGrouped());
	EXPECT_FALSE(draft->ApplyData()); // A temporary type needs its destination.
	EXPECT_TRUE(draft->ApplyData(sets));
	EXPECT_EQ(3, sets[0]);
	EXPECT_EQ(-1, sets[1]);
	EXPECT_EQ(2, sets[2]);
	EXPECT_NE(grouped, draft->AppliedTabsGrouped());
	EXPECT_FALSE(draft->ApplyData(sets));

	EXPECT_TRUE(draft->InitData());
	legacy::shareddata::OpenSharedDataCapabilities(data).SettingsWriter().SetTypeCount(MAX_TYPES + 1);
	EXPECT_FALSE(draft->InitData());
	EXPECT_FALSE(draft->ApplyData());
	data.EditCommonSettings().m_sTabBar = savedTabs;
	legacy::shareddata::OpenSharedDataCapabilities(data).SettingsWriter().SetTypeCount(savedCount);
}

TEST(TypeConfigMini, RevalidatesTheTypeAndItsExtensionsAfterConfirmation)
{
	auto type = std::make_unique<STypeConfig>();
	type->SetIdentity(0, 17);
	type->SetName(L"Example");
	type->SetExtensions(L"txt;log");
	type->SetEncoding(SEncodingConfig(false, CODE_UTF8, EEolType::line_feed, true));
	STypeConfigMini published{};
	published.UpdateFrom(*type);
	const auto selected = published;
	const WCHAR localized[MAX_TYPES_NAME] = L"例";
	published.SetLocalizedName(localized);
	EXPECT_STREQ(L"例", published.Name());
	EXPECT_STREQ(L"Example", selected.Name());
	EXPECT_TRUE(published.HasSameAssociation(selected));
	type->SetExtensions(L"txt");
	published.UpdateFrom(*type);
	EXPECT_FALSE(published.HasSameAssociation(selected));
	type->SetExtensions(selected.Extensions());
	type->SetIdentity(type->Index(), type->Id() + 1);
	published.UpdateFrom(*type);
	EXPECT_FALSE(published.HasSameAssociation(selected));
	published.Retire();
	EXPECT_EQ(0, published.Id());
	EXPECT_STREQ(L"", published.Name());
	EXPECT_STREQ(L"", published.Extensions());
	EXPECT_TRUE(published.Encoding().BomFor(CODE_UTF8));
}

TEST_F(CShareDataTest, CommonSettingsDoNotOverwriteATypeThatChangedId)
{
	auto& data = *pcShareData->GetDllShareDataPtr();
	const int savedCount = data.TypeCount();
	auto& basis = data.BaseType();
	const int savedId = basis.Id();
	const auto savedMini = data.TypeSummaries()[0];
	const auto savedKeywords = std::to_array(basis.Syntax().KeywordSets());
	legacy::shareddata::OpenSharedDataCapabilities(data).SettingsWriter().SetTypeCount(1);
	basis.SetIdentity(basis.Index(), 12);
	data.TypeSummaries()[0].UpdateFrom(data.BaseType());

	const auto draft = std::make_unique<CPropCommon>();
	EXPECT_TRUE(draft->InitData());
	basis.SetIdentity(basis.Index(), 13);
	auto changed = savedKeywords;
	changed[0] = 42;
	basis.SetKeywordSets(changed);
	EXPECT_FALSE(draft->ApplyData());
	EXPECT_EQ(13, basis.Id());
	EXPECT_EQ(42, basis.Syntax().KeywordSets()[0]);
	basis.SetIdentity(basis.Index(), -1);
	EXPECT_FALSE(draft->InitData());
	EXPECT_FALSE(draft->ApplyData());
	basis.SetIdentity(basis.Index(), savedId);
	data.TypeSummaries()[0] = savedMini;
	basis.SetKeywordSets(savedKeywords);
	legacy::shareddata::OpenSharedDataCapabilities(data).SettingsWriter().SetTypeCount(savedCount);
}

TEST(CShareDataProfile, ExportNameIsBoundedBeforeOpeningAnyDialog)
{
	auto draft = std::make_unique<CommonSetting>();
	CImpExpKeybind keyFile(*draft);
	keyFile.SetBaseName(L"abc/def:?*");
	EXPECT_EQ(L"abc／def___.key", keyFile.GetFileName());
	keyFile.SetBaseName(std::wstring(_MAX_PATH * 2, L'A'));
	EXPECT_LT(keyFile.GetFileName().size(), static_cast<size_t>(_MAX_PATH));
}

TEST(AutoMarkHistory, NavigationStopsAtBothEndsAndAddingReplacesTheCurrentBranch)
{
	CAutoMarkMgr history;
	ASSERT_FALSE(history.CheckCurrent());
	EXPECT_FALSE(history.PrevValid());
	EXPECT_FALSE(history.NextValid());
	const CMarkMgr::CMark first(CLogicPoint(2, 3));
	const CMarkMgr::CMark second(CLogicPoint(4, 9));
	EXPECT_EQ(first, CMarkMgr::CMark(CLogicPoint(0, 3)));
	EXPECT_NE(first, second);
	history.Add(first);
	history.Add(second);
	EXPECT_FALSE(history.CheckCurrent());
	ASSERT_TRUE(history.PrevValid());
	EXPECT_EQ(second, history.GetCurrent());
	EXPECT_FALSE(history.NextValid());
	EXPECT_EQ(second, history.GetCurrent());
	ASSERT_TRUE(history.PrevValid());
	EXPECT_FALSE(history.PrevValid());
	EXPECT_EQ(first, history.GetCurrent());
	ASSERT_TRUE(history.NextValid());
	ASSERT_TRUE(history.PrevValid());
	history.Add(history.GetCurrent());
	ASSERT_EQ(1, history.Count());
	ASSERT_TRUE(history.PrevValid());
	EXPECT_EQ(2, history.GetCurrent().GetPosition().x);
	EXPECT_EQ(3, history.GetCurrent().GetPosition().y);
	history.SetMax(0);
	EXPECT_EQ(0, history.GetMax());
	EXPECT_FALSE(history.CheckCurrent());
	EXPECT_FALSE(history.CheckPrev());
	EXPECT_FALSE(history.CheckNext());
}

TEST(TagJumpHistory, FullStackDropsOnlyTheOldestSourceAndKeepsSearchOptions)
{
	SShare_TagJump history{};
	history.Reset();
	history.SetMatchOptions(true, false);
	const auto source = ::GetDesktopWindow();
	for (int i = 0; i <= MAX_TAGJUMPNUM; ++i) {
		history.Push({source, CLogicPoint(CLogicInt(i), CLogicInt(i + 1))});
	}
	EXPECT_EQ(MAX_TAGJUMPNUM, history.Count());
	EXPECT_EQ(1, history.Top());
	for (int i = MAX_TAGJUMPNUM; i > 0; --i) {
		const auto jump = history.Pop();
		ASSERT_TRUE(jump);
		EXPECT_EQ(source, jump->Source());
		EXPECT_EQ(CLogicInt(i), jump->Position().GetX2());
		EXPECT_EQ(CLogicInt(i + 1), jump->Position().GetY2());
	}
	EXPECT_FALSE(history.Pop());
	EXPECT_TRUE(history.IgnoreCase());
	EXPECT_FALSE(history.PartialMatch());
	history.Reset();
	EXPECT_EQ(0, history.Top());
	EXPECT_FALSE(history.IgnoreCase());
}

TEST_F(CShareDataTest, TagJumpProfileBoundsOnlyTheKeywordHistory)
{
	struct Profile : CShareData_IO { using CShareData_IO::ShareData_IO_Other; };
	auto& data = *pcShareData->GetDllShareDataPtr();
	const auto before = std::make_unique<SShare_TagJump>(data.TagJumps());
	const auto commands = data.History().Commands().size();
	CDataProfile input;
	input.SetReadingMode();
	input.SetProfileData(L"Other", L"_TagJumpKeyword_Counts", MAX_TAGJUMP_KEYWORD + 1);
	input.SetProfileData(L"Other", L"m_bTagJumpICase", 1);
	input.SetProfileData(L"Other", L"m_bTagJumpAnyWhere", 1);
	Profile::ShareData_IO_Other(input, data);
	EXPECT_EQ(MAX_TAGJUMP_KEYWORD, data.TagJumps().KeywordCount());
	EXPECT_TRUE(data.TagJumps().IgnoreCase());
	EXPECT_TRUE(data.TagJumps().PartialMatch());
	CDataProfile invalid;
	invalid.SetReadingMode();
	invalid.SetProfileData(L"Other", L"_TagJumpKeyword_Counts", -1);
	Profile::ShareData_IO_Other(invalid, data);
	EXPECT_EQ(0, data.TagJumps().KeywordCount());
	EXPECT_EQ(commands, data.History().Commands().size());
	data.TagJumps() = *before;
}

TEST_F(CShareDataTest, RepeatedKeywordAdvancesOnlyItsOwnSequence)
{
	auto& data = *pcShareData->GetDllShareDataPtr();
	auto& history = data.SearchHistory();
	auto& search = data.EditCommonSettings().m_sSearch;
	const auto initial = std::make_unique<SShare_SearchKeywords>(history);
	const auto searchSequence = search.m_nSearchKeySequence;
	const auto replaceSequence = search.m_nReplaceKeySequence;
	history.m_aSearchKeys.clear();
	history.m_aReplaceKeys.clear();

	CSearchKeywordManager keywords;
	keywords.AddToSearchKeyArr(L"same");
	keywords.AddToSearchKeyArr(L"same");
	EXPECT_EQ(searchSequence + 2, search.m_nSearchKeySequence);
	EXPECT_EQ(replaceSequence, search.m_nReplaceKeySequence);
	EXPECT_EQ(1, history.m_aSearchKeys.size());
	if (history.m_aSearchKeys.size() == 1) EXPECT_STREQ(L"same", history.m_aSearchKeys[0].c_str());
	keywords.AddToReplaceKeyArr(L"second");
	EXPECT_EQ(searchSequence + 2, search.m_nSearchKeySequence);
	EXPECT_EQ(replaceSequence + 1, search.m_nReplaceKeySequence);
	EXPECT_EQ(1, history.m_aReplaceKeys.size());
	if (history.m_aReplaceKeys.size() == 1) EXPECT_STREQ(L"second", history.m_aReplaceKeys[0].c_str());

	history = *initial;
	search.m_nSearchKeySequence = searchSequence;
	search.m_nReplaceKeySequence = replaceSequence;
}

TEST(CShareDataProfile, AcceleratorResolvesOnlyInsideItsOwnKeyTable)
{
	CommonSetting_KeyBind keys{};
	keys.m_nKeyNameArrNum = 2;
	keys.m_VKeyToKeyNameArr[VK_F4] = 1;
	keys.m_pKeyNameArr[1].SetKeyCode(VK_F4);
	keys.m_pKeyNameArr[1].Assign(_CTRL, F_FILEOPEN);
	const auto accelerator = MAKEWORD(VK_F4, _CTRL);
	EXPECT_EQ(F_FILEOPEN, CKeyBind::GetFuncCode(accelerator, keys));
	EXPECT_EQ(F_DEFAULT, CKeyBind::GetFuncCode(MAKEWORD(VK_F4, 8), keys));
	EXPECT_EQ(F_DEFAULT, CKeyBind::GetFuncCodeAt(keys.m_pKeyNameArr[1], -1));

	keys.m_VKeyToKeyNameArr[VK_F4] = 0;
	keys.m_pKeyNameArr[0].Assign(_CTRL, F_FILESAVE);
	EXPECT_EQ(F_DEFAULT, CKeyBind::GetFuncCode(accelerator, keys));
	EXPECT_EQ(F_FILESAVE, CKeyBind::GetFuncCode(MAKEWORD(0, _CTRL), keys));
	keys.m_VKeyToKeyNameArr[VK_F4] = 255;
	EXPECT_EQ(F_DEFAULT, CKeyBind::GetFuncCode(accelerator, keys));
	keys.m_nKeyNameArrNum = 101; // The last slot is reserved.
	EXPECT_EQ(F_DEFAULT, CKeyBind::GetFuncCode(MAKEWORD(0, _CTRL), keys));
}

TEST_F(CShareDataTest, F4DefaultsAndAccessKeysFollowAppliedSettings)
{
	auto& settings = pcShareData->GetDllShareDataPtr()->EditCommonSettings();
	auto& tabs = settings.m_sTabBar;
	const auto previous = tabs;
	const bool parentheses = settings.m_sMainMenu.m_bMainMenuKeyParentheses;
	tabs.m_bDispTabWnd = TRUE;
	tabs.m_bDispTabWndMultiWin = FALSE;
	tabs.m_bTab_CloseOneWin = FALSE;
	EXPECT_EQ(F_WINCLOSE, CKeyBind::GetDefFuncCode(VK_F4, _CTRL));
	EXPECT_EQ(F_GROUPCLOSE, CKeyBind::GetDefFuncCode(VK_F4, _ALT));
	tabs.m_bTab_CloseOneWin = TRUE;
	EXPECT_EQ(F_WINCLOSE, CKeyBind::GetDefFuncCode(VK_F4, _ALT));
	tabs.m_bDispTabWndMultiWin = TRUE;
	EXPECT_EQ(F_FILECLOSE, CKeyBind::GetDefFuncCode(VK_F4, _CTRL));

	settings.m_sMainMenu.m_bMainMenuKeyParentheses = true;
	const auto first = CKeyBind::MakeMenuLabel(L"A", L"B");
	EXPECT_EQ(L"Open(&O)...", CKeyBind::MakeMenuLabel(L"Open...", L"O"));
	EXPECT_EQ(L"Open(&O)", CKeyBind::MakeMenuLabel(L"Open(O)", L"O"));
	EXPECT_EQ(L"A(&B)", first);
	settings.m_sMainMenu.m_bMainMenuKeyParentheses = false;
	EXPECT_EQ(L"&open", CKeyBind::MakeMenuLabel(L"open", L"O"));
	EXPECT_EQ(L"Open", CKeyBind::MakeMenuLabel(L"Open", nullptr));
	settings.m_sMainMenu.m_bMainMenuKeyParentheses = parentheses;
	tabs = previous;
}

TEST(CShareDataProfile, MruPreservesUnspecifiedCoordinatesAndReadsLegacyBookmarks)
{
	struct Profile : CShareData_IO { using CShareData_IO::ShareData_IO_Mru; };
	auto history = std::make_unique<SShare_History>();
	CDataProfile seed;
	seed.SetReadingMode();
	seed.SetProfileData(L"MRU", L"_MRU_Counts", 1);
	seed.SetProfileData(L"MRU", L"MRU[00].nType", 42);
	seed.SetProfileData(L"MRU", L"MRU[00].nViewLeftCol", 31);
	seed.SetProfileData(L"MRU", L"MRU[00].nViewTopLine", 32);
	seed.SetProfileData(L"MRU", L"MRU[00].nX", 12);
	seed.SetProfileData(L"MRU", L"MRU[00].nY", 13);
	Profile::ShareData_IO_Mru(seed, *history);
	CDataProfile input;
	input.SetReadingMode();
	input.SetProfileData(L"MRU", L"_MRU_Counts", 1);
	input.SetProfileData(L"MRU", L"MRU[00].szPath", L"sample.txt");
	input.SetProfileData(L"MRU", L"MRU[00].szMark", L"1,3,7");
	input.SetProfileData(L"MRU", L"MRU[00].nViewLeftCol", 20);
	input.SetProfileData(L"MRU", L"MRU[00].nY", 27);
	Profile::ShareData_IO_Mru(input, *history);
	const auto check = [](const CDataProfile& saved) {
		const auto read = [&saved](const WCHAR* key) {
			std::wstring value;
			EXPECT_TRUE(saved.GetProfileData(L"MRU", key, value));
			return value;
		};
		EXPECT_EQ(L"sample.txt", read(L"MRU[00].szPath"));
		EXPECT_EQ(L"1,3,7", read(L"MRU[00].szMark2"));
		EXPECT_EQ(L"-1", read(L"MRU[00].nType"));
		EXPECT_EQ(L"20", read(L"MRU[00].nViewLeftCol"));
		EXPECT_EQ(L"32", read(L"MRU[00].nViewTopLine"));
		EXPECT_EQ(L"12", read(L"MRU[00].nX"));
		EXPECT_EQ(L"27", read(L"MRU[00].nY"));
	};
	CDataProfile output;
	output.SetWritingMode();
	Profile::ShareData_IO_Mru(output, *history);
	check(output);
	auto restored = std::make_unique<SShare_History>();
	output.SetReadingMode();
	Profile::ShareData_IO_Mru(output, *restored);
	CDataProfile roundTrip;
	roundTrip.SetWritingMode();
	Profile::ShareData_IO_Mru(roundTrip, *restored);
	check(roundTrip);
}

TEST(CShareDataProfile, DefaultKeyAndMacroRowsAreDisabledBeforeAnyAssignment)
{
	const KEYDATA key;
	EXPECT_EQ(0, key.KeyCode());
	EXPECT_STREQ(L"", key.Name());
	for (size_t state = 0; state < 8; ++state) EXPECT_EQ(F_0, key.Function(state));

	const MacroRec macro;
	EXPECT_FALSE(macro.IsEnabled());
	EXPECT_FALSE(macro.ReloadWhenExecute());
	EXPECT_STREQ(L"", macro.Name());
	EXPECT_STREQ(L"", macro.File());
	EXPECT_STREQ(L"", macro.GetTitle());
}

TEST(CShareDataProfile, MacroTablePreservesOmittedFieldsAndFallsBackToTheFileName)
{
	struct Profile : CShareData_IO { using CShareData_IO::ShareData_IO_Macro; };
	auto data = std::make_unique<CommonSetting_Macro>();
	auto& record = data->m_MacroTable[2];
	record = MacroRec::From(L"First", L"sample.mac", true);
	CDataProfile input;
	input.SetReadingMode();
	input.SetProfileData(L"Macro", L"Name[002]", L"Edited");
	Profile::ShareData_IO_Macro(input, *data);
	EXPECT_STREQ(L"Edited", record.Name());
	record = MacroRec::From(L"", record.File(), record.ReloadWhenExecute());
	EXPECT_STREQ(L"sample.mac", record.GetTitle());
	EXPECT_TRUE(record.ReloadWhenExecute());
	CDataProfile saved;
	saved.SetWritingMode();
	Profile::ShareData_IO_Macro(saved, *data);
	record = {};
	saved.SetReadingMode();
	Profile::ShareData_IO_Macro(saved, *data);
	EXPECT_STREQ(L"", record.Name());
	EXPECT_STREQ(L"sample.mac", record.File());
	EXPECT_TRUE(record.IsEnabled());
	EXPECT_TRUE(record.ReloadWhenExecute());
}

TEST_F(CShareDataTest, FunctionNamesFollowOnlyTheBoundSettings)
{
	auto& common = pcShareData->GetDllShareDataPtr()->EditCommonSettings();
	auto& record = common.m_sMacro.m_MacroTable[0];
	const auto original = record;
	CFuncLookup lookup;
	WCHAR name[MACRONAME_MAX]{};
	record = MacroRec::From(L"Assigned", L"test.mac", false);
	EXPECT_EQ(F_DISABLE, lookup.Pos2FuncCode(nsFuncCode::nFuncKindNum, 0, false));
	lookup.Bind(common);
	EXPECT_TRUE(lookup.Funccode2Name(F_USERMACRO_0, name, std::size(name)));
	EXPECT_STREQ(L"Assigned", name);
	record = MacroRec::From(L"", L"new.mac", true);
	EXPECT_TRUE(lookup.Funccode2Name(F_USERMACRO_0, name, std::size(name)));
	EXPECT_STREQ(L"new.mac", name);
	EXPECT_FALSE(pcShareData->BeReloadWhenExecuteMacro(-1));
	EXPECT_FALSE(pcShareData->BeReloadWhenExecuteMacro(MAX_CUSTMACRO));
	record = original;
}

TEST_F(CShareDataTest, LegacyTypeProfileRoundTripsThroughTheSharedRecord)
{
	constexpr auto section = L"Types(04)";
	CDataProfile input;
	input.SetReadingMode();
	// Keep the historical packed order and the persisted spelling of Repeart.
	input.SetProfileData(section, L"nInts", L"4,127,2,6,1,4,0,1,0,1,2,0");
	input.SetProfileData(section, L"id", 8231);
	input.SetProfileData(section, L"szTypeName", L"保存済みの設定");
	input.SetProfileData(section, L"szTypeExts", L"md,markdown");
	input.SetProfileData(section, L"bgImgRepeartX", true);
	input.SetProfileData(section, L"bgImgRepeartY", false);
	input.SetProfileData(section, L"bgImgPosOffsetY", -7);
	input.SetProfileData(section, L"bPriorCesu8", true);
	input.SetProfileData(section, L"eDefaultCodetype", CODE_UTF8);
	input.SetProfileData(section, L"eDefaultEoltype", EEolType::line_feed);
	input.SetProfileData(section, L"bDefaultBom", true);
	input.SetProfileData(section, L"nOutlineSortCol", 1);
	input.SetProfileData(section, L"bOutlineSortDesc", true);
	input.SetProfileData(section, L"C[CMT]", L"0,1,0a1b2c,d3e4f5,1");
	input.SetProfileData(section, L"KDct[00]", L"1,単語,dict\\a,b.dic");
	input.SetProfileData(section, L"KDct[01]", L"0,予備,dict\\disabled.dic");
	auto original = std::make_unique<STypeConfig>();
	CType_Markdown().InitTypeConfig(17, *original);
	CShareData_IO::ShareData_IO_Type_One(input, *original, section);
	auto transferred = std::make_unique<STypeConfig>(*original);
	auto assigned = std::make_unique<STypeConfig>();
	*assigned = *transferred;
	CDataProfile saved;
	saved.SetWritingMode();
	CShareData_IO::ShareData_IO_Type_One(saved, *assigned, section);
	for (const auto key : { L"nInts", L"id", L"szTypeName", L"szTypeExts",
			L"bgImgRepeartX", L"bgImgRepeartY", L"bgImgPosOffsetY", L"bPriorCesu8", L"eDefaultCodetype",
			L"eDefaultEoltype", L"bDefaultBom", L"nOutlineSortCol", L"bOutlineSortDesc", L"C[CMT]", L"KDct[00]", L"KDct[01]" }) {
		std::wstring before, after;
		ASSERT_TRUE(input.GetProfileData(section, key, before)) << key;
		ASSERT_TRUE(saved.GetProfileData(section, key, after)) << key;
		EXPECT_EQ(before, after) << key;
	}
	// Read the same saved section into a different language's defaults.
	saved.SetReadingMode();
	CType_Cpp().InitTypeConfig(2, *assigned);
	CShareData_IO::ShareData_IO_Type_One(saved, *assigned, section);
	STypeConfigMini published{};
	published.UpdateFrom(*assigned);
	EXPECT_EQ(8231, published.Id());
	EXPECT_STREQ(L"保存済みの設定", published.Name());
	EXPECT_STREQ(L"md,markdown", published.Extensions());
	EXPECT_TRUE(published.Encoding().PrefersCesu8());
	EXPECT_EQ(CODE_UTF8, published.Encoding().DefaultCode());
	EXPECT_EQ(EEolType::line_feed, published.Encoding().DefaultEol());
	EXPECT_TRUE(published.Encoding().DefaultBom());
	const auto& comment = assigned->Syntax().Colors()[COLORIDX_COMMENT];
	EXPECT_FALSE(comment.Visible());
	EXPECT_EQ((SFontAttr{true, true}), comment.Font());
	EXPECT_EQ((SColorAttr{0x0a1b2c, 0xd3e4f5}), comment.Colors());
	const auto& dictionaries = assigned->Help().Dictionaries();
	EXPECT_TRUE(dictionaries[0].Enabled());
	EXPECT_STREQ(L"単語", dictionaries[0].Description());
	EXPECT_STREQ(L"dict\\a,b.dic", dictionaries[0].Path().c_str());
	EXPECT_FALSE(dictionaries[1].Enabled());
	EXPECT_STREQ(L"予備", dictionaries[1].Description());
	EXPECT_STREQ(L"dict\\disabled.dic", dictionaries[1].Path().c_str());
}

TEST(CShareDataProfile, PluginKeyNamesRoundTripThroughTheSelectedPluginTable)
{
	auto plugins = std::make_unique<CommonSetting_Plugin>();
	wcscpy_s(plugins->m_PluginTable[2].m_szId, L"local");
	CommonSetting_KeyBind keys{};
	keys.m_nKeyNameArrNum = 1;
	keys.m_VKeyToKeyNameArr[VK_F4] = 0;
	keys.m_pKeyNameArr[0].SetKeyCode(VK_F4);
	keys.m_pKeyNameArr[0].SetName(L"F4");
	keys.m_pKeyNameArr[0].Assign(0, CPlug::GetPluginFunctionCode(2, 3));
	CDataProfile profile;
	profile.SetWritingMode();
	CShareData_IO::IO_KeyBind(profile, keys, false, *plugins);
	std::wstring record;
	ASSERT_TRUE(profile.GetProfileData(L"KeyBind", L"KeyBind[000]", record));
	EXPECT_NE(std::wstring::npos, record.find(L",local/03,"));
	EXPECT_EQ(std::wstring::npos, record.find(L'\0'));

	plugins->m_PluginTable[2].m_szId[0] = L'\0';
	wcscpy_s(plugins->m_PluginTable[4].m_szId, L"local");
	profile.SetReadingMode();
	CShareData_IO::IO_KeyBind(profile, keys, false, *plugins);
	EXPECT_EQ(CPlug::GetPluginFunctionCode(4, 3), keys.m_pKeyNameArr[0].Function(0));
	plugins->m_PluginTable[4].m_szId[0] = L'\0';
	CShareData_IO::IO_KeyBind(profile, keys, false, *plugins);
	EXPECT_EQ(F_DEFAULT, keys.m_pKeyNameArr[0].Function(0));
}

TEST(CShareDataProfile, ExtendedWheelKeyFitsAndMalformedRecordsPreserveAssignments)
{
	CommonSetting_KeyBind keys{};
	std::ranges::fill(keys.m_VKeyToKeyNameArr, 100);
	ASSERT_EQ(std::size(keys.m_VKeyToKeyNameArr), VKEX_WHEEL_RIGHT + 1u);
	ASSERT_TRUE(keys.IsKeyCode(VKEX_WHEEL_RIGHT));
	EXPECT_FALSE(keys.IsKeyCode(-1));
	EXPECT_FALSE(keys.IsKeyCode(VKEX_WHEEL_RIGHT + 1));
	keys.m_nKeyNameArrNum = 1;
	keys.m_VKeyToKeyNameArr[VKEX_WHEEL_RIGHT] = 0;
	keys.m_pKeyNameArr[0].SetKeyCode(VKEX_WHEEL_RIGHT);
	keys.m_pKeyNameArr[0].SetName(L"Wheel");
	keys.m_pKeyNameArr[0].Assign(0, F_WHEELRIGHT);
	CDataProfile profile;
	profile.SetReadingMode();
	profile.SetProfileData(L"KeyBind", L"KeyBind[000]", L"010B,0,0,0,0,0,0,0,0,bad");
	profile.SetProfileData(L"KeyBind", L"KeyBind[001]", L"010A,0,0,incomplete");
	const auto plugins = std::make_unique<CommonSetting_Plugin>();
	CShareData_IO::IO_KeyBind(profile, keys, false, *plugins);
	EXPECT_EQ(1, keys.m_nKeyNameArrNum);
	EXPECT_EQ(F_WHEELRIGHT, keys.m_pKeyNameArr[0].Function(0));
	const auto labels = CKeyBind::GetKeyStrList(1, keys.m_pKeyNameArr, F_WHEELRIGHT, FALSE);
	ASSERT_EQ(1u, labels.size());
	EXPECT_STREQ(L"Wheel", labels[0].GetStringPtr());
}

TEST(CShareDataProfile, FileTreeItemsKeepOnlyTheFieldsOfTheSelectedType)
{
	const auto folder = SFileTreeItem::Folder(L"group");
	EXPECT_EQ(EFileTreeItemType_Folder, folder.Type());
	EXPECT_TRUE(folder.Target().empty());
	EXPECT_TRUE(folder.Pattern().empty());
	const auto grep = SFileTreeItem::Grep(L"src", L"sources", L"*.cpp", false, true, true);
	const auto child = grep.AtDepth(2);
	EXPECT_EQ(0, grep.Depth());
	EXPECT_EQ(2, child.Depth());
	EXPECT_STREQ(L"*.cpp", child.Pattern().c_str());
	EXPECT_FALSE(child.IgnoreHidden());
	EXPECT_TRUE(child.IgnoreReadOnly());
	EXPECT_TRUE(child.IgnoreSystem());
	auto file = SFileTreeItem::File(L"main.cpp", L"entry");
	EXPECT_TRUE(file.Pattern().empty());
	EXPECT_FALSE(file.ReplacePath(std::wstring(SFileTreeItem::TextCapacity, L'x')));
	EXPECT_STREQ(L"main.cpp", file.Target().c_str());
	EXPECT_TRUE(file.ReplacePath(L"new.cpp"));
	EXPECT_STREQ(L"new.cpp", file.Target().c_str());
	EXPECT_STREQ(L"entry", file.Label().c_str());
}

TEST(CShareDataProfile, FileTreeRejectsOversizeWithoutReplacingThePreviousTree)
{
	SFileTree tree{};
	tree.ResetItems();
	ASSERT_EQ(1u, tree.Items().size());
	std::vector<SFileTreeItem> items(SFileTree::MaxItems + 1);
	EXPECT_FALSE(tree.ReplaceItems(items));
	ASSERT_EQ(1u, tree.Items().size());
	EXPECT_STREQ(L".", tree.Items().front().Target().c_str());
	items.pop_back();
	EXPECT_TRUE(tree.ReplaceItems(items));
	EXPECT_EQ(items.size(), tree.Items().size());
}

TEST(CShareDataProfile, DarkModeDefaultAndExistingValues)
{
	// A missing key represents a new profile and keeps the dark-mode default.
	EXPECT_THAT(ReadDarkModeFromProfile(std::nullopt), IsTrue());

	// Existing profiles retain an explicitly saved setting.
	EXPECT_THAT(ReadDarkModeFromProfile(L"0"), IsFalse());
	EXPECT_THAT(ReadDarkModeFromProfile(L"1"), IsTrue());
}

TEST(CShareDataProfile, MainMenuSeparatesResourceLinesFromProfileEntries)
{
	auto plugins = std::make_unique<CommonSetting_Plugin>();
	auto menu = std::make_unique<CommonSetting_MainMenu>();
	menu->m_nMainMenuNum = 1;
	menu->m_cMainMenuTbl[0] = CMainMenu::Create(T_LEAF, F_FILEOPEN, 0, L'O');
	CDataProfile profile;
	profile.SetReadingMode();
	std::vector<std::wstring> resource;
	CShareData_IO::IO_MainMenu(profile, &resource, *menu, false, *plugins);
	EXPECT_EQ(1, menu->m_nMainMenuNum);
	EXPECT_EQ(F_FILEOPEN, menu->m_cMainMenuTbl[0].Command());

	resource = { L"1", L"0,0,30102,,,File", L"1,0,30101," };
	CShareData_IO::IO_MainMenu(profile, &resource, *menu, false, *plugins);
	ASSERT_EQ(2, menu->m_nMainMenuNum);
	EXPECT_TRUE(menu->m_bMainMenuKeyParentheses);
	EXPECT_EQ(L',', menu->m_cMainMenuTbl[0].Key()[0]);
	EXPECT_STREQ(L"File", menu->m_cMainMenuTbl[0].Name());
	EXPECT_EQ(L'\0', menu->m_cMainMenuTbl[1].Key()[0]);
	EXPECT_EQ(1, menu->m_cMainMenuTbl[1].Level());

	profile.SetProfileData(L"MainMenu", L"nMainMenuNum", L"2");
	profile.SetProfileData(L"MainMenu", L"MM[000]", L"0,0,30102,O,Open");
	CShareData_IO::IO_MainMenu(profile, *menu, false, *plugins);
	EXPECT_EQ(L'O', menu->m_cMainMenuTbl[0].Key()[0]);
	EXPECT_STREQ(L"Open", menu->m_cMainMenuTbl[0].Name());
	EXPECT_EQ(F_INVALID, menu->m_cMainMenuTbl[1].Command());
	EXPECT_EQ(-1, menu->m_nMenuTopIdx[1]);
}

TEST(CShareDataProfile, MainMenuMissingVersionStartsHistoricalMigrations)
{
	constexpr int currentVersion = 3;

	// The menu resource is a base, not a complete historical upgrade result.
	// A missing version must therefore replay duplicate-guarded additions.
	EXPECT_THAT(CShareData_IO::ResolveMainMenuReadVersion(true, false, currentVersion, currentVersion), Eq(0));

	// An existing current-version profile intentionally keeps a user-deleted
	// command deleted instead of adding it back during subsequent loads.
	EXPECT_THAT(CShareData_IO::ResolveMainMenuReadVersion(true, true, currentVersion, currentVersion), Eq(currentVersion));
}

namespace {

constexpr std::array kKnownV7FileMenu = {
	SMenuItem{ 0, 34052, 'F' }, SMenuItem{ 1, 30101, 'N' }, SMenuItem{ 1, 30110, 'M' },
	SMenuItem{ 1, 30102, 'O' }, SMenuItem{ 1, 30997, 'F' }, SMenuItem{ 1, 30103, 'S' },
	SMenuItem{ 1, 30104, 'A' }, SMenuItem{ 1, 30120, 'Z' }, SMenuItem{ 1, 1 },
	SMenuItem{ 1, 30109, 'E' }, SMenuItem{ 1, 31320, 'C' }, SMenuItem{ 1, 30105, 'R' },
	SMenuItem{ 1, 30107, 'L' }, SMenuItem{ 1, 34005, 'W' }, SMenuItem{ 2, 30119, 'W' },
	SMenuItem{ 2, 1 }, SMenuItem{ 2, 30111, 'S' }, SMenuItem{ 2, 30112, 'J' },
	SMenuItem{ 2, 30113, 'E' }, SMenuItem{ 2, 30122, 'L' }, SMenuItem{ 2, 30114, 'U' },
	SMenuItem{ 2, 30117, 'N' }, SMenuItem{ 2, 30115, '8' }, SMenuItem{ 2, 30118, 'C' },
	SMenuItem{ 2, 30116, '7' }, SMenuItem{ 1, 1 }, SMenuItem{ 1, 30150, 'P' },
	SMenuItem{ 1, 30151, 'V' }, SMenuItem{ 1, 30152, 'U' }, SMenuItem{ 1, 1 },
	SMenuItem{ 1, 30190, 'T' }, SMenuItem{ 1, 30180, 'B' }, SMenuItem{ 1, 1 },
	SMenuItem{ 1, 34061, 'R' }, SMenuItem{ 2, 29003 }, SMenuItem{ 2, 1 },
	SMenuItem{ 2, 29002 }, SMenuItem{ 1, 1 }, SMenuItem{ 1, 31380, 'G' },
	SMenuItem{ 1, 30194, 'Q' }, SMenuItem{ 1, 30195, 'X' },
};

// This is the pre-version-6 File run.  It is intentionally not a v8 resource
// with its File prefix replaced: ApplyMainMenuHistoricalAdditions performs the
// real v6 Open Recent structural migration and the version-7 Open Folder add.
constexpr std::array kPreV6FileMenu = {
	SMenuItem{ 0, 34052, 'F' }, SMenuItem{ 1, 30101, 'N' }, SMenuItem{ 1, 30110, 'M' },
	SMenuItem{ 1, 30102, 'O' }, SMenuItem{ 1, 30103, 'S' }, SMenuItem{ 1, 30104, 'A' },
	SMenuItem{ 1, 30120, 'Z' }, SMenuItem{ 1, 1 }, SMenuItem{ 1, 30109, 'E' },
	SMenuItem{ 1, 31320, 'C' }, SMenuItem{ 1, 30105, 'R' }, SMenuItem{ 1, 30107, 'L' },
	SMenuItem{ 1, 34005, 'W' }, SMenuItem{ 2, 30119, 'W' }, SMenuItem{ 2, 1 },
	SMenuItem{ 2, 30111, 'S' }, SMenuItem{ 2, 30112, 'J' }, SMenuItem{ 2, 30113, 'E' },
	SMenuItem{ 2, 30122, 'L' }, SMenuItem{ 2, 30114, 'U' }, SMenuItem{ 2, 30117, 'N' },
	SMenuItem{ 2, 30115, '8' }, SMenuItem{ 2, 30118, 'C' }, SMenuItem{ 2, 30116, '7' },
	SMenuItem{ 1, 1 }, SMenuItem{ 1, 30150, 'P' }, SMenuItem{ 1, 30151, 'V' },
	SMenuItem{ 1, 30152, 'U' }, SMenuItem{ 1, 1 }, SMenuItem{ 1, 30190, 'T' },
	SMenuItem{ 1, 30180, 'B' }, SMenuItem{ 1, 1 }, SMenuItem{ 1, 34006, 'F' },
	SMenuItem{ 2, 29002 }, SMenuItem{ 1, 34007, 'D' }, SMenuItem{ 2, 29003 },
	SMenuItem{ 1, 1 }, SMenuItem{ 1, 31380, 'G' }, SMenuItem{ 1, 30194, 'Q' },
	SMenuItem{ 1, 30195, 'X' },
};

bool MenuContainsFunction(const CommonSetting_MainMenu& menu, EFunctionCode function)
{
	for (int index = 0; index < menu.m_nMainMenuNum; ++index) {
		if (menu.m_cMainMenuTbl[index].Command() == function) return true;
	}
	return false;
}

std::unique_ptr<CommonSetting_MainMenu> MakePreV6DefaultFromResource(const CommonSetting_MainMenu& resource)
{
	constexpr int kResourceFileItemCount = 46;
	constexpr int kPreV6FileItemCount = static_cast<int>(kPreV6FileMenu.size());
	static_assert(kResourceFileItemCount - kPreV6FileItemCount == 6);
	auto menu = std::make_unique<CommonSetting_MainMenu>(resource);
	for (int index = kResourceFileItemCount; index < menu->m_nMainMenuNum; ++index) {
		menu->m_cMainMenuTbl[index - (kResourceFileItemCount - kPreV6FileItemCount)] = menu->m_cMainMenuTbl[index];
	}
	for (int index = 0; index < kPreV6FileItemCount; ++index) {
		const auto& source = kPreV6FileMenu[static_cast<std::size_t>(index)];
		menu->m_cMainMenuTbl[index] = CMainMenu::Create(source.GetType(), source.m_eFuncCode,
			source.m_nLevel, static_cast<WCHAR>(source.m_chAccessKey));
	}
	menu->m_nMainMenuNum -= kResourceFileItemCount - kPreV6FileItemCount;
	for (int top = 0; top < MAX_MAINMENU_TOP; ++top) {
		if (menu->m_nMenuTopIdx[top] >= kResourceFileItemCount) {
			menu->m_nMenuTopIdx[top] -= kResourceFileItemCount - kPreV6FileItemCount;
		}
	}
	return menu;
}

std::unique_ptr<CommonSetting_MainMenu> MakeKnownV7DefaultFromResource(const CommonSetting_MainMenu& resource)
{
	auto menu = MakePreV6DefaultFromResource(resource);
	CShareData_IO::ApplyMainMenuHistoricalAdditions(*menu, 0);
	return menu;
}

bool RemoveHistoricalMenuItem(CommonSetting_MainMenu& menu, EFunctionCode function, bool removePreviousSeparator)
{
	for (int index = 0; index < menu.m_nMainMenuNum; ++index) {
		if (menu.m_cMainMenuTbl[index].Command() != function) continue;
		int first = index;
		int count = 1;
		if (removePreviousSeparator && index > 0
			&& menu.m_cMainMenuTbl[index - 1].Type() == T_SEPARATOR) {
			first = index - 1;
			count = 2;
		}
		for (int source = first + count; source < menu.m_nMainMenuNum; ++source) {
			menu.m_cMainMenuTbl[source - count] = menu.m_cMainMenuTbl[source];
		}
		menu.m_nMainMenuNum -= count;
		for (int top = 0; top < MAX_MAINMENU_TOP; ++top) {
			if (menu.m_nMenuTopIdx[top] > first) menu.m_nMenuTopIdx[top] -= count;
		}
		return true;
	}
	return false;
}

bool SplitMainMenuOpenRecent(CommonSetting_MainMenu& menu)
{
	for (int index = 0; index + 3 < menu.m_nMainMenuNum; ++index) {
		auto* items = &menu.m_cMainMenuTbl[index];
		if (items[0].Command() != EFunctionCode(F_FILE_OPENRECENT_SUBMENU)
			|| items[1].Command() != F_FOLDER_USED_RECENTLY
			|| items[2].Type() != T_SEPARATOR
			|| items[3].Command() != F_FILE_USED_RECENTLY) continue;
		const int level = items[0].Level();
		items[0] = CMainMenu::Create(T_NODE, EFunctionCode(F_FILE_RCNTFILE_SUBMENU), level, L'F');
		items[1] = CMainMenu::Create(T_SPECIAL, F_FILE_USED_RECENTLY, level + 1);
		items[2] = CMainMenu::Create(T_NODE, EFunctionCode(F_FILE_RCNTFLDR_SUBMENU), level, L'D');
		items[3] = CMainMenu::Create(T_SPECIAL, F_FOLDER_USED_RECENTLY, level + 1);
		return true;
	}
	return false;
}

std::unique_ptr<CommonSetting_MainMenu> MakeHistoricalDefaultForVersion(
	const CommonSetting_MainMenu& resource, int storedVersion)
{
	auto menu = MakeKnownV7DefaultFromResource(resource);
	struct Addition {
		constexpr Addition(int addedVersion, EFunctionCode command, bool hasPreviousSeparator) noexcept
			: version(addedVersion), function(command), previousSeparator(hasPreviousSeparator) {}

		const int version;
		const EFunctionCode function;
		const bool previousSeparator;
	};
	constexpr std::array additions{
		Addition{ 1, F_FILENEW_NEWWINDOW, false }, Addition{ 1, F_CHG_CHARSET, false },
		Addition{ 1, F_FILE_REOPEN_LATIN1, false }, Addition{ 1, F_COPY_COLOR_HTML, false },
		Addition{ 1, F_COPY_COLOR_HTML_LINENUMBER, false }, Addition{ 1, F_GREP_REPLACE_DLG, false },
		Addition{ 1, F_FILETREE, false }, Addition{ 1, F_SHOWMINIMAP, false },
		Addition{ 1, F_FUNCLIST_NEXT, true }, Addition{ 1, F_FUNCLIST_PREV, false },
		Addition{ 1, F_MODIFYLINE_NEXT, false }, Addition{ 1, F_MODIFYLINE_PREV, false },
		Addition{ 1, F_MODIFYLINE_NEXT_SEL, true }, Addition{ 1, F_MODIFYLINE_PREV_SEL, false },
		Addition{ 2, F_DLGWINLIST, false }, Addition{ 4, F_TOGGLE_MARKDOWN_PREVIEW, false },
		Addition{ 7, F_OPEN_WORKSPACE_FOLDER, false },
	};
	for (auto it = additions.rbegin(); it != additions.rend(); ++it) {
		if (it->version > storedVersion) EXPECT_TRUE(RemoveHistoricalMenuItem(*menu, it->function, it->previousSeparator));
	}
	if (storedVersion < 6) EXPECT_TRUE(SplitMainMenuOpenRecent(*menu));
	return menu;
}

void ExpectSameMenuModel(const CommonSetting_MainMenu& expected, const CommonSetting_MainMenu& actual)
{
	EXPECT_EQ(expected.m_nMainMenuNum, actual.m_nMainMenuNum);
	EXPECT_EQ(expected.m_bMainMenuKeyParentheses, actual.m_bMainMenuKeyParentheses);
	for (int top = 0; top < MAX_MAINMENU_TOP; ++top) EXPECT_EQ(expected.m_nMenuTopIdx[top], actual.m_nMenuTopIdx[top]);
	for (int index = 0; index < expected.m_nMainMenuNum; ++index) {
		EXPECT_EQ(expected.m_cMainMenuTbl[index].Type(), actual.m_cMainMenuTbl[index].Type()) << index;
		EXPECT_EQ(expected.m_cMainMenuTbl[index].Command(), actual.m_cMainMenuTbl[index].Command()) << index;
		EXPECT_EQ(expected.m_cMainMenuTbl[index].Level(), actual.m_cMainMenuTbl[index].Level()) << index;
		EXPECT_STREQ(expected.m_cMainMenuTbl[index].Key(), actual.m_cMainMenuTbl[index].Key()) << index;
		EXPECT_STREQ(expected.m_cMainMenuTbl[index].Name(), actual.m_cMainMenuTbl[index].Name()) << index;
	}
}
}

namespace {
	//! `MergeMainMenuOpenRecent` に渡すメニュー表を組み立てる。
	std::unique_ptr<CommonSetting_MainMenu> MakeMainMenu(std::initializer_list<SMenuItem> items)
	{
		auto menu = std::make_unique<CommonSetting_MainMenu>();	// 値初期化でゼロクリアされる
		menu->m_nMainMenuNum = static_cast<int>(items.size());
		int i = 0;
		for (const auto& item : items) {
			menu->m_cMainMenuTbl[i] = CMainMenu::Create(item.GetType(), item.m_eFuncCode,
				item.m_nLevel, static_cast<WCHAR>(item.m_chAccessKey));
			++i;
		}
		return menu;
	}
}

TEST(CShareDataProfile, MainMenuVersion7OpenFolderMigrationIsIdempotent)
{
	auto menu = MakeMainMenu({
		SMenuItem{ 0, 34052, 'F' },
		SMenuItem{ 1, 30102, 'O' },
		SMenuItem{ 1, 30103, 'S' },
	});
	const int beforeCount = menu->m_nMainMenuNum;

	ASSERT_TRUE(CShareData_IO::AddMainMenuItemIfMissing(*menu, 30997, 30102, L'F', false, false));
	EXPECT_EQ(beforeCount + 1, menu->m_nMainMenuNum);
	EXPECT_EQ(EFunctionCode(30997), menu->m_cMainMenuTbl[2].Command());
	EXPECT_EQ(1, menu->m_cMainMenuTbl[2].Level());
	EXPECT_EQ(L'F', menu->m_cMainMenuTbl[2].Key()[0]);

	// Replaying the version-7 migration must not add a second Open Folder entry.
	EXPECT_FALSE(CShareData_IO::AddMainMenuItemIfMissing(*menu, 30997, 30102, L'F', false, false));
	EXPECT_EQ(beforeCount + 1, menu->m_nMainMenuNum);
}

TEST_F(CShareDataTest, MainMenuHistoricalMigrationsBuildTheRealV7DefaultAndPreserveFreshV8File)
{
	const auto& resource = pcShareData->GetDllShareDataPtr()->CommonSettings().m_sMainMenu;
	auto v7 = MakeKnownV7DefaultFromResource(resource);

	ASSERT_EQ(kKnownV7FileMenu.size(), std::size_t(41));
	for (int index = 0; index < static_cast<int>(kKnownV7FileMenu.size()); ++index) {
		const auto& expected = kKnownV7FileMenu[static_cast<std::size_t>(index)];
		const auto& actual = v7->m_cMainMenuTbl[index];
		EXPECT_EQ(expected.GetType(), actual.Type()) << index;
		EXPECT_EQ(expected.m_eFuncCode, actual.Command()) << index;
		EXPECT_EQ(expected.m_nLevel, actual.Level()) << index;
		EXPECT_EQ(static_cast<WCHAR>(expected.m_chAccessKey), actual.Key()[0]) << index;
	}

	// Every historical addition, including the resource omissions that motivated
	// this regression, is present in the canonical v7 model.
	constexpr std::array historicalFunctions{
		F_FILENEW_NEWWINDOW, F_CHG_CHARSET, F_FILE_REOPEN_LATIN1,
		F_COPY_COLOR_HTML, F_COPY_COLOR_HTML_LINENUMBER, F_GREP_REPLACE_DLG,
		F_FILETREE, F_SHOWMINIMAP, F_FUNCLIST_NEXT, F_FUNCLIST_PREV,
		F_MODIFYLINE_NEXT, F_MODIFYLINE_PREV, F_MODIFYLINE_NEXT_SEL,
		F_MODIFYLINE_PREV_SEL, F_DLGWINLIST, F_TOGGLE_MARKDOWN_PREVIEW,
		F_OPEN_WORKSPACE_FOLDER,
	};
	for (const auto function : historicalFunctions) {
		EXPECT_TRUE(MenuContainsFunction(*v7, function)) << static_cast<int>(function);
	}

	// Missing version zero begins from the current resource, retains that
	// File shape, and still gains historical non-File additions.
	auto fresh = std::make_unique<CommonSetting_MainMenu>(resource);
	CShareData_IO::ApplyMainMenuHistoricalAdditions(*fresh, 0);
	for (int index = 0; index < 46; ++index) {
		EXPECT_EQ(resource.m_cMainMenuTbl[index].Type(), fresh->m_cMainMenuTbl[index].Type()) << index;
		EXPECT_EQ(resource.m_cMainMenuTbl[index].Command(), fresh->m_cMainMenuTbl[index].Command()) << index;
		EXPECT_EQ(resource.m_cMainMenuTbl[index].Level(), fresh->m_cMainMenuTbl[index].Level()) << index;
	}
	EXPECT_TRUE(MenuContainsFunction(*fresh, F_TOGGLE_MARKDOWN_PREVIEW));

	// A persisted v6 menu already has the v6 Open Recent merge and first reaches
	// the canonical v7 shape before the guarded v8 replacement.
	auto v6 = MakeHistoricalDefaultForVersion(resource, 6);
	EXPECT_FALSE(MenuContainsFunction(*v6, F_OPEN_WORKSPACE_FOLDER));
	EXPECT_TRUE(CShareData_IO::MigrateKnownMainMenuDefaultToV8(*v6, 6));
	EXPECT_TRUE(MenuContainsFunction(*v6, F_OPEN_WORKSPACE));
}

TEST_F(CShareDataTest, MainMenuVersion8MigratesRecognizedDefaultsFromEveryPriorVersion)
{
	auto v8 = pcShareData->GetDllShareDataPtr()->CommonSettings().m_sMainMenu;
	CShareData_IO::ApplyMainMenuHistoricalAdditions(v8, 0);
	for (int storedVersion = 0; storedVersion <= 7; ++storedVersion) {
		auto menu = MakeHistoricalDefaultForVersion(pcShareData->GetDllShareDataPtr()->CommonSettings().m_sMainMenu, storedVersion);
		ASSERT_TRUE(CShareData_IO::MigrateKnownMainMenuDefaultToV8(*menu, storedVersion)) << storedVersion;
		ExpectSameMenuModel(v8, *menu);
		EXPECT_FALSE(CShareData_IO::MigrateKnownMainMenuDefaultToV8(*menu, storedVersion)) << storedVersion;
	}
}

static void RenameMenuItem(CMainMenu& entry, std::wstring_view caption)
{
	entry = CMainMenu::Create(entry.Type(), entry.Command(), entry.Level(), entry.Key()[0], caption);
}

TEST_F(CShareDataTest, MainMenuVersion8PreservesCustomizedModelsFromEveryPriorVersion)
{
	const auto& v8 = pcShareData->GetDllShareDataPtr()->CommonSettings().m_sMainMenu;
	for (int storedVersion = 0; storedVersion <= 7; ++storedVersion) {
		auto menu = MakeHistoricalDefaultForVersion(v8, storedVersion);
		RenameMenuItem(menu->m_cMainMenuTbl[menu->m_nMenuTopIdx[1]], L"X");
		const auto before = *menu;
		EXPECT_FALSE(CShareData_IO::MigrateKnownMainMenuDefaultToV8(*menu, storedVersion)) << storedVersion;
		ExpectSameMenuModel(before, *menu);
		EXPECT_FALSE(MenuContainsFunction(*menu, F_OPEN_WORKSPACE)) << storedVersion;
	}
}

TEST_F(CShareDataTest, MainMenuVersion7FullDefaultFingerprintIsStable)
{
	const auto menu = MakeKnownV7DefaultFromResource(pcShareData->GetDllShareDataPtr()->CommonSettings().m_sMainMenu);
	constexpr std::uint64_t kExpectedFingerprint = UINT64_C(812474938483209018);
	EXPECT_EQ(kExpectedFingerprint, CShareData_IO::MainMenuModelFingerprint(*menu));
}

TEST_F(CShareDataTest, MainMenuVersion8RewritesOnlyTheCompleteKnownV7DefaultAndIsIdempotent)
{
	const auto v8 = pcShareData->GetDllShareDataPtr()->CommonSettings().m_sMainMenu;
	auto menu = MakeKnownV7DefaultFromResource(v8);
	auto expectedV8 = std::make_unique<CommonSetting_MainMenu>(v8);
	CShareData_IO::ApplyMainMenuHistoricalAdditions(*expectedV8, 0);

	ASSERT_TRUE(CShareData_IO::MigrateMainMenuV7DefaultToV8(*menu));
	EXPECT_EQ(EFunctionCode(F_OPEN_WORKSPACE), menu->m_cMainMenuTbl[6].Command());
	EXPECT_EQ(EFunctionCode(F_FILE_OPENRECENT_SUBMENU), menu->m_cMainMenuTbl[7].Command());
	EXPECT_EQ(F_RECENT_WORKSPACE_LIST, menu->m_cMainMenuTbl[8].Command());
	EXPECT_EQ(EFunctionCode(F_ADD_FOLDER_TO_WORKSPACE), menu->m_cMainMenuTbl[10].Command());
	EXPECT_EQ(EFunctionCode(F_SAVE_WORKSPACE_AS), menu->m_cMainMenuTbl[11].Command());
	EXPECT_EQ(EFunctionCode(F_DUPLICATE_WORKSPACE), menu->m_cMainMenuTbl[12].Command());
	EXPECT_EQ(EFunctionCode(F_CLOSE_ACTIVE_EDITOR), menu->m_cMainMenuTbl[18].Command());
	EXPECT_EQ(EFunctionCode(F_CLOSE_WORKSPACE), menu->m_cMainMenuTbl[19].Command());
	EXPECT_EQ(EFunctionCode(F_EXITALL), menu->m_cMainMenuTbl[22].Command());
	// The File run no longer carries a second recent-folder surface; Open Recent
	// at index 7 is the only one, so the next top-level menu starts at 46.
	EXPECT_FALSE(MenuContainsFunction(*menu, EFunctionCode(F_FILE_RCNTFLDR_SUBMENU)));
	EXPECT_EQ(EFunctionCode(34053), menu->m_cMainMenuTbl[46].Command());
	EXPECT_EQ(46, menu->m_nMenuTopIdx[1]);
	ExpectSameMenuModel(*expectedV8, *menu);
	const int count = menu->m_nMainMenuNum;
	EXPECT_FALSE(CShareData_IO::MigrateMainMenuV7DefaultToV8(*menu));
	EXPECT_EQ(count, menu->m_nMainMenuNum);
}

TEST_F(CShareDataTest, MainMenuVersion8DoesNotRewriteAnyCustomizedV7Model)
{
	auto menu = MakeKnownV7DefaultFromResource(pcShareData->GetDllShareDataPtr()->CommonSettings().m_sMainMenu);
	RenameMenuItem(menu->m_cMainMenuTbl[1], L"X");
	auto& rekeyed = menu->m_cMainMenuTbl[2];
	rekeyed = CMainMenu::Create(rekeyed.Type(), rekeyed.Command(), rekeyed.Level(), L'X', rekeyed.Name());
	auto& node = menu->m_cMainMenuTbl[3];
	node = CMainMenu::Create(T_NODE, node.Command(), node.Level(), node.Key()[0], node.Name());
	std::swap(menu->m_cMainMenuTbl[4], menu->m_cMainMenuTbl[5]);
	RenameMenuItem(menu->m_cMainMenuTbl[menu->m_nMenuTopIdx[1]], L"X"); // customization outside File
	const auto before = *menu;
	EXPECT_FALSE(CShareData_IO::MigrateMainMenuV7DefaultToV8(*menu));
	ExpectSameMenuModel(before, *menu);
}

TEST_F(CShareDataTest, MainMenuVersion8DoesNotRewriteV7InsertionOrDeletion)
{
	for (const bool insert : { false, true }) {
		auto menu = MakeKnownV7DefaultFromResource(pcShareData->GetDllShareDataPtr()->CommonSettings().m_sMainMenu);
		if (insert) {
			for (int index = menu->m_nMainMenuNum - 1; index >= 1; --index) {
				menu->m_cMainMenuTbl[index + 1] = menu->m_cMainMenuTbl[index];
			}
			menu->m_cMainMenuTbl[1] = menu->m_cMainMenuTbl[2];
			++menu->m_nMainMenuNum;
			for (int top = 0; top < MAX_MAINMENU_TOP; ++top) {
				if (menu->m_nMenuTopIdx[top] >= 1) ++menu->m_nMenuTopIdx[top];
			}
		} else {
			--menu->m_nMainMenuNum; // deletion at the end retains valid top indices
		}
		const auto before = *menu;
		EXPECT_FALSE(CShareData_IO::MigrateMainMenuV7DefaultToV8(*menu));
		ExpectSameMenuModel(before, *menu);
	}
}

TEST_F(CShareDataTest, MainMenuVersion8FreshResourceIsNotRewritten)
{
	const auto before = pcShareData->GetDllShareDataPtr()->CommonSettings().m_sMainMenu;
	auto menu = std::make_unique<CommonSetting_MainMenu>(before);
	EXPECT_FALSE(CShareData_IO::MigrateMainMenuV7DefaultToV8(*menu));
	ExpectSameMenuModel(before, *menu);
}

namespace {

//! The File run version 8 actually shipped: one combined Open Recent submenu
//! plus the legacy recent-folder node that duplicated its first group.
std::unique_ptr<CommonSetting_MainMenu> MakeV8FileMenuWithRedundantRecentFolder()
{
	auto menu = MakeMainMenu({
		SMenuItem{ 0, 34052, 'F' },
		SMenuItem{ 1, 30102, 'O' },
		SMenuItem{ 1, 34061, 'R' },	// Open Recent
		SMenuItem{ 2, 29007 },		// its combined projection
		SMenuItem{ 1, 30180, 'B' },
		SMenuItem{ 1, 34007, 'R' },	// legacy 最近使ったフォルダー
		SMenuItem{ 2, 29003 },		// its only child
		SMenuItem{ 1, 31380, 'G' },
		SMenuItem{ 0, 34053, 'E' },
		SMenuItem{ 1, 30210, 'U' },
	});
	menu->m_nMenuTopIdx[0] = 0;
	menu->m_nMenuTopIdx[1] = 8;
	return menu;
}

}

TEST(CShareDataProfile, MainMenuVersion9DropsTheRecentFolderSubmenuOpenRecentAlreadyProjects)
{
	auto menu = MakeV8FileMenuWithRedundantRecentFolder();

	ASSERT_TRUE(CShareData_IO::RemoveMainMenuRedundantRecentFolderSubmenu(*menu));
	EXPECT_EQ(8, menu->m_nMainMenuNum);
	EXPECT_FALSE(MenuContainsFunction(*menu, EFunctionCode(F_FILE_RCNTFLDR_SUBMENU)));
	EXPECT_FALSE(MenuContainsFunction(*menu, F_FOLDER_USED_RECENTLY));

	// The surviving Open Recent node and its projection keep their positions, the
	// items after the removed pair close the gap, and Edit's top index follows.
	EXPECT_EQ(EFunctionCode(F_FILE_OPENRECENT_SUBMENU), menu->m_cMainMenuTbl[2].Command());
	EXPECT_EQ(F_RECENT_WORKSPACE_LIST, menu->m_cMainMenuTbl[3].Command());
	EXPECT_EQ(EFunctionCode(30180), menu->m_cMainMenuTbl[4].Command());
	EXPECT_EQ(EFunctionCode(31380), menu->m_cMainMenuTbl[5].Command());
	EXPECT_EQ(0, menu->m_nMenuTopIdx[0]);
	EXPECT_EQ(6, menu->m_nMenuTopIdx[1]);

	const auto after = *menu;
	EXPECT_FALSE(CShareData_IO::RemoveMainMenuRedundantRecentFolderSubmenu(*menu));
	ExpectSameMenuModel(after, *menu);
}

TEST(CShareDataProfile, MainMenuVersion9KeepsARecentFolderSubmenuThatIsNotRedundant)
{
	// A pre-v8 menu whose Open Recent still projects the folder list itself has
	// no combined projection to make the sibling node redundant.
	auto menu = MakeMainMenu({
		SMenuItem{ 0, 34052, 'F' },
		SMenuItem{ 1, 34061, 'R' },
		SMenuItem{ 2, 29003 },
		SMenuItem{ 2, 1 },
		SMenuItem{ 2, 29002 },
		SMenuItem{ 1, 34007, 'R' },
		SMenuItem{ 2, 29003 },
	});
	const auto before = *menu;
	EXPECT_FALSE(CShareData_IO::RemoveMainMenuRedundantRecentFolderSubmenu(*menu));
	ExpectSameMenuModel(before, *menu);
}

TEST(CShareDataProfile, MainMenuVersion9KeepsARenamedRecentFolderSubmenu)
{
	// A user-supplied caption is a customization; removing the node would discard it.
	auto menu = MakeV8FileMenuWithRedundantRecentFolder();
	RenameMenuItem(menu->m_cMainMenuTbl[5], L"X");
	const auto before = *menu;
	EXPECT_FALSE(CShareData_IO::RemoveMainMenuRedundantRecentFolderSubmenu(*menu));
	ExpectSameMenuModel(before, *menu);
}

TEST(CShareDataProfile, MainMenuVersion9KeepsARecentFolderSubmenuHoldingExtraItems)
{
	// Only the bare node/projection pair is redundant.  Anything else the user put
	// inside it must survive, because Open Recent does not reproduce it.
	auto menu = MakeMainMenu({
		SMenuItem{ 0, 34052, 'F' },
		SMenuItem{ 1, 34061, 'R' },
		SMenuItem{ 2, 29007 },
		SMenuItem{ 1, 34007, 'R' },
		SMenuItem{ 2, 29003 },
		SMenuItem{ 2, 30102, 'O' },
	});
	const auto before = *menu;
	EXPECT_FALSE(CShareData_IO::RemoveMainMenuRedundantRecentFolderSubmenu(*menu));
	ExpectSameMenuModel(before, *menu);
}

TEST_F(CShareDataTest, MainMenuVersion9FreshResourceHasNoRedundantRecentFolderSubmenu)
{
	const auto before = pcShareData->GetDllShareDataPtr()->CommonSettings().m_sMainMenu;
	EXPECT_FALSE(MenuContainsFunction(before, EFunctionCode(F_FILE_RCNTFLDR_SUBMENU)));
	auto menu = std::make_unique<CommonSetting_MainMenu>(before);
	EXPECT_FALSE(CShareData_IO::RemoveMainMenuRedundantRecentFolderSubmenu(*menu));
	ExpectSameMenuModel(before, *menu);
}

TEST(CShareDataProfile, MainMenuVersion6MergesTheTwoMruSubmenusIntoOneOpenRecent)
{
	// VS Code のファイルメニューは "Open Recent" という単一のサブメニューを持ち、
	// 最近使ったフォルダー・区切り線・最近使ったファイルの順に並べる。移行は同じ
	// 項目数の置き換えなので、m_nMainMenuNum も m_nMenuTopIdx も動かない。
	auto menu = MakeMainMenu({
		SMenuItem{ 0, 34052, 'F' },
		SMenuItem{ 1, 30190, 'T' },
		SMenuItem{ 1, 34006, 'F' },
		SMenuItem{ 2, 29002 },
		SMenuItem{ 1, 34007, 'D' },
		SMenuItem{ 2, 29003 },
		SMenuItem{ 1, 1 },
	});
	menu->m_nMenuTopIdx[0] = 0;
	const int nBeforeNum = menu->m_nMainMenuNum;

	ASSERT_THAT(CShareData_IO::MergeMainMenuOpenRecent(*menu), IsTrue());

	EXPECT_THAT(menu->m_nMainMenuNum, Eq(nBeforeNum));
	EXPECT_THAT(menu->m_nMenuTopIdx[0], Eq(0));

	EXPECT_THAT(menu->m_cMainMenuTbl[2].Type(),  Eq(T_NODE));
	EXPECT_THAT(menu->m_cMainMenuTbl[2].Command(),  Eq(EFunctionCode(F_FILE_OPENRECENT_SUBMENU)));
	EXPECT_THAT(menu->m_cMainMenuTbl[2].Level(), Eq(1));
	EXPECT_THAT(menu->m_cMainMenuTbl[2].Key()[0], Eq(L'R'));
	// 名前が空のときだけストリングテーブルの訳語が使われる。
	EXPECT_THAT(menu->m_cMainMenuTbl[2].Name(), StrEq(L""));

	EXPECT_THAT(menu->m_cMainMenuTbl[3].Type(),  Eq(T_SPECIAL));
	EXPECT_THAT(menu->m_cMainMenuTbl[3].Command(),  Eq(F_FOLDER_USED_RECENTLY));
	EXPECT_THAT(menu->m_cMainMenuTbl[3].Level(), Eq(2));

	EXPECT_THAT(menu->m_cMainMenuTbl[4].Type(),  Eq(T_SEPARATOR));
	EXPECT_THAT(menu->m_cMainMenuTbl[4].Command(),  Eq(F_SEPARATOR));
	EXPECT_THAT(menu->m_cMainMenuTbl[4].Level(), Eq(2));

	EXPECT_THAT(menu->m_cMainMenuTbl[5].Type(),  Eq(T_SPECIAL));
	EXPECT_THAT(menu->m_cMainMenuTbl[5].Command(),  Eq(F_FILE_USED_RECENTLY));
	EXPECT_THAT(menu->m_cMainMenuTbl[5].Level(), Eq(2));

	// 直後の区切り線と、前後の項目は触らない。
	EXPECT_THAT(menu->m_cMainMenuTbl[1].Command(), Eq(EFunctionCode(30190)));
	EXPECT_THAT(menu->m_cMainMenuTbl[6].Type(), Eq(T_SEPARATOR));
	EXPECT_THAT(menu->m_cMainMenuTbl[6].Level(), Eq(1));

	// 二度目は該当する並びが無いので何も起きない。
	EXPECT_THAT(CShareData_IO::MergeMainMenuOpenRecent(*menu), IsFalse());
}

TEST(CShareDataProfile, MainMenuVersion6LeavesACustomizedMenuUntouched)
{
	// 並びが完全一致しない場合は書き換えない。ユーザーが片方を消した/順番を入れ替えた
	// メニューを壊さないための境界。
	auto reordered = MakeMainMenu({
		SMenuItem{ 0, 34052, 'F' },
		SMenuItem{ 1, 34007, 'D' },
		SMenuItem{ 2, 29003 },
		SMenuItem{ 1, 34006, 'F' },
		SMenuItem{ 2, 29002 },
	});
	EXPECT_THAT(CShareData_IO::MergeMainMenuOpenRecent(*reordered), IsFalse());
	EXPECT_THAT(reordered->m_cMainMenuTbl[1].Command(), Eq(EFunctionCode(F_FILE_RCNTFLDR_SUBMENU)));
	EXPECT_THAT(reordered->m_cMainMenuTbl[3].Command(), Eq(EFunctionCode(F_FILE_RCNTFILE_SUBMENU)));

	// 「最近使ったフォルダー」だけを消したメニューも対象外。
	auto filesOnly = MakeMainMenu({
		SMenuItem{ 0, 34052, 'F' },
		SMenuItem{ 1, 34006, 'F' },
		SMenuItem{ 2, 29002 },
		SMenuItem{ 1, 1 },
	});
	EXPECT_THAT(CShareData_IO::MergeMainMenuOpenRecent(*filesOnly), IsFalse());
	EXPECT_THAT(filesOnly->m_cMainMenuTbl[1].Command(), Eq(EFunctionCode(F_FILE_RCNTFILE_SUBMENU)));
	EXPECT_THAT(filesOnly->m_cMainMenuTbl[2].Command(), Eq(F_FILE_USED_RECENTLY));

	// 階層が食い違う並びも対象外。
	auto flattened = MakeMainMenu({
		SMenuItem{ 0, 34052, 'F' },
		SMenuItem{ 1, 34006, 'F' },
		SMenuItem{ 1, 29002 },
		SMenuItem{ 1, 34007, 'D' },
		SMenuItem{ 2, 29003 },
	});
	EXPECT_THAT(CShareData_IO::MergeMainMenuOpenRecent(*flattened), IsFalse());
	EXPECT_THAT(flattened->m_cMainMenuTbl[1].Command(), Eq(EFunctionCode(F_FILE_RCNTFILE_SUBMENU)));
}

/*!
 * @brief 言語切替のテスト
 */
TEST_F(CShareDataTest, ChangeLang001)
{
	// 言語切り替えのテストを実施する
	std::vector<std::wstring> values;
	pcShareData->ConvertLangValues(values, true);
	CSelectLang::ChangeLang(L"sakura_lang_en_US.dll");
	pcShareData->ConvertLangValues(values, false);
	pcShareData->RefreshString();

	// 言語を元に戻す
	CSelectLang::ChangeLang(L"");
}

/*!
 * @brief マクロファイル名取得のテスト
 *
 * インデックス-1はキーマクロのファイル名を返す。
 */
TEST_F(CShareDataTest, GetMacroFilename001)
{
	const auto keyMacoroPath = GetExeFileName().replace_filename(L"RecKey.mac"s);
	std::wstring buffer(_MAX_PATH, L'\0');

	// バッファにnullを指定した場合、格納すべき文字数を符号反転して返す
	EXPECT_THAT(pcShareData->GetMacroFilename(-1, nullptr, 0), Eq(-std::ssize(keyMacoroPath.native())));

	// 適切なバッファを指定した場合、キーマクロの文字数を返す
	EXPECT_THAT(pcShareData->GetMacroFilename(-1, std::data(buffer), int(std::size(buffer))), Eq(std::ssize(keyMacoroPath.native())));
	EXPECT_THAT(buffer, StartsWith(keyMacoroPath.native()));

	// バッファサイズが足りない場合、格納すべき文字数を符号反転して返す
	EXPECT_THAT(pcShareData->GetMacroFilename(-1, std::data(buffer), int(std::size(keyMacoroPath.native()))), Eq(-std::ssize(keyMacoroPath.native())));
}

/*!
 * @brief マクロファイル名取得のテスト
 *
 * 指定されたインデックスのファイル名が未設定だった場合、0を返す
 */
TEST_F(CShareDataTest, GetMacroFilename002)
{
	auto& shareData = *pcShareData->GetDllShareDataPtr();
	auto& sMacro = shareData.EditCommonSettings().m_sMacro;

	sMacro.m_MacroTable[2] = {};
	EXPECT_THAT(pcShareData->GetMacroFilename(2, nullptr, 0), Eq(0));
}

/*!
 * @brief マクロファイル名取得のテスト
 *
 * 指定されたインデックスのファイル名がフルパスだった場合のテスト
 */
TEST_F(CShareDataTest, GetMacroFilename003)
{
	auto& shareData = *pcShareData->GetDllShareDataPtr();
	std::wstring buffer(_MAX_PATH, L'\0');

	// テストのために共有データを弄る
	auto& sMacro = shareData.EditCommonSettings().m_sMacro;
	const auto testFilePath = GetIniFileName().replace_filename(L"test.mac"s);
	sMacro.m_MacroTable[3] = MacroRec::From(L"", testFilePath.c_str(), false);

	EXPECT_THAT(pcShareData->GetMacroFilename(3, nullptr, 0), Eq(-std::ssize(testFilePath.native())));

	EXPECT_THAT(pcShareData->GetMacroFilename(3, std::data(buffer), int(std::size(buffer))), Eq(std::ssize(testFilePath.native())));
	EXPECT_THAT(buffer, StartsWith(testFilePath.native()));

	EXPECT_THAT(pcShareData->GetMacroFilename(3, std::data(buffer), int(std::size(testFilePath.native()))), Eq(-std::ssize(testFilePath.native())));

	// 共有データを元に戻す
	sMacro.m_MacroTable[3] = {};
}

/*!
 * @brief マクロファイル名取得のテスト
 *
 * 指定されたインデックスのファイル名が相対パスだった場合のテスト
 */
TEST_F(CShareDataTest, GetMacroFilename004)
{
	auto& shareData = *pcShareData->GetDllShareDataPtr();
	std::wstring buffer(_MAX_PATH, L'\0');

	// テストのために共有データを弄る
	auto& sMacro = shareData.EditCommonSettings().m_sMacro;
	const std::wstring macroFolder{ sMacro.m_szMACROFOLDER };
	::wcscpy_s(sMacro.m_szMACROFOLDER, L".");
	const auto testFilePath = GetIniFileName().remove_filename() / L"." / L"test.mac";
	sMacro.m_MacroTable[4] = MacroRec::From(L"", L"test.mac", false);

	EXPECT_THAT(pcShareData->GetMacroFilename(4, nullptr, 0), Eq(-std::ssize(testFilePath.native())));

	EXPECT_THAT(pcShareData->GetMacroFilename(4, std::data(buffer), int(std::size(buffer))), Eq(std::ssize(testFilePath.native())));
	EXPECT_THAT(buffer, StartsWith(testFilePath.native()));

	EXPECT_THAT(pcShareData->GetMacroFilename(4, std::data(buffer), int(std::size(testFilePath.native()))), Eq(-std::ssize(testFilePath.native())));

	// 共有データを元に戻す
	sMacro.m_MacroTable[4] = {};
	::wcscpy_s(sMacro.m_szMACROFOLDER, macroFolder.c_str());
}

/*!
 * @brief マクロファイル名取得のテスト
 *
 * 指定されたインデックスのファイル名が相対パス、かつ、マクロフォルダーが '\' で終わらない限界長のフルパス だった場合のテスト
 */
TEST_F(CShareDataTest, GetMacroFilename005)
{
	auto& shareData = *pcShareData->GetDllShareDataPtr();
	std::wstring buffer(_MAX_PATH * 2, L'\0');

	// テストのために共有データを弄る
	auto& sMacro = shareData.EditCommonSettings().m_sMacro;
	const std::wstring macroFolder{ sMacro.m_szMACROFOLDER };
	const std::filesystem::path tooLongPath{ std::format(LR"(C:\{:a<256})", L'a') };	// 259文字のパスを作る（MAX_PATHに収まる限界長。）
	::wcsncpy_s(sMacro.m_szMACROFOLDER, tooLongPath.c_str(), _TRUNCATE);
	const auto testFilePath = tooLongPath / L"test.mac";
	sMacro.m_MacroTable[5] = MacroRec::From(L"", L"test.mac", false);

	EXPECT_THAT(pcShareData->GetMacroFilename(5, nullptr, 0), Eq(-std::ssize(testFilePath.native())));

	EXPECT_THAT(pcShareData->GetMacroFilename(5, std::data(buffer), int(std::size(buffer))), Eq(std::ssize(testFilePath.native())));
	EXPECT_THAT(buffer, StartsWith(testFilePath.native()));

	EXPECT_THAT(pcShareData->GetMacroFilename(5, std::data(buffer), int(std::size(testFilePath.native()))), Eq(-std::ssize(testFilePath.native())));

	// 共有データを元に戻す
	sMacro.m_MacroTable[5] = {};
	::wmemset(sMacro.m_szMACROFOLDER, 0, std::size(sMacro.m_szMACROFOLDER));
	::wcscpy_s(sMacro.m_szMACROFOLDER, macroFolder.c_str());
}

TEST_F(CShareDataTest, GetMacroFilename101)
{
	EXPECT_THAT(pcShareData->GetMacroFilename(-2, nullptr, 0), Eq(0)); // 👈バグです。インデックスに下限を下回る値を指定したときに、範囲外アクセスしています。
}

TEST_F(CShareDataTest, GetMacroFilename102)
{
	auto& shareData = *pcShareData->GetDllShareDataPtr();
	std::wstring buffer(_MAX_PATH, L'\0');

	// テストのために共有データを弄る
	auto& sMacro = shareData.EditCommonSettings().m_sMacro;
	const std::wstring macroFolder{ sMacro.m_szMACROFOLDER };
	sMacro.m_szMACROFOLDER[0] = L'\0';

	buffer.front() = L'#';
	EXPECT_EQ(0, pcShareData->GetMacroFilename(MAX_CUSTMACRO, buffer.data(), static_cast<int>(buffer.size())));
	EXPECT_EQ(L'#', buffer.front());
	EXPECT_THAT(pcShareData->GetMacroFilename(MAX_CUSTMACRO, nullptr, 0), Eq(0)); // 👈バグです。インデックスに上限を上回る値を指定したときに、範囲外アクセスしています。

	// 共有データを元に戻す
	::wcscpy_s(sMacro.m_szMACROFOLDER, macroFolder.c_str());
}

/*!
 * @brief マクロの再読み込み設定取得のテスト
 *
 * 指定されたインデックスのファイル名が未設定だった場合、falseを返す
 */
TEST_F(CShareDataTest, BeReloadWhenExecuteMacro001)
{
	auto& shareData = *pcShareData->GetDllShareDataPtr();

	// テストのために共有データを弄る
	auto& sMacro = shareData.EditCommonSettings().m_sMacro;
	sMacro.m_MacroTable[1] = {};

	EXPECT_THAT(pcShareData->BeReloadWhenExecuteMacro(1), IsFalse());
}

/*!
 * @brief マクロの再読み込み設定取得のテスト
 *
 * 指定されたインデックスの再読み込みが有効だった場合、trueを返す
 */
TEST_F(CShareDataTest, BeReloadWhenExecuteMacro002)
{
	auto& shareData = *pcShareData->GetDllShareDataPtr();

	// テストのために共有データを弄る
	auto& sMacro = shareData.EditCommonSettings().m_sMacro;
	const auto testFilePath = GetExeFileName().replace_filename(L"test.mac"s);
	sMacro.m_MacroTable[2] = MacroRec::From(L"", testFilePath.c_str(), true);

	EXPECT_THAT(pcShareData->BeReloadWhenExecuteMacro(2), IsTrue());

	// 共有データを元に戻す
	sMacro.m_MacroTable[2] = {};
}

/*!
 * @brief マクロの再読み込み設定取得のテスト
 *
 * 指定されたインデックスの再読み込みが無効だった場合、falseを返す
 */
TEST_F(CShareDataTest, BeReloadWhenExecuteMacro003)
{
	auto& shareData = *pcShareData->GetDllShareDataPtr();

	// テストのために共有データを弄る
	auto& sMacro = shareData.EditCommonSettings().m_sMacro;
	const auto testFilePath = GetExeFileName().replace_filename(L"test.mac"s);
	sMacro.m_MacroTable[3] = MacroRec::From(L"", testFilePath.c_str(), false);

	EXPECT_THAT(pcShareData->BeReloadWhenExecuteMacro(3), IsFalse());

	// 共有データを元に戻す
	sMacro.m_MacroTable[3] = {};
}

TEST_F(CShareDataTest, BeReloadWhenExecuteMacro101)
{
	EXPECT_THAT(pcShareData->BeReloadWhenExecuteMacro(-1), IsFalse()); // 👈バグです。インデックスに下限を下回る値を指定したときに、範囲外アクセスしています。
}

TEST_F(CShareDataTest, BeReloadWhenExecuteMacro102)
{
	EXPECT_THAT(pcShareData->BeReloadWhenExecuteMacro(MAX_CUSTMACRO), IsFalse()); // 👈バグです。インデックスに上限を上回る値を指定したときに、範囲外アクセスしています。
}

TEST_F(CShareDataTest, CShareDataLockCounter001)
{
	const auto hInstance = ::GetModuleHandleW(nullptr);
	WindowHolder windowHolder{ ::CreateWindowExW(0, WC_STATIC, L"ダミーウインドウ", 0, 1, 1, 1, 1,
		nullptr, nullptr, hInstance, nullptr) };
	ASSERT_TRUE(windowHolder);

	auto initial = std::make_unique<CShareDataLockCounter>();
	ASSERT_EQ(1, CShareDataLockCounter::GetLockCounter());

	// 本物のロックを別スレッドで手放す。共有カウンターに直接書き込まない。
	std::jthread worker([lock = std::move(initial)] {
		::Sleep(2500);
		EXPECT_NE(lock, nullptr);
	});

	{
		const auto acquired = CShareDataLockCounter::Acquire(windowHolder.get());
		ASSERT_NE(nullptr, acquired);
		EXPECT_EQ(1, CShareDataLockCounter::GetLockCounter());
	}
	EXPECT_EQ(0, CShareDataLockCounter::GetLockCounter());
	EXPECT_TRUE(CShareDataLockCounter::WaitUntilUnlocked(windowHolder.get()));
	EXPECT_EQ(0, CShareDataLockCounter::GetLockCounter());
}

TEST_F(CShareDataTest, InterruptedSettingsWaitDoesNotTakeThePrintLock)
{
	CShareDataLockCounter held;
	::PostQuitMessage(0);
	EXPECT_EQ(nullptr, CShareDataLockCounter::Acquire(nullptr));
	EXPECT_EQ(1, CShareDataLockCounter::GetLockCounter());
}

} // namespace env
