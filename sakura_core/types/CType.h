/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CTYPE_B057F55F_C082_47DB_9CB4_E8B1BBA5BF77_H_
#define SAKURA_CTYPE_B057F55F_C082_47DB_9CB4_E8B1BBA5BF77_H_
#pragma once

#include <array>
#include <initializer_list>
#include <string_view>
#include <type_traits>
#include <utility>

#include "basis/CEol.h"
#include "env/CommonSetting.h"
#include "doc/CDocTypeSetting.h"
#include "doc/CLineComment.h"
#include "doc/CBlockComment.h"
#include "charset/charset.h"  // ECodeType
#include "env/CRegexKeyword.h"	// RegexKeywordInfo
#include "charset/charcode.h"

//! タブ表示方法
enum ETabArrow {
	TABARROW_STRING = 0,	//!< 文字指定
	TABARROW_SHORT,			//!< 短い矢印
	TABARROW_LONG,			//!< 長い矢印
};

//! アウトライン解析の種類
enum EOutlineType{
	OUTLINE_C,
	OUTLINE_C_CPP,		// C/C++自動認識
	OUTLINE_PLSQL,
	OUTLINE_TEXT,
	OUTLINE_JAVA,
	OUTLINE_COBOL,
	OUTLINE_ASM,
	OUTLINE_PERL,		//	Sep. 8, 2000 genta
	OUTLINE_VB,			//	June 23, 2001 N.Nakatani
	OUTLINE_WZTXT,		// 2003.05.20 zenryaku 階層付テキストアウトライン解析
	OUTLINE_HTML,		// 2003.05.20 zenryaku HTMLアウトライン解析
	OUTLINE_TEX,		// 2003.07.20 naoh TeXアウトライン解析
	OUTLINE_FILE,		//	2002.04.01 YAZAKI ルールファイル用
	OUTLINE_PYTHON,		//	2007.02.08 genta Pythonアウトライン解析
	OUTLINE_ERLANG,		//	2009.08.10 genta Erlangアウトライン解析
	OUTLINE_XML,		//  2014.12.25 Moca
	OUTLINE_CPP,		//  2015.11.13 Moca
	//	新しいアウトライン解析は必ずこの直前へ挿入
	OUTLINE_CODEMAX,
	OUTLINE_BOOKMARK,	//	2001.12.03 hor
	OUTLINE_PLUGIN,		//	2009.10.29 syat プラグインによるアウトライン解析
	OUTLINE_FILETREE,	//	2012.06.20 Moca ファイルツリー
	OUTLINE_DEFAULT =-1,//	2001.12.03 hor
	OUTLINE_UNKNOWN	= 99,
	OUTLINE_TREE = 100,		// 汎用ツリー 2010.03.28 syat
	OUTLINE_TREE_TAGJUMP = 101,	// 汎用ツリー(タグジャンプ付き) 2013.05.01 Moca
	OUTLINE_CLSTREE = 200,	// 汎用ツリー(クラス) 2010.03.28 syat
	OUTLINE_LIST = 300,		// 汎用リスト 2010.03.28 syat
};

//! スマートインデント種別
enum ESmartIndentType {
	SMARTINDENT_NONE,		//!< なし
	SMARTINDENT_CPP			//!< C/C++
};

//! ヒアドキュメント種別
enum EHereDocType{
	HEREDOC_PHP,			//!< PHP
	HEREDOC_RUBY,			//!< Ruby
	HEREDOC_PERL			//!< Perl
};

//! 背景画像表示位置
enum EBackgroundImagePos {
	BGIMAGE_TOP_LEFT,		//!< 左上
	BGIMAGE_TOP_RIGHT,		//!< 右上
	BGIMAGE_BOTTOM_LEFT,	//!< 左下
	BGIMAGE_BOTTOM_RIGHT,	//!< 右下
	BGIMAGE_CENTER,			//!< 中央
	BGIMAGE_TOP_CENTER,		//!< 中央上
	BGIMAGE_BOTTOM_CENTER,	//!< 中央下
	BGIMAGE_CENTER_LEFT,	//!< 中央左
	BGIMAGE_CENTER_RIGHT	//!< 中央右
};

//! エンコードオプション
//! Shared by full and compact type records. Keep the four physical fields in
//! profile order and replace the value as a unit when editing the defaults.
struct SEncodingConfig final {
	SEncodingConfig() noexcept = default;
	constexpr SEncodingConfig(bool preferCesu8, ECodeType code, EEolType eol, bool bom) noexcept
		: m_bPriorCesu8(preferCesu8), m_eDefaultCodetype(code), m_eDefaultEoltype(eol), m_bDefaultBom(bom) {}

	[[nodiscard]] constexpr bool PrefersCesu8() const noexcept { return m_bPriorCesu8; }
	[[nodiscard]] constexpr ECodeType DefaultCode() const noexcept { return m_eDefaultCodetype; }
	[[nodiscard]] constexpr EEolType DefaultEol() const noexcept { return m_eDefaultEoltype; }
	[[nodiscard]] constexpr bool DefaultBom() const noexcept { return m_bDefaultBom; }

