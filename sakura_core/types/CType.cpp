/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "CType.h"
#include "view/colors/EColorIndexType.h"
#include "env/CDocTypeManager.h"
#include "env/CShareData.h"
#include "env/DLLSHAREDATA.h"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include "config/app_constants.h"

#include <algorithm>
#include <stdexcept>

void STypeConfig::SetKeywordSets(const std::array<int, MAX_KEYWORDSET_PER_TYPE>& indices) noexcept
{
	std::copy(indices.begin(), indices.end(), m_nKeyWordSetIdx);
}

void STypeConfig::ReplaceColor(SColorAttr::Channel channel, COLORREF before, COLORREF after) noexcept
{
	static_assert(COLORIDX_LAST <= std::extent_v<decltype(m_ColorInfoArr)>);
	for (int index = 0; index < COLORIDX_LAST; ++index) {
		auto& info = m_ColorInfoArr[index];
		if (info.Colors().Value(channel) == before) info.SetColor(channel, after);
	}
}

void STypeConfig::ConfigurePrintLayout(const PrintLayout& layout)
{
	m_nMaxLineKetas = layout.columns;
	m_nTabSpace = layout.tabWidth;
	m_nTsvMode = layout.tsvMode;
	m_bWordWrap = layout.wordWrap;
	m_bKinsokuHead = layout.avoidLineStart;
	m_bKinsokuTail = layout.avoidLineEnd;
	m_bKinsokuRet = layout.hangNewline;
	m_bKinsokuKuto = layout.hangPunctuation;

	for (int slot = 0; slot < 3; ++slot) m_cLineComment.CopyTo(slot, L"", -1);
	for (auto& rule : m_cBlockComments) rule.SetBlockCommentRule(L"", L"");
	m_nStringType = 0;
	SetColorEnabled(COLORIDX_COMMENT, false);
	SetColorEnabled(COLORIDX_SSTRING, false);
	SetColorEnabled(COLORIDX_WSTRING, false);
}

OutlineDockEditor::OutlineDockEditor(STypeConfig& type) noexcept
	: m_visible(type.m_bOutlineDockDisp), m_side(type.m_eOutlineDockSide),
	  m_left(type.m_cxOutlineDockLeft), m_top(type.m_cyOutlineDockTop),
	  m_right(type.m_cxOutlineDockRight), m_bottom(type.m_cyOutlineDockBottom)
{
}

OutlineDockEditor::OutlineDockEditor(CommonSetting_OutLine& settings) noexcept
	: m_visible(settings.m_bOutlineDockDisp), m_side(settings.m_eOutlineDockSide),
	  m_left(settings.m_cxOutlineDockLeft), m_top(settings.m_cyOutlineDockTop),
	  m_right(settings.m_cxOutlineDockRight), m_bottom(settings.m_cyOutlineDockBottom)
{
}

int OutlineDockEditor::Extent(EDockSide side) const noexcept
{
	switch (side) {
	case DOCKSIDE_LEFT: return m_left;
	case DOCKSIDE_TOP: return m_top;
	case DOCKSIDE_RIGHT: return m_right;
	case DOCKSIDE_BOTTOM: return m_bottom;
	default: return 0;
	}
}

void OutlineDockEditor::Resize(EDockSide side, int width, int height) noexcept
{
	switch (side) {
	case DOCKSIDE_LEFT: m_left = width; break;
	case DOCKSIDE_TOP: m_top = height; break;
	case DOCKSIDE_RIGHT: m_right = width; break;
	case DOCKSIDE_BOTTOM: m_bottom = height; break;
	default: break;
	}
}

void OutlineDockEditor::CopyFrom(const OutlineDockEditor& source) noexcept
{
	Place(source.Visible(), source.Side());
	m_left = source.m_left;
	m_top = source.m_top;
	m_right = source.m_right;
	m_bottom = source.m_bottom;
}

