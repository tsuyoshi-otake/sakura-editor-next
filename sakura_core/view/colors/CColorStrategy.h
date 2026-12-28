/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CCOLORSTRATEGY_96B6EB56_C928_4B89_8841_166AAAB8D760_H_
#define SAKURA_CCOLORSTRATEGY_96B6EB56_C928_4B89_8841_166AAAB8D760_H_
#pragma once

#include <memory>
#include "charset/charcode.h"
#include "doc/layout/CLayoutExInfo.h"

#include "env/CSakuraEnvironment.h"	//env::ShareDataClient

// 要先行定義
#include "EColorIndexType.h"
#include "uiparts/CGraphics.h"

#include "view/DispPos.h"
#include "util/design_template.h"

struct DispPos;

class CColorStrategy;
class CColor_Found;
class CColor_Select;
class CColor_LineComment;
class CColor_BlockComment;
class CColor_SingleQuote;
class CColor_DoubleQuote;
class CColor_Heredoc;
class CEditView;
class CStringRef;

bool _IsPosKeywordHead(const CStringRef& cStr, int nPos);

//! 正規表現キーワードのEColorIndexType値を作る関数
inline EColorIndexType ToColorIndexType_RegularExpression(const int nRegexColorIndex)
{
	return (EColorIndexType)(COLORIDX_REGEX_FIRST + nRegexColorIndex);
}

//! 正規表現キーワードのEColorIndexType値を色番号に戻す関数
inline int ToColorInfoArrIndex_RegularExpression(const EColorIndexType eRegexColorIndex)
{
	return eRegexColorIndex - COLORIDX_REGEX_FIRST;
}

/*! 色定数を色番号に変換する関数

	@date 2013.05.08 novice 範囲外のときはテキストを選択する
*/
inline int ToColorInfoArrIndex(const EColorIndexType eColorIndex)
{
	if( eColorIndex>=0 && eColorIndex<COLORIDX_LAST )
		return eColorIndex;
	else if( eColorIndex & COLORIDX_BLOCK_BIT )
		return COLORIDX_COMMENT;
	else if( eColorIndex & COLORIDX_REGEX_BIT )
		return ToColorInfoArrIndex_RegularExpression( eColorIndex );

	assert(0); // ここには来ない
	return COLORIDX_TEXT;
}

// カラー名＜＞インデックス番号の変換	//@@@ 2002.04.30
int GetColorIndexByName( const WCHAR *name );
const WCHAR* GetColorNameByIndex( int index );

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                           基底                              //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

//! 一回の色切り替えで確定した、選択色・選択を除く色・背景色の組。
struct CColor3Setting {
	CColor3Setting() = default;
	CColor3Setting(EColorIndexType foreground, EColorIndexType withoutSelection, EColorIndexType background) noexcept
		: m_foreground(foreground)
		, m_withoutSelection(withoutSelection)
		, m_background(background)
	{
	}

	EColorIndexType Foreground() const noexcept { return m_foreground; }
	EColorIndexType WithoutSelection() const noexcept { return m_withoutSelection; }
	EColorIndexType Background() const noexcept { return m_background; }

private:
	EColorIndexType m_foreground = COLORIDX_TEXT;
	EColorIndexType m_withoutSelection = COLORIDX_TEXT;
	EColorIndexType m_background = COLORIDX_TEXT;
};

//! 一回の描画または色照会の間だけ、呼び出し元のビューと描画位置を借りる。
struct SColorStrategyInfo {
	SColorStrategyInfo(CEditView& view, DispPos& position, HDC hDC = nullptr,
		bool collectStartupPaintMetrics = false)
		: m_view(view)
		, m_position(position)
		, m_gr(hDC)
		, m_collectStartupPaintMetrics(collectStartupPaintMetrics)
	{
	}
	SColorStrategyInfo(const SColorStrategyInfo&) = delete;
	SColorStrategyInfo& operator=(const SColorStrategyInfo&) = delete;

	CEditView& View() const noexcept { return m_view; }
	DispPos& Position() const noexcept { return m_position; }
	CGraphics& Graphics() noexcept { return m_gr; }
	bool CollectStartupPaintMetrics() const noexcept { return m_collectStartupPaintMetrics; }

	// A resumed row carries its saved draw column, but the selection starts
	// at column zero. Reset only the snapshot, never the live position.
	void SaveLineStart()
	{
		m_sDispPosBegin = m_position;
		m_sDispPosBegin.ResetDrawCol();
	}
	int LineStartX() const { return m_sDispPosBegin.GetDrawPos().x; }

	//! 前行からの色の復元と、スキャン中の色の切り替え
	void RestoreStrategy(EColorIndexType color, const CLayoutColorInfo* info);
	bool CheckChangeColor(const CStringRef& cLineStr);
	void DoChangeColor(CColor3Setting *pcColor);

	EColorIndexType GetCurrentColor()   const noexcept { return m_cIndex.Foreground(); }
	EColorIndexType GetCurrentColor2()  const noexcept { return m_cIndex.WithoutSelection(); }
	EColorIndexType GetCurrentColorBg() const noexcept { return m_cIndex.Background(); }

	//! 現在のスキャン位置
	CLogicInt GetPosInLogic() const noexcept { return m_nPosInLogic; }
	void SetPosInLogic(CLogicInt pos) noexcept { m_nPosInLogic = pos; }
	void AdvanceInLogic(CLogicInt length) noexcept { m_nPosInLogic += length; }