	// A different encoding uses its own BOM policy and the editor's default
	// line ending. Preserve the per-type choices for its configured encoding.
	[[nodiscard]] bool BomFor(ECodeType code) const
	{
		return code == DefaultCode() ? DefaultBom() : CCodeTypeName(code).IsBomDefOn();
	}
	[[nodiscard]] constexpr EEolType EolFor(ECodeType code) const noexcept
	{
		return code == DefaultCode() ? DefaultEol() : EEolType::cr_and_lf;
	}
	[[nodiscard]] constexpr SEncodingConfig WithoutBom() const noexcept
	{
		return { PrefersCesu8(), DefaultCode(), DefaultEol(), false };
	}

private:
	bool m_bPriorCesu8{};
	ECodeType m_eDefaultCodetype{};
	EEolType m_eDefaultEoltype{};
	bool m_bDefaultBom{};
};
static_assert(std::is_standard_layout_v<SEncodingConfig> && std::is_trivially_copyable_v<SEncodingConfig>);
static_assert(sizeof(SEncodingConfig) == 12 && alignof(SEncodingConfig) == 4);

//! 文字列区切り記号エスケープ方法
enum EStringLiteralType{
	STRING_LITERAL_CPP,		//!< C/C++言語風
	STRING_LITERAL_PLSQL,	//!< PL/SQL風
	STRING_LITERAL_HTML,	//!< HTML/XML風
	STRING_LITERAL_CSHARP,	//!< C#風
	STRING_LITERAL_PYTHON,	//!< Python風
};

//! 右クリックメニュー表示
enum EKeyHelpRMenuType{
	KEYHELP_RMENU_NONE,		//!< 非表示
	KEYHELP_RMENU_TOP,		//!< メニュー先頭
	KEYHELP_RMENU_BOTTOM,	//!< メニュー末尾
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                       タイプ別設定                          //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

//! タイプ別設定
struct STypeConfig{
private:
	// Compare the physical mapping with the legacy layout without granting
	// runtime clients a way to inspect or change the underlying fields.
	friend consteval bool IsLegacyTypeConfigLayout() noexcept;
	friend class CType;
	friend class OutlineDockEditor;
	// Profile codecs read and write the inline buffers in their legacy formats.
	friend class CShareData_IO;
	friend class CImpExpType;
	friend class CImpExpRegex;
	friend class CImpExpKeyHelp;
	// A property page edits an uncommitted record. The owning property sheet
	// decides whether to publish the draft or discard it when the dialog closes.
	friend class CPropTypesScreen;
	friend class CPropTypesWindow;
	friend class CPropTypesColor;
	friend class CPropTypesSupport;
	friend class CPropTypesRegex;
	friend class CPropTypesKeyHelp;
	//2007.09.07 変数名変更: m_nMaxLineSize→m_nMaxLineKetas
	int					m_nIdx{};
	int					m_id{};
	WCHAR				m_szTypeName[MAX_TYPES_NAME]{};	//!< タイプ属性：名称
	WCHAR				m_szTypeExts[MAX_TYPES_EXTS]{};	//!< タイプ属性：拡張子リスト
	int					m_nTextWrapMethod{};				//!< テキストの折り返し方法		// 2008.05.30 nasukoji
	CKetaXInt			m_nMaxLineKetas;				//!< 折り返し桁数
	int					m_nColumnSpace{};					//!< 文字と文字の隙間
	int					m_nLineSpace{};					//!< 行間のすきま
	CKetaXInt			m_nTabSpace{};					//!< TABの文字数
	ETabArrow			m_bTabArrow{};					//!< タブ矢印表示		//@@@ 2003.03.26 MIK
	EDIT_CHAR			m_szTabViewString[8+1]{};			//!< TAB表示文字列	// 2003.1.26 aroka サイズ拡張	// 2009.02.11 ryoji サイズ戻し(17->8+1)
	bool				m_bInsSpace{};					//!< スペースの挿入	// 2001.12.03 hor
	int					m_nTsvMode{};						//!< TSVモード	// 2015.05.02 syat
	// 2005.01.13 MIK 配列化
	int					m_nKeyWordSetIdx[MAX_KEYWORDSET_PER_TYPE]{};	//!< キーワードセット

	CLineComment		m_cLineComment;					//!< 行コメントデリミタ			//@@@ 2002.09.22 YAZAKI
	CBlockComment		m_cBlockComments[2];			//!< ブロックコメントデリミタ	//@@@ 2002.09.22 YAZAKI

	int					m_nStringType{};					//!< 文字列区切り記号エスケープ方法  0=[\"][\'] 1=[""]['']
	bool				m_bStringLineOnly{};				//!< 文字列は行内のみ
	bool				m_bStringEndLine{};				//!< (終了文字列がない場合)行末まで色分け
	int					m_nHeredocType{};
	wchar_t				m_szIndentChars[64]{};			//!< その他のインデント対象文字

