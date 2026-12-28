/*
	Copyright (C) 2021-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "pch.h"
#include <windows.h>
#include <array>
#include <bit>
#include <cstddef>
#include <cstring>
#include <type_traits>
#include <string>
#include "mem/CNativeW.h"
#include "env/CDocTypeManager.h"
#include "doc/CDocTypeSetting.h"
#include "view/colors/EColorIndexType.h"

// The legacy shared mapping embeds the full type, including inline strings,
// arrays and the non-standard-layout ColorInfo base. Freeze the original field
// order independently of the production declarations. No member value is read.
class LegacyTypeConfigLayout final {
	friend consteval bool IsLegacyTypeConfigLayout() noexcept;
	// This comparison type models offsets only. No live configuration may be created from it.
	LegacyTypeConfigLayout() = delete;
	int m_nIdx;
	int m_id;
	WCHAR m_szTypeName[MAX_TYPES_NAME];
	WCHAR m_szTypeExts[MAX_TYPES_EXTS];
	int m_nTextWrapMethod;
	CKetaXInt m_nMaxLineKetas;
	int m_nColumnSpace;
	int m_nLineSpace;
	CKetaXInt m_nTabSpace;
	ETabArrow m_bTabArrow;
	EDIT_CHAR m_szTabViewString[8+1];
	bool m_bInsSpace;
	int m_nTsvMode;
	int m_nKeyWordSetIdx[MAX_KEYWORDSET_PER_TYPE];
	CLineComment m_cLineComment;
	CBlockComment m_cBlockComments[2];
	int m_nStringType;
	bool m_bStringLineOnly;
	bool m_bStringEndLine;
	int m_nHeredocType;
	wchar_t m_szIndentChars[64];
	int m_nColorInfoArrNum;
	ColorInfo m_ColorInfoArr[64];
	SFilePath m_szBackImgPath;
	EBackgroundImagePos m_backImgPos;
	bool m_backImgRepeatX;
	bool m_backImgRepeatY;
	bool m_backImgScrollX;
	bool m_backImgScrollY;
	POINT m_backImgPosOffset;
	BYTE m_backImgOpacity;
	bool m_bLineNumIsCRLF;
	int m_nLineTermType;
	wchar_t m_cLineTermChar;
	CKetaXInt m_nVertLineIdx[MAX_VERTLINES];
	int m_nNoteLineOffset;
	bool m_bWordWrap;
	bool m_bKinsokuHead;
	bool m_bKinsokuTail;
	bool m_bKinsokuRet;
	bool m_bKinsokuKuto;
	bool m_bKinsokuHide;
	wchar_t m_szKinsokuHead[200];
	wchar_t m_szKinsokuTail[200];
	wchar_t m_szKinsokuKuto[200];
	int m_nCurrentPrintSetting;
	BOOL m_bOutlineDockDisp;
	EDockSide m_eOutlineDockSide;
	int m_cxOutlineDockLeft;
	int m_cyOutlineDockTop;
	int m_cxOutlineDockRight;
	int m_cyOutlineDockBottom;
	int m_nDockOutline;
	EOutlineType m_eDefaultOutline;
	SFilePath m_szOutlineRuleFilename;
	int m_nOutlineSortCol;
	bool m_bOutlineSortDesc;
	int m_nOutlineSortType;
	SFileTree m_sFileTree;
	ESmartIndentType m_eSmartIndent;
	bool m_bIndentCppStringIgnore;
	bool m_bIndentCppCommentIgnore;
	bool m_bIndentCppUndoSep;
	bool m_bDetectIndentationStyleOnFileLoad;
	int m_nImeState;
	SFilePath m_szHokanFile;
	int m_nHokanType;
	bool m_bUseHokanByFile;
	bool m_bUseHokanByKeyword;
	bool m_bHokanLoHiCase;
	SFilePath m_szExtHelp;
	SFilePath m_szExtHtmlHelp;
	bool m_bHtmlHelpIsSingle;
	bool m_bChkEnterAtEnd;
	SEncodingConfig m_encoding;
	bool m_bUseRegexKeyword;
	DWORD m_nRegexKeyMagicNumber;
	RegexKeywordInfo m_RegexKeywordArr[MAX_REGEX_KEYWORD];
	wchar_t m_RegexKeywordList[MAX_REGEX_KEYWORDLISTLEN];
	bool m_bUseKeyWordHelp;
	int m_nKeyHelpNum;
	KeyHelpInfo m_KeyHelpArr[MAX_KEYHELP_FILE];
	bool m_bUseKeyHelpAllSearch;
	bool m_bUseKeyHelpKeyDisp;
	bool m_bUseKeyHelpPrefix;
	EKeyHelpRMenuType m_eKeyHelpRMenuShowType;
	bool m_bAutoIndent;
	bool m_bAutoIndent_ZENSPACE;
	bool m_bRTrimPrevLine;
	int m_nIndentLayout;
	bool m_bUseDocumentIcon;
	bool m_bUseTypeFont;
	LOGFONT m_lf;
	INT m_nPointSize;
	int m_nLineNumWidth;
};

consteval bool IsLegacyTypeConfigLayout() noexcept
{
	static_assert(!std::is_default_constructible_v<LegacyTypeConfigLayout>);
	union LayoutProbe {
		std::byte bytes[sizeof(STypeConfig)];
		LegacyTypeConfigLayout legacy;
		STypeConfig current;
	};
	const LayoutProbe probe{ .bytes = {} };
	const auto same = []<class T>(const T* previous, const T* current) {
		return static_cast<const void*>(previous) == static_cast<const void*>(current);
	};
	return sizeof(STypeConfig) == sizeof(LegacyTypeConfigLayout)
		&& alignof(STypeConfig) == alignof(LegacyTypeConfigLayout)
		&& std::is_trivially_copyable_v<STypeConfig> == std::is_trivially_copyable_v<LegacyTypeConfigLayout>
		&& std::is_copy_constructible_v<STypeConfig> && std::is_copy_assignable_v<STypeConfig>
		&& same(&probe.legacy.m_nIdx, &probe.current.m_nIdx)
		&& same(&probe.legacy.m_id, &probe.current.m_id)
		&& same(&probe.legacy.m_szTypeName, &probe.current.m_szTypeName)
		&& same(&probe.legacy.m_szTypeExts, &probe.current.m_szTypeExts)
		&& same(&probe.legacy.m_nTextWrapMethod, &probe.current.m_nTextWrapMethod)
		&& same(&probe.legacy.m_nMaxLineKetas, &probe.current.m_nMaxLineKetas)
		&& same(&probe.legacy.m_nColumnSpace, &probe.current.m_nColumnSpace)
		&& same(&probe.legacy.m_nLineSpace, &probe.current.m_nLineSpace)
		&& same(&probe.legacy.m_nTabSpace, &probe.current.m_nTabSpace)
		&& same(&probe.legacy.m_bTabArrow, &probe.current.m_bTabArrow)
		&& same(&probe.legacy.m_szTabViewString, &probe.current.m_szTabViewString)
		&& same(&probe.legacy.m_bInsSpace, &probe.current.m_bInsSpace)
		&& same(&probe.legacy.m_nTsvMode, &probe.current.m_nTsvMode)
		&& same(&probe.legacy.m_nKeyWordSetIdx, &probe.current.m_nKeyWordSetIdx)
		&& same(&probe.legacy.m_cLineComment, &probe.current.m_cLineComment)
		&& same(&probe.legacy.m_cBlockComments, &probe.current.m_cBlockComments)
		&& same(&probe.legacy.m_nStringType, &probe.current.m_nStringType)
		&& same(&probe.legacy.m_bStringLineOnly, &probe.current.m_bStringLineOnly)
		&& same(&probe.legacy.m_bStringEndLine, &probe.current.m_bStringEndLine)
		&& same(&probe.legacy.m_nHeredocType, &probe.current.m_nHeredocType)
		&& same(&probe.legacy.m_szIndentChars, &probe.current.m_szIndentChars)
		&& same(&probe.legacy.m_nColorInfoArrNum, &probe.current.m_nColorInfoArrNum)
		&& same(&probe.legacy.m_ColorInfoArr, &probe.current.m_ColorInfoArr)
		&& same(&probe.legacy.m_szBackImgPath, &probe.current.m_szBackImgPath)
		&& same(&probe.legacy.m_backImgPos, &probe.current.m_backImgPos)
		&& same(&probe.legacy.m_backImgRepeatX, &probe.current.m_backImgRepeatX)
		&& same(&probe.legacy.m_backImgRepeatY, &probe.current.m_backImgRepeatY)
		&& same(&probe.legacy.m_backImgScrollX, &probe.current.m_backImgScrollX)
		&& same(&probe.legacy.m_backImgScrollY, &probe.current.m_backImgScrollY)
		&& same(&probe.legacy.m_backImgPosOffset, &probe.current.m_backImgPosOffset)
		&& same(&probe.legacy.m_backImgOpacity, &probe.current.m_backImgOpacity)
		&& same(&probe.legacy.m_bLineNumIsCRLF, &probe.current.m_bLineNumIsCRLF)
		&& same(&probe.legacy.m_nLineTermType, &probe.current.m_nLineTermType)
		&& same(&probe.legacy.m_cLineTermChar, &probe.current.m_cLineTermChar)
		&& same(&probe.legacy.m_nVertLineIdx, &probe.current.m_nVertLineIdx)
		&& same(&probe.legacy.m_nNoteLineOffset, &probe.current.m_nNoteLineOffset)
		&& same(&probe.legacy.m_bWordWrap, &probe.current.m_bWordWrap)
		&& same(&probe.legacy.m_bKinsokuHead, &probe.current.m_bKinsokuHead)
		&& same(&probe.legacy.m_bKinsokuTail, &probe.current.m_bKinsokuTail)
		&& same(&probe.legacy.m_bKinsokuRet, &probe.current.m_bKinsokuRet)
		&& same(&probe.legacy.m_bKinsokuKuto, &probe.current.m_bKinsokuKuto)
		&& same(&probe.legacy.m_bKinsokuHide, &probe.current.m_bKinsokuHide)
		&& same(&probe.legacy.m_szKinsokuHead, &probe.current.m_szKinsokuHead)
		&& same(&probe.legacy.m_szKinsokuTail, &probe.current.m_szKinsokuTail)
		&& same(&probe.legacy.m_szKinsokuKuto, &probe.current.m_szKinsokuKuto)
		&& same(&probe.legacy.m_nCurrentPrintSetting, &probe.current.m_nCurrentPrintSetting)
		&& same(&probe.legacy.m_bOutlineDockDisp, &probe.current.m_bOutlineDockDisp)
		&& same(&probe.legacy.m_eOutlineDockSide, &probe.current.m_eOutlineDockSide)
		&& same(&probe.legacy.m_cxOutlineDockLeft, &probe.current.m_cxOutlineDockLeft)
		&& same(&probe.legacy.m_cyOutlineDockTop, &probe.current.m_cyOutlineDockTop)
		&& same(&probe.legacy.m_cxOutlineDockRight, &probe.current.m_cxOutlineDockRight)
		&& same(&probe.legacy.m_cyOutlineDockBottom, &probe.current.m_cyOutlineDockBottom)
		&& same(&probe.legacy.m_nDockOutline, &probe.current.m_nDockOutline)
		&& same(&probe.legacy.m_eDefaultOutline, &probe.current.m_eDefaultOutline)
		&& same(&probe.legacy.m_szOutlineRuleFilename, &probe.current.m_szOutlineRuleFilename)
		&& same(&probe.legacy.m_nOutlineSortCol, &probe.current.m_nOutlineSortCol)
		&& same(&probe.legacy.m_bOutlineSortDesc, &probe.current.m_bOutlineSortDesc)
		&& same(&probe.legacy.m_nOutlineSortType, &probe.current.m_nOutlineSortType)
		&& same(&probe.legacy.m_sFileTree, &probe.current.m_sFileTree)
		&& same(&probe.legacy.m_eSmartIndent, &probe.current.m_eSmartIndent)
		&& same(&probe.legacy.m_bIndentCppStringIgnore, &probe.current.m_bIndentCppStringIgnore)
		&& same(&probe.legacy.m_bIndentCppCommentIgnore, &probe.current.m_bIndentCppCommentIgnore)
		&& same(&probe.legacy.m_bIndentCppUndoSep, &probe.current.m_bIndentCppUndoSep)
		&& same(&probe.legacy.m_bDetectIndentationStyleOnFileLoad, &probe.current.m_bDetectIndentationStyleOnFileLoad)
		&& same(&probe.legacy.m_nImeState, &probe.current.m_nImeState)
		&& same(&probe.legacy.m_szHokanFile, &probe.current.m_szHokanFile)
		&& same(&probe.legacy.m_nHokanType, &probe.current.m_nHokanType)
		&& same(&probe.legacy.m_bUseHokanByFile, &probe.current.m_bUseHokanByFile)
		&& same(&probe.legacy.m_bUseHokanByKeyword, &probe.current.m_bUseHokanByKeyword)
		&& same(&probe.legacy.m_bHokanLoHiCase, &probe.current.m_bHokanLoHiCase)
		&& same(&probe.legacy.m_szExtHelp, &probe.current.m_szExtHelp)
		&& same(&probe.legacy.m_szExtHtmlHelp, &probe.current.m_szExtHtmlHelp)
		&& same(&probe.legacy.m_bHtmlHelpIsSingle, &probe.current.m_bHtmlHelpIsSingle)
		&& same(&probe.legacy.m_bChkEnterAtEnd, &probe.current.m_bChkEnterAtEnd)
		&& same(&probe.legacy.m_encoding, &probe.current.m_encoding)
		&& same(&probe.legacy.m_bUseRegexKeyword, &probe.current.m_bUseRegexKeyword)
		&& same(&probe.legacy.m_nRegexKeyMagicNumber, &probe.current.m_nRegexKeyMagicNumber)
		&& same(&probe.legacy.m_RegexKeywordArr, &probe.current.m_RegexKeywordArr)
		&& same(&probe.legacy.m_RegexKeywordList, &probe.current.m_RegexKeywordList)
		&& same(&probe.legacy.m_bUseKeyWordHelp, &probe.current.m_bUseKeyWordHelp)
		&& same(&probe.legacy.m_nKeyHelpNum, &probe.current.m_nKeyHelpNum)
		&& same(&probe.legacy.m_KeyHelpArr, &probe.current.m_KeyHelpArr)
		&& same(&probe.legacy.m_bUseKeyHelpAllSearch, &probe.current.m_bUseKeyHelpAllSearch)
		&& same(&probe.legacy.m_bUseKeyHelpKeyDisp, &probe.current.m_bUseKeyHelpKeyDisp)
		&& same(&probe.legacy.m_bUseKeyHelpPrefix, &probe.current.m_bUseKeyHelpPrefix)
		&& same(&probe.legacy.m_eKeyHelpRMenuShowType, &probe.current.m_eKeyHelpRMenuShowType)
		&& same(&probe.legacy.m_bAutoIndent, &probe.current.m_bAutoIndent)
		&& same(&probe.legacy.m_bAutoIndent_ZENSPACE, &probe.current.m_bAutoIndent_ZENSPACE)
		&& same(&probe.legacy.m_bRTrimPrevLine, &probe.current.m_bRTrimPrevLine)
		&& same(&probe.legacy.m_nIndentLayout, &probe.current.m_nIndentLayout)
		&& same(&probe.legacy.m_bUseDocumentIcon, &probe.current.m_bUseDocumentIcon)
		&& same(&probe.legacy.m_bUseTypeFont, &probe.current.m_bUseTypeFont)
		&& same(&probe.legacy.m_lf, &probe.current.m_lf)
		&& same(&probe.legacy.m_nPointSize, &probe.current.m_nPointSize)
		&& same(&probe.legacy.m_nLineNumWidth, &probe.current.m_nLineNumWidth);
}

static_assert(IsLegacyTypeConfigLayout(), "STypeConfig no longer matches the shared-memory ABI");

TEST(CDocTypeManager, FirstExtensionAdvancesPastWildcards)
{
	WCHAR extension[16]{};
	CDocTypeManager::GetFirstExt(L"*.h,?pp;cpp txt", extension, _countof(extension));
	EXPECT_STREQ(L"cpp", extension);
	CDocTypeManager::GetFirstExt(L"*,?pp", extension, _countof(extension));
	EXPECT_STREQ(L"", extension);
}

TEST(CDocTypeManager, RegexKeywordDelimitersRequireAMatchingPairAndNonemptyBody)
{
	for (const auto* rule : { L"/x/k", L"m/x/k", L"m#x#k", L"/x/ki", L"m/x/ki", L"m#x#ki" }) {
		EXPECT_TRUE(CRegexKeyword::RegexKeyCheckSyntax(rule)) << rule;
	}
	for (const auto* rule : { L"", L"//k", L"m##ki", L"m/x#k", L"m#x/k", L"/x/ik", L"/x/k " }) {
		EXPECT_FALSE(CRegexKeyword::RegexKeyCheckSyntax(rule)) << rule;
	}
}

TEST(CDocTypeManager, RejectedKeywordListsLeaveThePreviousRulesIntact)
{
	auto type = std::make_unique<STypeConfig>();
	CType_Markdown().InitTypeConfig(17, *type);
	const auto original = std::wstring(type->Syntax().RegexPatterns());
	const std::wstring oversize(MAX_REGEX_KEYWORDLISTLEN, L'x');
	EXPECT_FALSE(type->InitializeRegexKeywords({ { COLORIDX_REGEX1, L"/first/k" }, { COLORIDX_REGEX2, oversize } }));
	EXPECT_TRUE(type->Syntax().UsesRegexKeywords());
	EXPECT_EQ(original, type->Syntax().RegexPatterns());
	EXPECT_EQ(COLORIDX_KEYWORD1, type->Syntax().RegexStyles()[0].ColorIndex());
}

TEST(CDocTypeManager, PrintLayoutIsolatedFromTheDocumentAndItsSyntax)
{
	auto document = std::make_unique<STypeConfig>();
	CType_Markdown().InitTypeConfig(17, *document);
	const auto originalWidth = document->Layout().WrapWidth();
	const auto originalTab = document->Layout().TabWidth();
	document->SetColorEnabled(COLORIDX_COMMENT, true);
	auto print = std::make_unique<STypeConfig>(*document);
	print->ConfigurePrintLayout({ CKetaXInt(57), CKetaXInt(7), 1, true, false, true, false, true });
	EXPECT_EQ(CKetaXInt(57), print->Layout().WrapWidth());
	EXPECT_EQ(CKetaXInt(7), print->Layout().TabWidth());
	EXPECT_EQ(1, print->Layout().TsvMode());
	EXPECT_TRUE(print->Wrapping().WordWrap());
	EXPECT_FALSE(print->Wrapping().AvoidLineStart());
	EXPECT_TRUE(print->Wrapping().AvoidLineEnd());
	EXPECT_FALSE(print->Wrapping().HangNewline());
	EXPECT_TRUE(print->Wrapping().HangPunctuation());
	EXPECT_FALSE(print->Syntax().Colors()[COLORIDX_COMMENT].Visible());
	EXPECT_STREQ(L"", print->Syntax().BlockComments()[0].getBlockCommentFrom());
	EXPECT_EQ(originalWidth, document->Layout().WrapWidth());
	EXPECT_EQ(originalTab, document->Layout().TabWidth());
	EXPECT_TRUE(document->Syntax().Colors()[COLORIDX_COMMENT].Visible());
	EXPECT_STREQ(L"<!--", document->Syntax().BlockComments()[0].getBlockCommentFrom());
}

TEST(CDocTypeManager, OutlineDockPlacementIsCopiedWithoutSharingSubsequentResizes)
{
	auto common = std::make_unique<CommonSetting_OutLine>();
	auto type = std::make_unique<STypeConfig>();
	OutlineDockEditor placement(*common);
	placement.Place(TRUE, DOCKSIDE_TOP);
	placement.Resize(DOCKSIDE_LEFT, 50, 60);
	placement.Resize(DOCKSIDE_TOP, 51, 61);
	placement.Resize(DOCKSIDE_RIGHT, 52, 62);
	placement.Resize(DOCKSIDE_BOTTOM, 53, 63);
	OutlineDockEditor local(*type);
	local.CopyFrom(placement);
	local.Resize(DOCKSIDE_TOP, 80, 90);
	local.Resize(DOCKSIDE_FLOAT, 0, 0);
	local.Show(FALSE);
	EXPECT_TRUE(placement.Visible());
	EXPECT_EQ(61, placement.Extent(DOCKSIDE_TOP));
	EXPECT_FALSE(type->Outline().Visible());
	EXPECT_EQ(DOCKSIDE_TOP, type->Outline().DockSide());
	EXPECT_EQ(50, type->Outline().LeftWidth());
	EXPECT_EQ(90, type->Outline().TopHeight());
	EXPECT_EQ(52, type->Outline().RightWidth());
	EXPECT_EQ(63, type->Outline().BottomHeight());
}

TEST(CTypeMarkdown, FreshDefaultsRecognizeMarkdownAndConfigureHighlighting)
{
	STypeConfig type{};
	CType_Markdown().InitTypeConfig(17, type);

	EXPECT_THAT(type.Name(), StrEq(L"Markdown"));
	EXPECT_THAT(type.Extensions(), StrEq(L"md,markdown,mdown,mkd"));
	EXPECT_TRUE(CDocTypeManager::IsFileNameMatch(type.Extensions(), L"README.md"));
	EXPECT_TRUE(CDocTypeManager::IsFileNameMatch(type.Extensions(), L"README.markdown"));
	EXPECT_FALSE(CDocTypeManager::IsFileNameMatch(type.Extensions(), L"README.txt"));
	EXPECT_EQ(OUTLINE_TEXT, type.Outline().DefaultParser());
	EXPECT_THAT(type.Syntax().BlockComments()[0].getBlockCommentFrom(), StrEq(L"<!--"));
	EXPECT_THAT(type.Syntax().BlockComments()[0].getBlockCommentTo(), StrEq(L"-->"));
	EXPECT_TRUE(type.Syntax().UsesRegexKeywords());
	EXPECT_TRUE(type.Syntax().Colors()[COLORIDX_KEYWORD1].Font().Bold());

	const std::array expected = {
		L"m/^[ \\t]{0,3}#{1,6}(?=[ \\t]|$).*/k",
		L"m/^[ \\t]*(```|~~~)[^`~\\r\\n]*/k",
		L"/`[^`\\r\\n]+`/k",
		L"/(?<=\\]\\()(?:<)?[^)\\s>]+/k",
		L"/(\\*\\*|__)(?=\\S)(?:.*?\\S)\\1/k",
		L"/(\\*|_)(?=\\S)(?:[^*\\r\\n]*?\\S)\\1/k",
		L"m/^[ \\t]*(?:[-+*]|\\d+[.)])(?=[ \\t])/k",
	};
	const wchar_t* regex = type.Syntax().RegexPatterns();
	for( size_t i = 0; i < std::size(expected); ++i ){
		EXPECT_THAT(regex, StrEq(expected[i]));
		EXPECT_TRUE(CRegexKeyword::RegexKeyCheckSyntax(regex));
		regex += wcslen(regex) + 1;
	}
	EXPECT_EQ(L'\0', regex[0]);

	EXPECT_EQ(COLORIDX_KEYWORD1, type.Syntax().RegexStyles()[0].ColorIndex());
	EXPECT_EQ(COLORIDX_WSTRING, type.Syntax().RegexStyles()[1].ColorIndex());
	EXPECT_EQ(COLORIDX_WSTRING, type.Syntax().RegexStyles()[2].ColorIndex());
	EXPECT_EQ(COLORIDX_URL, type.Syntax().RegexStyles()[3].ColorIndex());
	EXPECT_EQ(COLORIDX_KEYWORD2, type.Syntax().RegexStyles()[4].ColorIndex());
	EXPECT_EQ(COLORIDX_KEYWORD2, type.Syntax().RegexStyles()[5].ColorIndex());
	EXPECT_EQ(COLORIDX_KEYWORD2, type.Syntax().RegexStyles()[6].ColorIndex());

	CRegexKeyword regexKeyword(L"bregonig.dll");
	ASSERT_TRUE(regexKeyword.RegexKeySetTypes(&type));
	struct RegexCase {
		constexpr RegexCase(const wchar_t* text, int offset, EColorIndexType expectedColor) noexcept
			: line(text), position(offset), color(expectedColor) {}

		const wchar_t* const line;
		const int position;
		const EColorIndexType color;
	};
	const std::array regexCases = {
		RegexCase{ L"## Heading", 0, COLORIDX_KEYWORD1 },
		RegexCase{ L"```cpp", 0, COLORIDX_WSTRING },
		RegexCase{ L"Use `code`", 4, COLORIDX_WSTRING },
		RegexCase{ L"[guide](guide.md)", 8, COLORIDX_URL },
		RegexCase{ L"**bold**", 0, COLORIDX_KEYWORD2 },
		RegexCase{ L"*italic*", 0, COLORIDX_KEYWORD2 },
		RegexCase{ L"- item", 0, COLORIDX_KEYWORD2 },
	};
	for( const auto& test : regexCases ){
		ASSERT_TRUE(regexKeyword.RegexKeyLineStart());
		const CStringRef line{ test.line, wcslen(test.line) };
		int matchLength = 0;
		int matchColor = COLORIDX_DEFAULT;
		EXPECT_TRUE(regexKeyword.RegexIsKeyword(line, test.position, &matchLength, &matchColor));
		EXPECT_GT(matchLength, 0);
		EXPECT_EQ(test.color, matchColor);
	}
}

