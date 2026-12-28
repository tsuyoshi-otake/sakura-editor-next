/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CVIEWSELECT_08C2314F_EB28_43C0_9719_56EB5A6A95C5_H_
#define SAKURA_CVIEWSELECT_08C2314F_EB28_43C0_9719_56EB5A6A95C5_H_
#pragma once

class CEditView;

#include "basis/SakuraBasis.h"
#include "doc/layout/CLayout.h"
#include <sakura/editor/SelectionSession.h>

class CViewSelect{
public:
	CEditView* GetEditView(){ return m_pcEditView; }
	const CEditView* GetEditView() const{ return m_pcEditView; }

public:
	explicit CViewSelect(CEditView* pcEditView);
	void CopySelectStatus(CViewSelect* pSelect) const;

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                      選択範囲の変更                         //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	void DisableSelectArea( bool bDraw, bool bDrawBracketCursorLine = true ); //!< 現在の選択範囲を非選択状態に戻す

	void BeginSelectArea( const CLayoutPoint* po = nullptr );								// 現在のカーソル位置から選択を開始する
	void ChangeSelectAreaByCurrentCursor( const CLayoutPoint& ptCaretPos );			// 現在のカーソル位置によって選択範囲を変更
	void ChangeSelectAreaByCurrentCursorTEST( const CLayoutPoint& ptCaretPos, CLayoutRange* pSelect );// 現在のカーソル位置によって選択範囲を変更

	//!選択範囲を指定する(原点未選択)
	// 2005.06.24 Moca
	void SetSelectArea( const CLayoutRange& sRange )
	{
		SetSelectionAnchorRange(CLayoutRange(sRange.GetFrom(), sRange.GetFrom()));
		m_sSelect = sRange;
		MarkSelectionDamage();
	}

	//! 現在の選択範囲を参照する。呼出側は snapshot を作ってから更新操作を呼ぶ。
	[[nodiscard]] const CLayoutRange& GetSelectionRange() const noexcept
	{
		return m_sSelect;
	}

	//! 現在の選択範囲だけを置換する。原点は維持する。
	void ReplaceSelectionRange(const CLayoutRange& sRange)
	{
		m_sSelect = sRange;
		MarkSelectionDamage();
	}

	void SetSelectionRangeFrom(const CLayoutPoint& point)
	{
		m_sSelect.SetFrom(point);
		MarkSelectionDamage();
	}

	void SetSelectionRangeTo(const CLayoutPoint& point)
	{
		m_sSelect.SetTo(point);
		MarkSelectionDamage();
	}

	void SetSelectionRangeToX(CLayoutInt x)
	{
		m_sSelect.SetToX(x);
		MarkSelectionDamage();
	}

	//! 現在の選択範囲だけを非選択値へ戻す。session 状態は変更しない。
	void ClearSelectionRange()
	{
		m_sSelect.Clear(-1);
		MarkSelectionDamage();
	}

	//! 描画差分用の previous range と現在範囲を同じ更新単位で置換する。
	void ReplaceSelectionRangeForRedraw(const CLayoutRange& sRange, const CLayoutRange& previousRange)
	{
		m_sSelectOld = previousRange;
		m_sSelect = sRange;
		MarkSelectionDamage();
	}

	//! 選択原点の adapter snapshot を返す。呼出側は snapshot を作ってから更新操作を呼ぶ。
	[[nodiscard]] CLayoutRange GetSelectionAnchorRange() const noexcept
	{
		return ToLayoutRange(m_selectionSession.AnchorRange());
	}

	void SetSelectionAnchorRange(const CLayoutRange& sRange)
	{
		m_selectionSession.SetAnchorRange(ToSelectionRange(sRange));
	}

	void SetSelectionAnchorFrom(const CLayoutPoint& point)
	{
		m_selectionSession.SetAnchorFrom(ToSelectionPoint(point));
	}

	void SetSelectionAnchorTo(const CLayoutPoint& point)
	{
		m_selectionSession.SetAnchorTo(ToSelectionPoint(point));
	}

	void ClearSelectionAnchorRange()
	{
		m_selectionSession.ClearAnchorRange();
	}

	//!単語選択開始
	void SelectBeginWord()
	{
		(void)m_selectionSession.Begin(editor::selection::ESelectionMode::Word);
	}

	//!矩形選択開始
	void SelectBeginBox()
	{
		(void)m_selectionSession.Begin(editor::selection::ESelectionMode::Box);
	}

	//!謎の選択開始
	void SelectBeginNazo()
	{
		(void)m_selectionSession.Begin(editor::selection::ESelectionMode::Nazo);
	}

	//!範囲選択終了
	void SelectEnd()
	{
		(void)m_selectionSession.End();
	}

	//! 選択状態のロックをpresentation-neutralなsessionへ委譲する。
	void SetSelectionLocked(bool locked) noexcept
	{
		m_selectionSession.SetLocked(locked);
	}

	[[nodiscard]] bool IsSelectionLocked() const noexcept
	{
		return m_selectionSession.IsLocked();
	}

	//! 矩形選択モードを設定する。
	void SetBoxSelect(bool b)
	{
		(void)m_selectionSession.SetModeEnabled(editor::selection::ESelectionMode::Box, b);
	}