	int					m_nColorInfoArrNum{};				//!< 色設定配列の有効数
	ColorInfo			m_ColorInfoArr[64]{};				//!< 色設定配列

	SFilePath			m_szBackImgPath;				//!< 背景画像
	EBackgroundImagePos m_backImgPos{};					//!< 背景画像表示位置
	bool				m_backImgRepeatX{};				//!< 背景画像表示横方向繰り返し
	bool				m_backImgRepeatY{};				//!< 背景画像表示縦方向繰り返し
	bool				m_backImgScrollX{};				//!< 背景画像表示横方向スクロール
	bool				m_backImgScrollY{};				//!< 背景画像表示縦方向スクロール
	POINT				m_backImgPosOffset;				//!< 背景画像表示オフセット
	BYTE				m_backImgOpacity{};				//!< 背景画像表示不透明度

	bool				m_bLineNumIsCRLF{};				//!< 行番号の表示 false=折り返し単位／true=改行単位
	int					m_nLineTermType{};				//!< 行番号区切り  0=なし 1=縦線 2=任意
	wchar_t				m_cLineTermChar{};				//!< 行番号区切り文字
	CKetaXInt			m_nVertLineIdx[MAX_VERTLINES]{};	//!< 指定桁縦線
	int 				m_nNoteLineOffset{};				//!< ノート線のオフセット

	bool				m_bWordWrap{};					//!< 英文ワードラップをする
	bool				m_bKinsokuHead{};					//!< 行頭禁則をする		//@@@ 2002.04.08 MIK
	bool				m_bKinsokuTail{};					//!< 行末禁則をする		//@@@ 2002.04.08 MIK
	bool				m_bKinsokuRet{};					//!< 改行文字のぶら下げ	//@@@ 2002.04.13 MIK
	bool				m_bKinsokuKuto{};					//!< 句読点のぶらさげ	//@@@ 2002.04.17 MIK
	bool				m_bKinsokuHide{};					//!< ぶら下げを隠す		// 2011/11/30 Uchi
	wchar_t				m_szKinsokuHead[200]{};			//!< 行頭禁則文字	//@@@ 2002.04.08 MIK
	wchar_t				m_szKinsokuTail[200]{};			//!< 行頭禁則文字	//@@@ 2002.04.08 MIK
	wchar_t				m_szKinsokuKuto[200]{};			//!< 句読点ぶらさげ文字	// 2009.08.07 ryoji

	int					m_nCurrentPrintSetting{};			//!< 現在選択している印刷設定

	BOOL				m_bOutlineDockDisp{};				//!< アウトライン解析表示の有無
	EDockSide			m_eOutlineDockSide{};				//!< アウトライン解析ドッキング配置
	int					m_cxOutlineDockLeft{};			//!< アウトラインの左ドッキング幅
	int					m_cyOutlineDockTop{};				//!< アウトラインの上ドッキング高
	int					m_cxOutlineDockRight{};			//!< アウトラインの右ドッキング幅
	int					m_cyOutlineDockBottom{};			//!< アウトラインの下ドッキング高
	int					m_nDockOutline{};					//!< ドッキング時のアウトライン/ブックマーク
	EOutlineType		m_eDefaultOutline{};				//!< アウトライン解析方法
	SFilePath			m_szOutlineRuleFilename;		//!< アウトライン解析ルールファイル
	int					m_nOutlineSortCol{};				//!< アウトライン解析ソート列番号
	bool				m_bOutlineSortDesc{};				//!< アウトライン解析ソート降順
	int					m_nOutlineSortType{};				//!< アウトライン解析ソート基準
	SFileTree			m_sFileTree{};					/*!< ファイルツリー設定 */

	ESmartIndentType	m_eSmartIndent{};					//!< スマートインデント種別
	bool				m_bIndentCppStringIgnore{};		//!< C/C++インデント：文字列を無視する
	bool				m_bIndentCppCommentIgnore{};		//!< C/C++インデント：コメントを無視する
	bool				m_bIndentCppUndoSep{};			//!< C/C++インデント：Undoバッファを分ける

	bool				m_bDetectIndentationStyleOnFileLoad{};	//!< ファイル読み込み時にインデントスタイルを検出して一時設定する

	int					m_nImeState{};					//!< 初期IME状態	Nov. 20, 2000 genta

	//	2001/06/14 asa-o 補完のタイプ別設定
	SFilePath			m_szHokanFile;					//!< 入力補完 単語ファイル
	int					m_nHokanType{};					//!< 入力補完 種別(プラグイン)
	//	2003.06.23 Moca ファイル内からの入力補完機能
	bool				m_bUseHokanByFile{};				//!< 入力補完 開いているファイル内から候補を探す
	bool				m_bUseHokanByKeyword{};			//!< 強調キーワードから入力補完
	
	//	2001/06/19 asa-o
	bool				m_bHokanLoHiCase{};				//!< 入力補完機能：英大文字小文字を同一視する