TEST(CDocTypeSetting, ColorAndDictionaryRecordsReadLegacyFieldOffsets)
{
	// The mapping stores Win32 values, not C++ pointers or string objects.
	// Decode fixed offsets independently of the current field declarations.
	static_assert(sizeof(ColorInfo) == 144 && alignof(ColorInfo) == 4);
	static_assert(sizeof(KeyHelpInfo) == 622 && alignof(KeyHelpInfo) == 2);
	static_assert(std::is_trivially_copyable_v<ColorInfo> && std::is_copy_assignable_v<ColorInfo>);
	static_assert(std::is_trivially_copyable_v<KeyHelpInfo> && std::is_copy_assignable_v<KeyHelpInfo>);
	const auto put = [](auto& bytes, size_t offset, const auto& value) {
		std::memcpy(bytes.data() + offset, &value, sizeof(value));
	};
	std::array<std::byte, 144> color{};
	put(color, 4, RGB(11, 22, 33));
	put(color, 8, RGB(44, 55, 66));
	put(color, 12, static_cast<int>(COLORIDX_COMMENT));
	put(color, 16, L"コメント");
	for (unsigned index = 0; index < 3; ++index) {
		put(color, 0, index == 0);
		put(color, 1, index == 1);
		put(color, 2, index == 2);
		const auto entry = std::bit_cast<ColorInfo>(color);
		EXPECT_EQ(index == 0, entry.Visible());
		EXPECT_EQ(index == 1, entry.Font().Bold());
		EXPECT_EQ(index == 2, entry.Font().Underline());
		EXPECT_EQ(RGB(11, 22, 33), entry.Colors().Text());
		EXPECT_EQ(RGB(44, 55, 66), entry.Colors().Background());
		EXPECT_EQ(COLORIDX_COMMENT, entry.ColorIndex());
		EXPECT_STREQ(L"コメント", entry.Name());
	}

	std::array<std::byte, 622> dictionary{};
	put(dictionary, 0, true);
	put(dictionary, 2, L"辞書");
	put(dictionary, 102, L"dict\\entries.dic");
	const auto entry = std::bit_cast<KeyHelpInfo>(dictionary);
	EXPECT_TRUE(entry.Enabled());
	EXPECT_STREQ(L"辞書", entry.Description());
	EXPECT_STREQ(L"dict\\entries.dic", entry.Path().c_str());
}