	//! 行単位選択状態をlegacy入力アダプターから更新する。
	void SetLineSelecting(bool b)
	{
		(void)m_selectionSession.SetModeEnabled(editor::selection::ESelectionMode::Line, b);
	}

	//! 単語単位選択状態をlegacy入力アダプターから更新する。
	void SetWordSelecting(bool b)
	{
		(void)m_selectionSession.SetModeEnabled(editor::selection::ESelectionMode::Word, b);
	}

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           描画                              //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	void DrawSelectArea(bool bDrawBracketCursorLine = true);		//!< 指定行の選択領域の描画
private:
	void DrawSelectArea2(HDC) const;		//!< 指定範囲の選択領域の描画
	void DrawSelectAreaLine(			//!< 指定行の選択領域の描画
		HDC					hdc,		//!< [in] 描画領域のDevice Context Handle
		CLayoutInt			nLineNum,	//!< [in] 描画対象行(レイアウト行)
		const CLayoutRange&	sRange		//!< [in] 選択範囲(レイアウト単位)
	) const;
public:
	void GetSelectAreaLineFromRange(CLayoutRange& ret, CLayoutInt nLineNum, const CLayout* pcLayout, const CLayoutRange& sRange) const;
	void GetSelectAreaLine(CLayoutRange& ret, CLayoutInt nLineNum, const CLayout* pcLayout) const{
		GetSelectAreaLineFromRange(ret, nLineNum, pcLayout, m_sSelect);
	}
	CLayoutRange GetSelectAreaLine(CLayoutInt nLineNum, const CLayout* pcLayout) const{
		CLayoutRange ret;
		GetSelectAreaLineFromRange(ret, nLineNum, pcLayout, m_sSelect);
		return ret;
	}
	//! 選択情報データの作成	2005.07.09 genta
	void PrintSelectionInfoMsg();

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                         状態取得                            //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//! テキストが選択されているか
	// 2002/03/29 Azumaiya インライン関数化
	bool IsTextSelected() const
	{
		return m_sSelect.IsValid();
//		return 0!=(
//			~((DWORD)(m_sSelect.nLineFrom | m_sSelect.nLineTo | m_sSelect.nColumnFrom | m_sSelect.nColumnTo)) >> 31
//			);
	}

	//! テキストの選択中か
	// 2002/03/29 Azumaiya インライン関数化
	bool IsTextSelecting() const
	{
		// ジャンプ回数を減らして、一気に判定。
		return IsSelectionLocked() || IsTextSelected();
	}

	//!マウスで選択中か
	bool IsMouseSelecting() const
	{
		return m_selectionSession.IsActive();
	}

	//!矩形選択中か
	bool IsBoxSelecting() const
	{
		return m_selectionSession.IsBoxSelecting();
	}

	bool IsLineSelecting() const
	{
		return m_selectionSession.IsLineSelecting();
	}

	bool IsWordSelecting() const
	{
		return m_selectionSession.IsWordSelecting();
	}

private:
	void MarkSelectionDamage() noexcept;
	static editor::selection::SelectionPoint ToSelectionPoint(const CLayoutPoint& point) noexcept;
	static CLayoutPoint ToLayoutPoint(const editor::selection::SelectionPoint& point) noexcept;
	static editor::selection::SelectionRange ToSelectionRange(const CLayoutRange& range) noexcept;
	static CLayoutRange ToLayoutRange(const editor::selection::SelectionRange& range) noexcept;

	//参照
	CEditView*	m_pcEditView;
	editor::selection::SelectionSession m_selectionSession;

public:
	bool HasDrawnSelection() const noexcept { return m_bDrawSelectArea; }
	void ResetSelectionPainting() noexcept { m_bDrawSelectArea = false; }
	[[nodiscard]] CMyPoint LastMousePosition() const noexcept { return m_ptMouseRollPosOld; }
	void RememberMousePosition(CMyPoint point) noexcept { m_ptMouseRollPosOld = point; }
	[[nodiscard]] bool IsNearPreviousClick(CMyPoint point, int toleranceX, int toleranceY) const noexcept;

private:
	bool	m_bDrawSelectArea = false;		// 選択範囲を描画したか	// 02/12/13 ai
	bool	m_bSelectAreaChanging;	// 選択範囲変更中
	int		m_nLastSelectedByteLen;	// 前回選択時の選択バイト数

	// 選択範囲を保持するための変数群。外部利用は GetSelectionRange() と
	// ReplaceSelectionRange()/SetSelectionRange*() を経由し、描画・範囲計算の
	// 不変条件を CViewSelect が所有する。
	// これらはすべて折り返し行と、折り返し桁を保持している。
	CLayoutRange m_sSelect;    //範囲選択
	CLayoutRange m_sSelectOld; //範囲選択Old。描画差分は CViewSelect だけが所有する。

	CMyPoint	m_ptMouseRollPosOld;	// マウス範囲選択前回位置(XY座標)
};

/*
m_sSelectOldについて
	DrawSelectArea()に現在の選択範囲を教えて差分のみ描画するためのもの
	現在の選択範囲をOldへコピーした上で新しい選択範囲をSelectに設定して
	DrawSelectArea()を呼びだすことで新しい範囲が描かれる．
*/
#endif /* SAKURA_CVIEWSELECT_08C2314F_EB28_43C0_9719_56EB5A6A95C5_H_ */