	const CDocLine* GetDocLine() const noexcept
	{
		if (const auto layout = GetLayout()) {
			return layout->GetDocLineRef();
		}
		return nullptr;
	}
	const CLayout* GetLayout() const noexcept { return m_position.GetLayoutRef(); }

private:
	CEditView& m_view;
	DispPos& m_position;
	CGraphics m_gr;
	const bool m_collectStartupPaintMetrics;
	CLogicInt m_nPosInLogic{ 0 };
	DispPos m_sDispPosBegin{ 0, 0 };

	// The pool owns the strategies. A null slot means that range is inactive.
	CColorStrategy* m_pStrategy = nullptr;
	CColor_Found* m_pStrategyFound = nullptr;
	CColor_Select* m_pStrategySelect = nullptr;
	EColorIndexType m_colorIdxBackLine = COLORIDX_TEXT;
	CColor3Setting m_cIndex;
};

class CColorStrategy{
public:
	virtual ~CColorStrategy() = default;

	//! 色定義
	virtual EColorIndexType GetStrategyColor() const = 0;
	virtual std::unique_ptr<CLayoutColorInfo> GetStrategyColorInfo() const{
		return nullptr;
	}
	//! 色切り替え開始を検出したら、その直前までの描画を行い、さらに色設定を行う。
	virtual void InitStrategyStatus() = 0;
	virtual void SetStrategyColorInfo([[maybe_unused]] const CLayoutColorInfo* info = nullptr) { }
	virtual bool BeginColor([[maybe_unused]] const CStringRef& cStr, [[maybe_unused]] int nPos) { return false; }
	virtual bool EndColor  ([[maybe_unused]] const CStringRef& cStr, [[maybe_unused]] int nPos) { return true; }
	virtual bool Disp() const = 0;
	//イベント
	virtual void OnStartScanLogic(){}

	//! Layout and paint share the document type and line-end policy for this settings revision.
	void Update(const STypeConfig& type, bool extendedEol)
	{
		m_pTypeData = &type;
		m_extendedEol = extendedEol;
		OnTypeChanged();
	}

	//#######ラップ
	static EColorIndexType GetStrategyColorSafe(const CColorStrategy *strategy) {
		if (strategy) {
			return strategy->GetStrategyColor();
		}
		return COLORIDX_TEXT;
	}
	static std::unique_ptr<CLayoutColorInfo> GetStrategyColorInfoSafe(const CColorStrategy *strategy) {
		if (strategy) {
			return strategy->GetStrategyColorInfo();
		}
		return nullptr;
	}

protected:
	virtual void OnTypeChanged() {}
	bool IsLineDelimiter(wchar_t ch) const noexcept { return WCODE::IsLineDelimiter(ch, m_extendedEol); }
	const STypeConfig* m_pTypeData = nullptr;

private:
	bool m_extendedEol = false;
};

class CColorStrategyPool final : public TSakuraSingleton<CColorStrategyPool>, private env::ShareDataClient {
public:
	CColorStrategyPool();
	~CColorStrategyPool();

	//取得
	CColorStrategy*	GetStrategy(int nIndex) const noexcept { return m_vStrategiesDisp[nIndex]; }
	int				GetStrategyCount() const noexcept { return (int)m_vStrategiesDisp.size(); }
	CColorStrategy*	GetStrategyByColor(EColorIndexType eColor) const;

	//特定取得
	CColor_Found*   GetFoundStrategy()  const noexcept { return m_pcFoundStrategy.get(); }
	CColor_Select*  GetSelectStrategy() const noexcept { return m_pcSelectStrategy.get(); }

	//イベント
	void NotifyOnStartScanLogic();

	/*
	|| 色分け
	*/
	//@@@ 2002.09.22 YAZAKI
	// 2005.11.21 Moca 引用符の色分け情報を引数から除去
	void CheckColorMODE( CColorStrategy** ppcColorStrategy, int nPos, const CStringRef& cLineStr );
	bool IsSkipBeforeLayout();	// レイアウトが行頭からチェックしなくていいか判定

	//設定変更
	void OnChangeSetting(void);

	//ビューの設定・取得
	CEditView* GetCurrentView(void) const noexcept { return m_pcView; }
	void SetCurrentView(CEditView* pcView) { m_pcView = pcView; }

	//範囲を持つ色分けがあるかどうか
	bool HasRangeBasedColorStrategies() const noexcept;

private:
	std::vector<std::unique_ptr<CColorStrategy>>	m_vStrategies;
	std::vector<CColorStrategy*>	m_vStrategiesDisp;	//!< 色分け表示対象
	std::unique_ptr<CColor_Found> m_pcFoundStrategy;
	std::unique_ptr<CColor_Select> m_pcSelectStrategy;

	// 範囲を持つ色分け
	// 追加/削除した時はHasRangeBasedColorStrategiesをメンテして下さい
	CColor_LineComment*				m_pcLineComment = nullptr;
	CColor_BlockComment*			m_pcBlockComment1 = nullptr;
	CColor_BlockComment*			m_pcBlockComment2 = nullptr;
	CColor_SingleQuote*				m_pcSingleQuote = nullptr;
	CColor_DoubleQuote*				m_pcDoubleQuote = nullptr;
	CColor_Heredoc*					m_pcHeredoc = nullptr;

	CEditView*						m_pcView = nullptr;

	bool	m_bSkipBeforeLayoutGeneral = false;
	bool	m_bSkipBeforeLayoutFound = false;
};

#endif /* SAKURA_CCOLORSTRATEGY_96B6EB56_C928_4B89_8841_166AAAB8D760_H_ */