	SFilePath			m_szExtHelp;					//!< 外部ヘルプ１
	SFilePath			m_szExtHtmlHelp;				//!< 外部HTMLヘルプ
	bool				m_bHtmlHelpIsSingle{};			//!< HtmlHelpビューアはひとつ

	bool				m_bChkEnterAtEnd{};				//!< 保存時に改行コードの混在を警告する	2013/4/14 Uchi

	SEncodingConfig		m_encoding{};						//!< エンコードオプション

//@@@ 2001.11.17 add start MIK
	bool				m_bUseRegexKeyword{};								//!< 正規表現キーワードを使うか
	DWORD				m_nRegexKeyMagicNumber{};							//!< 正規表現キーワード更新マジックナンバー
	RegexKeywordInfo	m_RegexKeywordArr[MAX_REGEX_KEYWORD];			//!< 正規表現キーワード
	wchar_t				m_RegexKeywordList[MAX_REGEX_KEYWORDLISTLEN]{};	//!< 正規表現キーワード
//@@@ 2001.11.17 add end MIK

//@@@ 2006.04.10 fon ADD-start
	bool				m_bUseKeyWordHelp{};				//!< キーワード辞書セレクト機能を使うか
	int					m_nKeyHelpNum{};					//!< キーワード辞書の冊数
	KeyHelpInfo			m_KeyHelpArr[MAX_KEYHELP_FILE]{};	//!< キーワード辞書ファイル
	bool				m_bUseKeyHelpAllSearch{};			//!< ヒットした次の辞書も検索(&A)
	bool				m_bUseKeyHelpKeyDisp{};			//!< 1行目にキーワードも表示する(&W)
	bool				m_bUseKeyHelpPrefix{};			//!< 選択範囲で前方一致検索(&P)
	EKeyHelpRMenuType	m_eKeyHelpRMenuShowType{};		//!< 右クリックメニュー表示
//@@@ 2006.04.10 fon ADD-end

	//	2002/04/30 YAZAKI Commonから移動。
	bool				m_bAutoIndent{};					//!< オートインデント
	bool				m_bAutoIndent_ZENSPACE{};			//!< 日本語空白もインデント
	bool				m_bRTrimPrevLine{};				//!< 2005.10.11 ryoji 改行時に末尾の空白を削除
	int					m_nIndentLayout{};				//!< 折り返しは2行目以降を字下げ表示

	//	Sep. 10, 2002 genta
	bool				m_bUseDocumentIcon{};				//!< ファイルに関連づけられたアイコンを使う

	bool				m_bUseTypeFont{};					//!< タイプ別フォントの使用
	LOGFONT				m_lf{};							//!< フォント // 2013.03.18 aroka
	INT					m_nPointSize{};					//!< フォントサイズ（1/10ポイント単位）

	int					m_nLineNumWidth{};				//!< 行番号の最小桁数 2014.08.02 katze

public:
	STypeConfig()
	: m_nMaxLineKetas(10) //	画面折り返し幅がTAB幅以下にならないことを初期値でも保証する	//	2004.04.03 Moca
	{
	}


	// Role views borrow only this record and never copy its inline arrays.
	// Read each setting on demand. A partially initialized edit draft need
	// not read unrelated fields, nor expose their storage for modification.
	[[nodiscard]] auto Index() const noexcept { return m_nIdx; }
	[[nodiscard]] auto Id() const noexcept { return m_id; }
	[[nodiscard]] const auto& Name() const noexcept { return m_szTypeName; }
	[[nodiscard]] const auto& Extensions() const noexcept { return m_szTypeExts; }
	[[nodiscard]] const auto& Encoding() const noexcept { return m_encoding; }
	[[nodiscard]] auto PrintSetting() const noexcept { return m_nCurrentPrintSetting; }
	[[nodiscard]] auto ImeState() const noexcept { return m_nImeState; }
	[[nodiscard]] auto UsesDocumentIcon() const noexcept { return m_bUseDocumentIcon; }
	[[nodiscard]] auto ChecksLineEndingsOnSave() const noexcept { return m_bChkEnterAtEnd; }

	class LayoutView final {
	public:
		explicit LayoutView(const STypeConfig& source) noexcept : m_source(source) {}
		[[nodiscard]] auto WrapMethod() const noexcept { return m_source.m_nTextWrapMethod; }
		[[nodiscard]] auto WrapWidth() const noexcept { return m_source.m_nMaxLineKetas; }
		[[nodiscard]] auto ColumnSpace() const noexcept { return m_source.m_nColumnSpace; }
		[[nodiscard]] auto LineSpace() const noexcept { return m_source.m_nLineSpace; }
		[[nodiscard]] auto TabWidth() const noexcept { return m_source.m_nTabSpace; }
		[[nodiscard]] auto TabArrow() const noexcept { return m_source.m_bTabArrow; }
		[[nodiscard]] const auto& TabLabel() const noexcept { return m_source.m_szTabViewString; }
		[[nodiscard]] auto TsvMode() const noexcept { return m_source.m_nTsvMode; }
		[[nodiscard]] auto UsesLogicalLineNumbers() const noexcept { return m_source.m_bLineNumIsCRLF; }
		[[nodiscard]] auto LineSeparatorStyle() const noexcept { return m_source.m_nLineTermType; }
		[[nodiscard]] auto LineSeparator() const noexcept { return m_source.m_cLineTermChar; }
		[[nodiscard]] const auto& VerticalGuides() const noexcept { return m_source.m_nVertLineIdx; }
		[[nodiscard]] auto NoteLineOffset() const noexcept { return m_source.m_nNoteLineOffset; }
		[[nodiscard]] auto LineNumberWidth() const noexcept { return m_source.m_nLineNumWidth; }
		[[nodiscard]] auto UsesTypeFont() const noexcept { return m_source.m_bUseTypeFont; }
		[[nodiscard]] const auto& LogFont() const noexcept { return m_source.m_lf; }
		[[nodiscard]] auto PointSize() const noexcept { return m_source.m_nPointSize; }