TEST(CDocTypeSetting, StyleChangesPreserveSlotIdentityAndOtherChannels)
{
	ColorInfo first{}, second{};
	GetDefaultColorInfo(&first, COLORIDX_KEYWORD1);
	GetDefaultColorInfo(&second, COLORIDX_KEYWORD2);
	const std::wstring firstName(first.Name()), secondName(second.Name());
	first.ApplyStyle({ false, {true, false}, {RGB(1, 2, 3), RGB(4, 5, 6)} });
	second.ApplyStyle({ true, {false, true}, {RGB(7, 8, 9), RGB(10, 11, 12)} });
	first.SwapStyle(second);
	EXPECT_EQ(COLORIDX_KEYWORD1, first.ColorIndex());
	EXPECT_EQ(COLORIDX_KEYWORD2, second.ColorIndex());
	EXPECT_EQ(firstName, first.Name());
	EXPECT_EQ(secondName, second.Name());
	EXPECT_TRUE(first.Visible());
	EXPECT_FALSE(second.Visible());
	EXPECT_EQ((SFontAttr{false, true}), first.Font());
	EXPECT_EQ((SFontAttr{true, false}), second.Font());
	EXPECT_EQ((SColorAttr{RGB(7, 8, 9), RGB(10, 11, 12)}), first.Colors());
	EXPECT_EQ((SColorAttr{RGB(1, 2, 3), RGB(4, 5, 6)}), second.Colors());
	first.SetColor(SColorAttr::Channel::Text, RGB(20, 21, 22));
	second.SetColor(SColorAttr::Channel::Background, RGB(30, 31, 32));
	EXPECT_EQ((SColorAttr{RGB(20, 21, 22), RGB(10, 11, 12)}), first.Colors());
	EXPECT_EQ((SColorAttr{RGB(1, 2, 3), RGB(30, 31, 32)}), second.Colors());
	first.SetBold(true);
	second.SetUnderline(true);
	EXPECT_EQ((SFontAttr{true, true}), first.Font());
	EXPECT_EQ((SFontAttr{true, true}), second.Font());
}