bool STypeConfig::InitializeRegexKeywords(std::initializer_list<RegexDefinition> rules) noexcept
{
	if (rules.size() > std::size(m_RegexKeywordArr)) return false;
	std::size_t remaining = std::size(m_RegexKeywordList) - 1; // final NUL
	for (const auto& rule : rules) {
		const auto pattern = rule.second;
		if (pattern.empty() || pattern.size() >= remaining || pattern.find(L'\0') != std::wstring_view::npos) return false;
		remaining -= pattern.size() + 1;
	}
	auto* cursor = m_RegexKeywordList;
	std::size_t slot = 0;
	for (const auto& [color, pattern] : rules) {
		m_RegexKeywordArr[slot++] = RegexKeywordInfo(color);
		cursor = std::copy(pattern.begin(), pattern.end(), cursor);
		*cursor++ = L'\0';
	}
	*cursor = L'\0';
	m_bUseRegexKeyword = rules.size() != 0;
	return true;
}

void STypeConfig::SetColorEnabled(std::size_t index, bool enabled) noexcept
{
	if (index < std::size(m_ColorInfoArr)) m_ColorInfoArr[index].SetVisible(enabled);
}

void CType::LanguageDefaults::Identify(const WCHAR* name, const WCHAR* extensions)
{
	m_type.SetName(name);
	m_type.SetExtensions(extensions);
}

void CType::LanguageDefaults::LineComment(int slot, const WCHAR* delimiter, int column)
{
	m_type.m_cLineComment.CopyTo(slot, delimiter, column);
}

void CType::LanguageDefaults::BlockComment(std::size_t slot, const WCHAR* from, const WCHAR* to)
{
	if (slot >= std::size(m_type.m_cBlockComments)) throw std::out_of_range("block comment slot");
	m_type.m_cBlockComments[slot].SetBlockCommentRule(from, to);
}

void CType::LanguageDefaults::KeywordSet(std::size_t slot, int set)
{
	if (slot >= std::size(m_type.m_nKeyWordSetIdx)) throw std::out_of_range("keyword set slot");
	m_type.m_nKeyWordSetIdx[slot] = set;
}

void CType::LanguageDefaults::BoldColor(std::size_t index)
{
	if (index >= std::size(m_type.m_ColorInfoArr)) throw std::out_of_range("syntax color");
	m_type.m_ColorInfoArr[index].SetBold(true);
}

void CType::LanguageDefaults::RegexKeywords(std::initializer_list<STypeConfig::RegexDefinition> rules)
{
	if (!m_type.InitializeRegexKeywords(rules)) throw std::length_error("invalid built-in regex keyword list");
}

void CType::LanguageDefaults::IndentationCharacters(const WCHAR* characters)
{
	::wcscpy_s(m_type.m_szIndentChars, characters);
}

void CType::LanguageDefaults::VerticalGuides(std::initializer_list<CKetaXInt> columns)
{
	if (columns.size() > std::size(m_type.m_nVertLineIdx)) throw std::length_error("too many vertical guides");
	std::copy(columns.begin(), columns.end(), std::begin(m_type.m_nVertLineIdx));
}

void CType::LanguageDefaults::PlainTextWrapping(const WCHAR* head, const WCHAR* tail)
{
	m_type.m_bKinsokuHead = false;
	m_type.m_bKinsokuTail = false;
	m_type.m_bKinsokuRet = false;
	m_type.m_bKinsokuKuto = false;
	::wcscpy_s(m_type.m_szKinsokuHead, head);
	::wcscpy_s(m_type.m_szKinsokuTail, tail);
}

void STypeConfigMini::UpdateFrom(const STypeConfig& type) noexcept
{
	::wcscpy_s(m_szTypeName, type.Name());
	::wcscpy_s(m_szTypeExts, type.Extensions());
	m_encoding = type.Encoding();
	m_id = type.Id();
}

void STypeConfigMini::SetLocalizedName(const WCHAR (&name)[MAX_TYPES_NAME]) noexcept
{
	::wcscpy_s(m_szTypeName, name);
}