	private:
		const STypeConfig& m_source;
	};
	[[nodiscard]] LayoutView Layout() const noexcept { return LayoutView(*this); }

	class SyntaxView final {
	public:
		explicit SyntaxView(const STypeConfig& source) noexcept : m_source(source) {}
		[[nodiscard]] const auto& KeywordSets() const noexcept { return m_source.m_nKeyWordSetIdx; }
		[[nodiscard]] const auto& LineComment() const noexcept { return m_source.m_cLineComment; }
		[[nodiscard]] const auto& BlockComments() const noexcept { return m_source.m_cBlockComments; }
		[[nodiscard]] auto StringType() const noexcept { return m_source.m_nStringType; }
		[[nodiscard]] auto SingleLineStrings() const noexcept { return m_source.m_bStringLineOnly; }
		[[nodiscard]] auto ColorToLineEnd() const noexcept { return m_source.m_bStringEndLine; }
		[[nodiscard]] auto HeredocType() const noexcept { return m_source.m_nHeredocType; }
		[[nodiscard]] auto ColorCount() const noexcept { return m_source.m_nColorInfoArrNum; }
		[[nodiscard]] const auto& Colors() const noexcept { return m_source.m_ColorInfoArr; }
		[[nodiscard]] auto UsesRegexKeywords() const noexcept { return m_source.m_bUseRegexKeyword; }
		[[nodiscard]] auto RegexRevision() const noexcept { return m_source.m_nRegexKeyMagicNumber; }
		[[nodiscard]] const auto& RegexStyles() const noexcept { return m_source.m_RegexKeywordArr; }
		[[nodiscard]] const auto& RegexPatterns() const noexcept { return m_source.m_RegexKeywordList; }

	private:
		const STypeConfig& m_source;
	};
	[[nodiscard]] SyntaxView Syntax() const noexcept { return SyntaxView(*this); }

	class BackgroundView final {
	public:
		explicit BackgroundView(const STypeConfig& source) noexcept : m_source(source) {}
		[[nodiscard]] const auto& Path() const noexcept { return m_source.m_szBackImgPath; }
		[[nodiscard]] auto Placement() const noexcept { return m_source.m_backImgPos; }
		[[nodiscard]] auto RepeatX() const noexcept { return m_source.m_backImgRepeatX; }
		[[nodiscard]] auto RepeatY() const noexcept { return m_source.m_backImgRepeatY; }
		[[nodiscard]] auto ScrollX() const noexcept { return m_source.m_backImgScrollX; }
		[[nodiscard]] auto ScrollY() const noexcept { return m_source.m_backImgScrollY; }
		[[nodiscard]] auto Offset() const noexcept { return m_source.m_backImgPosOffset; }
		[[nodiscard]] auto Opacity() const noexcept { return m_source.m_backImgOpacity; }

	private:
		const STypeConfig& m_source;
	};
	[[nodiscard]] BackgroundView Background() const noexcept { return BackgroundView(*this); }

	class WrappingView final {
	public:
		explicit WrappingView(const STypeConfig& source) noexcept : m_source(source) {}
		[[nodiscard]] auto WordWrap() const noexcept { return m_source.m_bWordWrap; }
		[[nodiscard]] auto AvoidLineStart() const noexcept { return m_source.m_bKinsokuHead; }
		[[nodiscard]] auto AvoidLineEnd() const noexcept { return m_source.m_bKinsokuTail; }
		[[nodiscard]] auto HangNewline() const noexcept { return m_source.m_bKinsokuRet; }
		[[nodiscard]] auto HangPunctuation() const noexcept { return m_source.m_bKinsokuKuto; }
		[[nodiscard]] auto HideHangingText() const noexcept { return m_source.m_bKinsokuHide; }
		[[nodiscard]] const auto& LineStartExclusions() const noexcept { return m_source.m_szKinsokuHead; }
		[[nodiscard]] const auto& LineEndExclusions() const noexcept { return m_source.m_szKinsokuTail; }
		[[nodiscard]] const auto& HangingPunctuation() const noexcept { return m_source.m_szKinsokuKuto; }
		[[nodiscard]] bool HasLineBreakingRules() const noexcept
		{
			return WordWrap() || AvoidLineStart() || AvoidLineEnd() || HangNewline() || HangPunctuation();
		}