TEST(CDocTypeSetting, NewProfilesUseWorkbenchDarkEditorColors)
{
	ColorInfo text{};
	GetDefaultColorInfo(&text, COLORIDX_TEXT);
	EXPECT_EQ(RGB(212, 212, 212), text.Colors().Text());
	EXPECT_EQ(RGB(30, 30, 30), text.Colors().Background());

	ColorInfo ruler{};
	GetDefaultColorInfo(&ruler, COLORIDX_RULER);
	EXPECT_EQ(RGB(133, 133, 133), ruler.Colors().Text());
	EXPECT_EQ(RGB(37, 37, 38), ruler.Colors().Background());

	ColorInfo comment{};
	GetDefaultColorInfo(&comment, COLORIDX_COMMENT);
	EXPECT_EQ(RGB(106, 153, 85), comment.Colors().Text());
	EXPECT_EQ(RGB(30, 30, 30), comment.Colors().Background());
}

TEST(CDocTypeManager, ConvertTypesExtToDlgExtNullptr1)
{
	const std::wstring expected = { L"" };
	std::wstring actual = CDocTypeManager::ConvertTypesExtToDlgExt(nullptr, nullptr);
	EXPECT_EQ(expected, actual);
}

TEST(CDocTypeManager, ConvertTypesExtToDlgExtNullptr2)
{
	const std::wstring expected = { L"" };
	std::wstring actual = CDocTypeManager::ConvertTypesExtToDlgExt(nullptr, L".txt");
	EXPECT_EQ(expected, actual);
}