void STypeConfigMini::Retire() noexcept
{
	// Removing a slot invalidates its identity and associations. The encoding
	// remains untouched until the next full update, as in the legacy mapping.
	m_szTypeName[0] = L'\0';
	m_szTypeExts[0] = L'\0';
	m_id = 0;
}

bool STypeConfigMini::HasSameAssociation(const STypeConfigMini& other) const noexcept
{
	return m_id == other.m_id && ::wcscmp(m_szTypeExts, other.m_szTypeExts) == 0;
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                          CType                              //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
void CType::InitTypeConfig(int nIdx, STypeConfig& type)
{
	// Keep the mapping's zero-initialized backing storage. Function-local
	// initialization serializes construction and retries only on failure.
	static STypeConfig storage;
	static const STypeConfig& defaults = InitializeDefaults(storage);
	type = defaults;
	type.SetIdentity(nIdx, nIdx);

	//個別設定
	InitTypeConfigImp(LanguageDefaults(type));
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                        CShareData                           //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

/*!	@brief 共有メモリ初期化/タイプ別設定

	タイプ別設定の初期化処理

	@date 2005.01.30 genta CShareData::Init()から分離．
*/
void CShareData::InitTypeConfigs(DLLSHAREDATA* pShareData, TypeSettings& types )
{
	const std::unique_ptr<CType> table[] = {
		std::make_unique<CType_Basis>(),	//基本
		std::make_unique<CType_Text>(),	//テキスト
		std::make_unique<CType_Cpp>(),	//C/C++
		std::make_unique<CType_Html>(),	//HTML
		std::make_unique<CType_Sql>(),	//PL/SQL
		std::make_unique<CType_Cobol>(),	//COBOL
		std::make_unique<CType_Java>(),	//Java
		std::make_unique<CType_Asm>(),	//アセンブラ
		std::make_unique<CType_Awk>(),	//awk
		std::make_unique<CType_Dos>(),	//MS-DOSバッチファイル
		std::make_unique<CType_Pascal>(),	//Pascal
		std::make_unique<CType_Tex>(),	//TeX
		std::make_unique<CType_Perl>(),	//Perl
		std::make_unique<CType_Python>(),	//Python
		std::make_unique<CType_Vb>(),		//Visual Basic
		std::make_unique<CType_Rich>(),	//リッチテキスト
		std::make_unique<CType_Ini>(),	//設定ファイル
		// Keep this last so adding Markdown does not change the persistent IDs of
		// users' existing document types.
		std::make_unique<CType_Markdown>(),	//Markdown
	};
	types.clear();
	constexpr int typeCount = static_cast<int>(std::size(table));
	static_assert(0 < typeCount && typeCount <= MAX_TYPES);
	for (int i = 0; i < typeCount; ++i) {
		auto type = std::make_unique_for_overwrite<STypeConfig>();
		table[i]->InitTypeConfig(i, *type);
		pShareData->TypeSummaries()[i].UpdateFrom(*type);
		types.push_back(std::move(type));
	}
	pShareData->BaseType() = *types[0];
	legacy::shareddata::OpenSharedDataCapabilities(*pShareData).SettingsWriter().SetTypeCount(static_cast<int>(types.size()));
}

/*!	@brief 共有メモリ初期化/強調キーワード

	強調キーワード関連の初期化処理

	@date 2005.01.30 genta CShareData::Init()から分離．
		キーワード定義を関数の外に出し，登録をマクロ化して簡潔に．
*/
void CShareData::InitKeyword(DLLSHAREDATA* pShareData)
{
	/* 強調キーワードのテストデータ */
	pShareData->EditCommonSettings().m_sSpecialKeyword.m_CKeyWordSetMgr.m_nCurrentKeyWordSetIdx = 0;

	int nSetCount = -1;

#define PopulateKeyword(name,case_sensitive,aryname) \
	extern const wchar_t* g_ppszKeywords##aryname[]; \
	extern int g_nKeywords##aryname; \
	pShareData->EditCommonSettings().m_sSpecialKeyword.m_CKeyWordSetMgr.AddKeyWordSet( (name), (case_sensitive) );	\
	pShareData->EditCommonSettings().m_sSpecialKeyword.m_CKeyWordSetMgr.SetKeyWordArr( ++nSetCount, g_nKeywords##aryname, g_ppszKeywords##aryname );
	
	PopulateKeyword( L"C/C++",			true,	CPP );			/* セット 0の追加 */
	PopulateKeyword( L"HTML",			false,	HTML );			/* セット 1の追加 */
	PopulateKeyword( L"PL/SQL",			false,	PLSQL );		/* セット 2の追加 */
	PopulateKeyword( L"COBOL",			true,	COBOL );		/* セット 3の追加 */
	PopulateKeyword( L"Java",			true,	JAVA );			/* セット 4の追加 */
	PopulateKeyword( L"CORBA IDL",		true,	CORBA_IDL );	/* セット 5の追加 */
	PopulateKeyword( L"AWK",			true,	AWK );			/* セット 6の追加 */
	PopulateKeyword( L"MS-DOS batch",	false,	BAT );			/* セット 7の追加 */	//Oct. 31, 2000 JEPRO 'バッチファイル'→'batch' に短縮
	PopulateKeyword( L"Pascal",			false,	PASCAL );		/* セット 8の追加 */	//Nov. 5, 2000 JEPRO 大・小文字の区別を'しない'に変更
	PopulateKeyword( L"TeX",			true,	TEX );			/* セット 9の追加 */	//Sept. 2, 2000 jepro Tex →TeX に修正 Bool値は大・小文字の区別
	PopulateKeyword( L"TeX2",			true,	TEX2 );			/* セット10の追加 */	//Jan. 19, 2001 JEPRO 追加
	PopulateKeyword( L"Perl",			true,	PERL );			/* セット11の追加 */
	PopulateKeyword( L"Perl2",			true,	PERL2 );		/* セット12の追加 */	//Jul. 10, 2001 JEPRO Perlから変数を分離・独立
	PopulateKeyword( L"Visual Basic",	false,	VB );			/* セット13の追加 */	//Jul. 10, 2001 JEPRO
	PopulateKeyword( L"Visual Basic2",	false,	VB2 );			/* セット14の追加 */	//Jul. 10, 2001 JEPRO
	PopulateKeyword( L"Rich Text",		true,	RTF );			/* セット15の追加 */	//Jul. 10, 2001 JEPRO
	PopulateKeyword( L"Python",			true,	Python);		/* セット16の追加 */

#undef PopulateKeyword
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                        デフォルト                           //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

const STypeConfig& CType::InitializeDefaults(STypeConfig& storage)
{
	auto* pType = &storage;
//キーワード：デフォルトカラー設定
/************************/
/* タイプ別設定の規定値 */
/************************/

	pType->m_nTextWrapMethod = WRAP_NO_TEXT_WRAP;	// テキストの折り返し方法		// 2008.05.30 nasukoji
	pType->m_nMaxLineKetas = CKetaXInt(MAXLINEKETAS);	/* 折り返し桁数 */
	pType->m_nColumnSpace = 0;					/* 文字と文字の隙間 */
	pType->m_nLineSpace = 1;					/* 行間のすきま */
	pType->m_nTabSpace = CKetaXInt(4);					/* TABの文字数 */
	pType->m_nTsvMode = 0;						/* TSVモード */
	for( int i = 0; i < MAX_KEYWORDSET_PER_TYPE; i++ ){
		pType->m_nKeyWordSetIdx[i] = -1;
	}
	wcscpy( pType->m_szTabViewString, _EDITL("^       ") );	/* TAB表示文字列 */
	pType->m_bTabArrow = TABARROW_STRING;	/* タブ矢印表示 */	// 2001.12.03 hor	// default on 2013/4/11 Uchi
	pType->m_bInsSpace = false;				/* スペースの挿入 */	// 2001.12.03 hor
	
	//@@@ 2002.09.22 YAZAKI 以下、m_cLineCommentとm_cBlockCommentsを使うように修正
	pType->m_cLineComment.CopyTo(0, L"", -1);	/* 行コメントデリミタ */
	pType->m_cLineComment.CopyTo(1, L"", -1);	/* 行コメントデリミタ2 */
	pType->m_cLineComment.CopyTo(2, L"", -1);	/* 行コメントデリミタ3 */	//Jun. 01, 2001 JEPRO 追加
	pType->m_cBlockComments[0].SetBlockCommentRule(L"", L"");	/* ブロックコメントデリミタ */
	pType->m_cBlockComments[1].SetBlockCommentRule(L"", L"");	/* ブロックコメントデリミタ2 */

	pType->SetStringRules(STRING_LITERAL_CPP, false, false, HEREDOC_PHP);
	pType->m_szIndentChars[0] = L'\0';		/* その他のインデント対象文字 */

	pType->m_nColorInfoArrNum = COLORIDX_LAST;

	// 2001/06/14 Start by asa-o
	pType->m_szHokanFile[0] = L'\0';		/* 入力補完 単語ファイル */
	// 2001/06/14 End

	pType->SetCompletionMethod(0);

	// 2001/06/19 asa-o
	pType->m_bHokanLoHiCase = false;			// 入力補完機能：英大文字小文字を同一視する

	//	2003.06.23 Moca ファイル内からの入力補完機能
	pType->m_bUseHokanByFile = true;			//! 入力補完 開いているファイル内から候補を探す
	pType->m_bUseHokanByKeyword = false;			// 強調キーワードから入力補完

	// 文字コード設定
	pType->SetEncoding({ false, CODE_UTF8, EEolType::cr_and_lf, false });

	//@@@2002.2.4 YAZAKI
	pType->m_szExtHelp[0] = L'\0';
	pType->m_szExtHtmlHelp[0] = L'\0';
	pType->m_bHtmlHelpIsSingle = true;

	pType->m_bAutoIndent = true;			/* オートインデント */
	pType->m_bAutoIndent_ZENSPACE = true;	/* 日本語空白もインデント */
	pType->m_bRTrimPrevLine = false;		// 2005.10.11 ryoji 改行時に末尾の空白を削除

	pType->m_nIndentLayout = 0;	/* 折り返しは2行目以降を字下げ表示 */

	static_assert( COLORIDX_LAST <= _countof(pType->m_ColorInfoArr) );
	const int colorCount = GetDefaultColorInfoCount();
	for (int i = 0; i < colorCount; ++i) {
		GetDefaultColorInfo(&pType->m_ColorInfoArr[i], i);
	}
	pType->m_szBackImgPath[0] = '\0';
	pType->m_backImgPos = BGIMAGE_TOP_LEFT;
	pType->m_backImgRepeatX = true;
	pType->m_backImgRepeatY = true;
	pType->m_backImgScrollX = true;
	pType->m_backImgScrollY = true;
	{
		POINT pt ={0,0};
		pType->m_backImgPosOffset = pt;
	}
	pType->m_backImgOpacity = 0xFF;
	pType->m_bLineNumIsCRLF = true;					// 行番号の表示 false=折り返し単位／true=改行単位
	pType->m_nLineTermType = 1;						// 行番号区切り 0=なし 1=縦線 2=任意
	pType->m_cLineTermChar = L':';					// 行番号区切り文字
	pType->m_bWordWrap = false;						// 英文ワードラップをする
	pType->m_nCurrentPrintSetting = 0;				// 現在選択している印刷設定
	pType->m_bOutlineDockDisp = false;				// アウトライン解析表示の有無
	pType->m_eOutlineDockSide = DOCKSIDE_FLOAT;		// アウトライン解析ドッキング配置
	pType->m_cxOutlineDockLeft = 0;					// アウトラインの左ドッキング幅
	pType->m_cyOutlineDockTop = 0;					// アウトラインの上ドッキング高
	pType->m_cxOutlineDockRight = 0;				// アウトラインの右ドッキング幅
	pType->m_cyOutlineDockBottom = 0;				// アウトラインの下ドッキング高
	pType->m_eDefaultOutline = OUTLINE_TEXT;		/* アウトライン解析方法 */
	pType->m_nOutlineSortCol = 0;					/* アウトライン解析ソート列番号 */
	pType->m_bOutlineSortDesc = false;				// アウトライン解析ソート降順
	pType->m_nOutlineSortType = 0;					/* アウトライン解析ソート基準 */
	pType->m_sFileTree.ResetItems();
	pType->m_eSmartIndent = SMARTINDENT_NONE;		/* スマートインデント種別 */
	pType->m_bIndentCppStringIgnore = true;
	pType->m_bIndentCppCommentIgnore = true;
	pType->m_bIndentCppUndoSep = false;
	pType->m_bDetectIndentationStyleOnFileLoad = true;
	pType->m_nImeState = IME_CMODE_NOCONVERSION;	/* IME入力 */

	pType->m_szOutlineRuleFilename[0] = L'\0';		//Dec. 4, 2000 MIK
	pType->m_bKinsokuHead = false;					// 行頭禁則				//@@@ 2002.04.08 MIK
	pType->m_bKinsokuTail = false;					// 行末禁則				//@@@ 2002.04.08 MIK
	pType->m_bKinsokuRet  = false;					// 改行文字をぶら下げる	//@@@ 2002.04.13 MIK
	pType->m_bKinsokuKuto = false;					// 句読点をぶら下げる	//@@@ 2002.04.17 MIK
	pType->m_szKinsokuHead[0] = L'\0';				// 行頭禁則				//@@@ 2002.04.08 MIK
	pType->m_szKinsokuTail[0] = L'\0';				// 行末禁則				//@@@ 2002.04.08 MIK
	wcscpy( pType->m_szKinsokuKuto, L"、。，．､｡,." );	// 句読点ぶら下げ文字	// 2009.08.07 ryoji

	pType->m_bUseDocumentIcon = false;				// 文書に関連づけられたアイコンを使う

//@@@ 2001.11.17 add start MIK
	for(int i = 0; i < int(std::size(pType->m_RegexKeywordArr)); i++)
	{
		pType->m_RegexKeywordArr[i] = RegexKeywordInfo(COLORIDX_REGEX1);
	}
	pType->m_RegexKeywordList[0] = L'\0';
	pType->m_bUseRegexKeyword = false;
//@@@ 2001.11.17 add end MIK
	pType->m_nRegexKeyMagicNumber = 0;

//@@@ 2006.04.10 fon ADD-start
	for(auto& dictionary : pType->m_KeyHelpArr) dictionary.Configure(false, L"", L"");
	pType->m_bUseKeyWordHelp = false;		// 辞書選択機能の使用可否
	pType->m_nKeyHelpNum = 0;				// 登録辞書数
	pType->m_bUseKeyHelpAllSearch = false;	// ヒットした次の辞書も検索(&A)
	pType->m_bUseKeyHelpKeyDisp = false;	// 1行目にキーワードも表示する(&W)
	pType->m_bUseKeyHelpPrefix = false;		// 選択範囲で前方一致検索(&P)
	pType->m_eKeyHelpRMenuShowType = KEYHELP_RMENU_TOP;
//@@@ 2006.04.10 fon ADD-end

	// 2005.11.08 Moca 指定位置縦線の設定
	for(int i = 0; i < MAX_VERTLINES; i++ ){
		pType->m_nVertLineIdx[i] = CKetaXInt(0);
	}
	pType->m_nNoteLineOffset = 0;

	//  保存時に改行コードの混在を警告する	2013/4/14 Uchi
	pType->m_bChkEnterAtEnd = true;

	pType->m_bUseTypeFont = false;			//!< タイプ別フォントの使用

	pType->m_nLineNumWidth = LINENUMWIDTH_MIN;	//!< 行番号最小桁数 2014.08.02 katze
	return storage;
}