	private:
		const STypeConfig& m_source;
	};
	[[nodiscard]] WrappingView Wrapping() const noexcept { return WrappingView(*this); }

	class OutlineView final {
	public:
		explicit OutlineView(const STypeConfig& source) noexcept : m_source(source) {}
		[[nodiscard]] auto Visible() const noexcept { return m_source.m_bOutlineDockDisp; }
		[[nodiscard]] auto DockSide() const noexcept { return m_source.m_eOutlineDockSide; }
		[[nodiscard]] auto LeftWidth() const noexcept { return m_source.m_cxOutlineDockLeft; }
		[[nodiscard]] auto TopHeight() const noexcept { return m_source.m_cyOutlineDockTop; }
		[[nodiscard]] auto RightWidth() const noexcept { return m_source.m_cxOutlineDockRight; }
		[[nodiscard]] auto BottomHeight() const noexcept { return m_source.m_cyOutlineDockBottom; }
		[[nodiscard]] auto DockedMode() const noexcept { return m_source.m_nDockOutline; }
		[[nodiscard]] auto DefaultParser() const noexcept { return m_source.m_eDefaultOutline; }
		[[nodiscard]] const auto& RuleFile() const noexcept { return m_source.m_szOutlineRuleFilename; }
		[[nodiscard]] auto SortColumn() const noexcept { return m_source.m_nOutlineSortCol; }
		[[nodiscard]] auto SortDescending() const noexcept { return m_source.m_bOutlineSortDesc; }
		[[nodiscard]] auto SortType() const noexcept { return m_source.m_nOutlineSortType; }
		[[nodiscard]] const auto& FileTree() const noexcept { return m_source.m_sFileTree; }

	private:
		const STypeConfig& m_source;
	};
	[[nodiscard]] OutlineView Outline() const noexcept { return OutlineView(*this); }

	class IndentationView final {
	public:
		explicit IndentationView(const STypeConfig& source) noexcept : m_source(source) {}
		[[nodiscard]] auto InsertsSpaces() const noexcept { return m_source.m_bInsSpace; }
		[[nodiscard]] const auto& Characters() const noexcept { return m_source.m_szIndentChars; }
		[[nodiscard]] auto SmartMode() const noexcept { return m_source.m_eSmartIndent; }
		[[nodiscard]] auto IgnoreCppStrings() const noexcept { return m_source.m_bIndentCppStringIgnore; }
		[[nodiscard]] auto IgnoreCppComments() const noexcept { return m_source.m_bIndentCppCommentIgnore; }
		[[nodiscard]] auto SeparateCppUndo() const noexcept { return m_source.m_bIndentCppUndoSep; }
		[[nodiscard]] auto DetectOnLoad() const noexcept { return m_source.m_bDetectIndentationStyleOnFileLoad; }
		[[nodiscard]] auto Automatic() const noexcept { return m_source.m_bAutoIndent; }
		[[nodiscard]] auto IncludesFullWidthSpace() const noexcept { return m_source.m_bAutoIndent_ZENSPACE; }
		[[nodiscard]] auto TrimPreviousLine() const noexcept { return m_source.m_bRTrimPrevLine; }
		[[nodiscard]] auto ContinuationIndent() const noexcept { return m_source.m_nIndentLayout; }

	private:
		const STypeConfig& m_source;
	};
	[[nodiscard]] IndentationView Indentation() const noexcept { return IndentationView(*this); }

	class CompletionView final {
	public:
		explicit CompletionView(const STypeConfig& source) noexcept : m_source(source) {}
		[[nodiscard]] const auto& Dictionary() const noexcept { return m_source.m_szHokanFile; }
		[[nodiscard]] auto Method() const noexcept { return m_source.m_nHokanType; }
		[[nodiscard]] auto UsesDocument() const noexcept { return m_source.m_bUseHokanByFile; }
		[[nodiscard]] auto UsesKeywords() const noexcept { return m_source.m_bUseHokanByKeyword; }
		[[nodiscard]] auto IgnoreCase() const noexcept { return m_source.m_bHokanLoHiCase; }

	private:
		const STypeConfig& m_source;
	};
	[[nodiscard]] CompletionView Completion() const noexcept { return CompletionView(*this); }