TEST(CDocTypeManager, ConvertTypesExtToDlgExtOnce)
{
	const std::wstring expected = { L"*.txt;*.cpp" };
	std::wstring actual = CDocTypeManager::ConvertTypesExtToDlgExt(L"cpp", L".txt");
	EXPECT_EQ(expected, actual);
}

TEST(CDocTypeManager, ConvertTypesExtToDlgExtTwo)
{
	const std::wstring expected = { L"*.txt;*.cpp;*.h" };
	std::wstring actual = CDocTypeManager::ConvertTypesExtToDlgExt(L"cpp;h", L".txt");
	EXPECT_EQ(expected, actual);
}

TEST(CDocTypeManager, ConvertTypesExtToDlgExtThree)
{
	const std::wstring expected = { L"*.txt;*.cpp;*.h;*.hpp" };
	std::wstring actual = CDocTypeManager::ConvertTypesExtToDlgExt(L"cpp;h;hpp", L".txt");
	EXPECT_EQ(expected, actual);
}

TEST(CDocTypeManager, ConvertTypesExtToDlgExtAppendPeriod)
{
	const std::wstring expected = { L"*.txt;*.cpp;*.h" };
	std::wstring actual = CDocTypeManager::ConvertTypesExtToDlgExt(L".cpp;.h", L".txt");
	EXPECT_EQ(expected, actual);
}