	class HelpView final {
	public:
		explicit HelpView(const STypeConfig& source) noexcept : m_source(source) {}
		[[nodiscard]] const auto& ExternalFile() const noexcept { return m_source.m_szExtHelp; }
		[[nodiscard]] const auto& HtmlFile() const noexcept { return m_source.m_szExtHtmlHelp; }
		[[nodiscard]] auto SingleHtmlViewer() const noexcept { return m_source.m_bHtmlHelpIsSingle; }
		[[nodiscard]] auto UsesKeywordHelp() const noexcept { return m_source.m_bUseKeyWordHelp; }
		[[nodiscard]] auto DictionaryCount() const noexcept { return m_source.m_nKeyHelpNum; }
		[[nodiscard]] const auto& Dictionaries() const noexcept { return m_source.m_KeyHelpArr; }
		[[nodiscard]] auto SearchAll() const noexcept { return m_source.m_bUseKeyHelpAllSearch; }
		[[nodiscard]] auto ShowsKeyword() const noexcept { return m_source.m_bUseKeyHelpKeyDisp; }
		[[nodiscard]] auto PrefixMatch() const noexcept { return m_source.m_bUseKeyHelpPrefix; }
		[[nodiscard]] auto MenuPlacement() const noexcept { return m_source.m_eKeyHelpRMenuShowType; }

	private:
		const STypeConfig& m_source;
	};
	[[nodiscard]] HelpView Help() const noexcept { return HelpView(*this); }

	//! Initialize both parallel regex arrays together. Invalid sizes leave the
	//! complete previous list and its enable flag intact.
	using RegexDefinition = std::pair<int, std::wstring_view>;
	[[nodiscard]] bool InitializeRegexKeywords(std::initializer_list<RegexDefinition> rules) noexcept;
	void EnableRegexKeywords(bool enabled) noexcept { m_bUseRegexKeyword = enabled; }
	void SetColorEnabled(std::size_t index, bool enabled) noexcept;
	void SetIdentity(int index, int id) noexcept { m_nIdx = index; m_id = id; }
	void SetIndex(int index) noexcept { m_nIdx = index; }
	void SetName(const WCHAR* name) { ::wcscpy_s(m_szTypeName, name); }
	void SetExtensions(const WCHAR* extensions) { ::wcscpy_s(m_szTypeExts, extensions); }
	void SetEncoding(SEncodingConfig encoding) noexcept { m_encoding = encoding; }
	void RefreshRegexRevision() { m_nRegexKeyMagicNumber = CRegexKeyword::GetNewMagicNumber(); }
	void SetPrintSetting(int setting) noexcept { m_nCurrentPrintSetting = setting; }
	void SetInsertSpaces(bool insert) noexcept { m_bInsSpace = insert; }
	void SetCompletionMethod(int method) noexcept { m_nHokanType = method; }
	void SetTypeFont(const LOGFONT& font, INT pointSize) noexcept
	{
		m_lf = font;
		m_nPointSize = pointSize;
		m_bUseTypeFont = true;
	}
	void SetKeywordSets(const std::array<int, MAX_KEYWORDSET_PER_TYPE>& indices) noexcept;
	void SetStringRules(EStringLiteralType kind, bool singleLine, bool colorToEnd, EHereDocType heredoc) noexcept
	{
		m_nStringType = kind;
		m_bStringLineOnly = singleLine;
		m_bStringEndLine = colorToEnd;
		m_nHeredocType = heredoc;
	}
	void ReplaceColor(SColorAttr::Channel channel, COLORREF before, COLORREF after) noexcept;

	// Apply the print pass to a copy. The tab width and TSV mode are the
	// document's current layout values, even if its type defaults differ.
	struct PrintLayout final {
		const CKetaXInt columns{};
		const CKetaXInt tabWidth{};
		const int tsvMode{};
		const bool wordWrap{};
		const bool avoidLineStart{};
		const bool avoidLineEnd{};
		const bool hangNewline{};
		const bool hangPunctuation{};
	};
	void ConfigurePrintLayout(const PrintLayout& layout);

	void SetOutlineParser(EOutlineType parser) noexcept { m_eDefaultOutline = parser; }
	void SetDockedOutline(int mode) noexcept { m_nDockOutline = mode; }
	void SetOutlineSortColumn(int column, bool descending) noexcept
	{
		m_nOutlineSortCol = column;
		m_bOutlineSortDesc = descending;
	}
	void SetOutlineSortType(int type) noexcept { m_nOutlineSortType = type; }
	[[nodiscard]] SFileTree& EditFileTree() & noexcept { return m_sFileTree; }

}; /* STypeConfig */

//! タイプ別設定(mini)
struct STypeConfigMini final
{
	//! 共有領域内での順番とサイズを維持する。ポインタは一覧の現行スロット
	//! を指すので、確認ダイアログ等を挟む場合は値をコピーして再照合する。
	void UpdateFrom(const STypeConfig& type) noexcept;
	void SetLocalizedName(const WCHAR (&name)[MAX_TYPES_NAME]) noexcept;
	void Retire() noexcept;
	[[nodiscard]] int Id() const noexcept { return m_id; }
	[[nodiscard]] const auto& Name() const noexcept { return m_szTypeName; }
	[[nodiscard]] const auto& Extensions() const noexcept { return m_szTypeExts; }
	[[nodiscard]] const SEncodingConfig& Encoding() const noexcept { return m_encoding; }
	[[nodiscard]] bool HasSameAssociation(const STypeConfigMini& other) const noexcept;

private:
	int					m_id{};
	WCHAR				m_szTypeName[MAX_TYPES_NAME]{};	//!< タイプ属性：名称
	WCHAR				m_szTypeExts[MAX_TYPES_EXTS]{};	//!< タイプ属性：拡張子リスト
	SEncodingConfig		m_encoding{};						//!< エンコードオプション
};
static_assert(std::is_standard_layout_v<STypeConfigMini> && std::is_trivially_copyable_v<STypeConfigMini>);
static_assert(sizeof(STypeConfigMini) == 272 && alignof(STypeConfigMini) == 4);

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                   タイプ別設定アクセサ                      //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//!ドキュメント種類。共有データ内 STypeConfig へのアクセサも兼ねる。
//2007.12.13 kobake 作成
class CTypeConfig{
public:
	CTypeConfig()
	{
#ifdef _DEBUG
		//元がintだったので、未初期化で使うと問題が発生するように、あえて、変な値を入れておく。
		m_nType = 1234;
#else
		//リリース時は、未初期化でも問題が起こりにくいように、ゼロクリアしておく
		m_nType = 0;
#endif
	}
	explicit CTypeConfig(int n)
	{
		m_nType = n;
	}
	bool IsValidType() const{ return m_nType>=0 && m_nType<MAX_TYPES; }
	int GetIndex() const
	{
		/*assert(IsValid());*/
		return m_nType;
	}