TEST(CDocTypeManager, ConvertTypesExtToDlgExtSeparatorSpace)
{
	const std::wstring expected = { L"*.txt;*.cpp;*.h" };
	std::wstring actual = CDocTypeManager::ConvertTypesExtToDlgExt(L"cpp h", L".txt");
	EXPECT_EQ(expected, actual);
}

TEST(CDocTypeManager, ConvertTypesExtToDlgExtSeparatorComma)
{
	const std::wstring expected = { L"*.txt;*.cpp;*.h" } ;
	std::wstring actual = CDocTypeManager::ConvertTypesExtToDlgExt(L"cpp,h", L".txt");
	EXPECT_EQ(expected, actual);
}

TEST(CDocTypeManager, ConvertTypesExtToDlgExtTopNullptr)
{
	const std::wstring expected = { L"*.cpp;*.h" };
	std::wstring actual = CDocTypeManager::ConvertTypesExtToDlgExt(L"cpp,h", nullptr);
	EXPECT_EQ(expected, actual);
}

TEST(CDocTypeManager, ConvertTypesExtToDlgExtMerge)
{
	const std::wstring expected = { L"*.txt;*.cpp;*.h" };
	std::wstring actual = CDocTypeManager::ConvertTypesExtToDlgExt(L"txt,cpp,h", L".txt");
	EXPECT_EQ(expected, actual);
}