	//共有データへの簡易アクセサ
//	STypeConfig* operator->(){ return GetTypeConfig(); }
//	STypeConfig* GetTypeConfig();
private:
	int m_nType;
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                        タイプ設定                           //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

class CType{
public:
	virtual ~CType(){ }
	void InitTypeConfig(int nIdx, STypeConfig&);
protected:
	//! Language definitions operate on one initialized draft. They can select
	//! syntax and layout defaults, never edit another type or publish a slot.
	class LanguageDefaults final {
	public:
		explicit LanguageDefaults(STypeConfig& type) noexcept : m_type(type) {}
		[[nodiscard]] int Index() const noexcept { return m_type.Index(); }
		void Identify(const WCHAR* name, const WCHAR* extensions);
		void LineComment(int slot, const WCHAR* delimiter, int column);
		void BlockComment(std::size_t slot, const WCHAR* from, const WCHAR* to);
		void KeywordSet(std::size_t slot, int set);
		void ShowColor(std::size_t index, bool enabled) { m_type.SetColorEnabled(index, enabled); }
		void BoldColor(std::size_t index);
		void RegexKeywords(std::initializer_list<STypeConfig::RegexDefinition> rules);
		void OutlineParser(EOutlineType parser) { m_type.SetOutlineParser(parser); }
		void SmartIndent(ESmartIndentType mode) { m_type.m_eSmartIndent = mode; }
		void StringType(EStringLiteralType kind) { m_type.m_nStringType = kind; }
		void SingleLineStrings() { m_type.m_bStringLineOnly = true; }
		void DocumentCompletion() { m_type.m_bUseHokanByFile = true; }
		void IndentationCharacters(const WCHAR* characters);
		void VerticalGuides(std::initializer_list<CKetaXInt> columns);
		void WrapWidth(CKetaXInt width) { m_type.m_nMaxLineKetas = width; }
		void PlainTextWrapping(const WCHAR* head, const WCHAR* tail);

	private:
		STypeConfig& m_type;
	};

	virtual void InitTypeConfigImp(LanguageDefaults defaults) = 0;

private:
	[[nodiscard]] static const STypeConfig& InitializeDefaults(STypeConfig& storage);
};

#define GEN_CTYPE(CLASS_NAME) \
class CLASS_NAME : public CType{ \
protected: \
	void InitTypeConfigImp(LanguageDefaults defaults) override; \
};

GEN_CTYPE(CType_Asm)
GEN_CTYPE(CType_Awk)
GEN_CTYPE(CType_Basis)
GEN_CTYPE(CType_Cobol)
GEN_CTYPE(CType_Cpp)
GEN_CTYPE(CType_Dos)
GEN_CTYPE(CType_Html)
GEN_CTYPE(CType_Ini)
GEN_CTYPE(CType_Java)
GEN_CTYPE(CType_Markdown)
GEN_CTYPE(CType_Pascal)
GEN_CTYPE(CType_Perl)
GEN_CTYPE(CType_Python)
GEN_CTYPE(CType_Rich)
GEN_CTYPE(CType_Sql)
GEN_CTYPE(CType_Tex)
GEN_CTYPE(CType_Text)
GEN_CTYPE(CType_Vb)
GEN_CTYPE(CType_Other)

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                         実装補助                            //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

/*!
	スペースの判定
*/
inline bool C_IsSpace( wchar_t c, bool bExtEol )
{
	return (
		L'\t' == c ||
		L' ' == c ||
		WCODE::IsLineDelimiter(c, bExtEol)
	);
}

//! C/C++のファイル名による判定
EOutlineType GetCLangOutlineType( const wchar_t* pszFileName );

#endif /* SAKURA_CTYPE_B057F55F_C082_47DB_9CB4_E8B1BBA5BF77_H_ */