TEST(CDocTypeManager, ConvertTypesExtToDlgExtMerge2)
{
	const std::wstring expected = { L"*.txt;*.cpp;*.h" };
	std::wstring actual = CDocTypeManager::ConvertTypesExtToDlgExt(L"cpp,h,txt", L".txt");
	EXPECT_EQ(expected, actual);
}

TEST(CDocTypeManager, ConvertTypesExtToDlgExtExts64)
{
	const std::wstring expected = { L"*.txt;*.a;*.b;*.c;*.d;*.e;*.f;*.g;*.h;*.i;*.j;*.k;*.l;*.m;*.n;*.o;*.p;*.q;*.r;*.s;*.t;*.u;*.v;*.w;*.x;*.y;*.z;*.1;*.2;*.3;*.4;*.5;*.6" };
	std::wstring actual = CDocTypeManager::ConvertTypesExtToDlgExt(L"a,b,c,d,e,f,g,h,i,j,k,l,m,n,o,p,q,r,s,t,u,v,w,x,y,z,1,2,3,4,5,6", L".txt");
	EXPECT_EQ(expected, actual);
}

TEST(CDocTypeManager, ConvertTypesExtToDlgExtExts64LongFileExt)
{
	const std::wstring expected = { L"*.extension_260_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long;*.a;*.b;*.c;*.d;*.e;*.f;*.g;*.h;*.i;*.j;*.k;*.l;*.m;*.n;*.o;*.p;*.q;*.r;*.s;*.t;*.u;*.v;*.w;*.x;*.y;*.z;*.1;*.2;*.3;*.4;*.5;*.6" };
	std::wstring actual = CDocTypeManager::ConvertTypesExtToDlgExt(L"a,b,c,d,e,f,g,h,i,j,k,l,m,n,o,p,q,r,s,t,u,v,w,x,y,z,1,2,3,4,5,6", L".extension_260_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long_long");
	EXPECT_EQ(expected, actual);
}
