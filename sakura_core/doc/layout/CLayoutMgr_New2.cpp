/*!	@file
	@brief テキストのレイアウト情報管理

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2002, MIK, aroka
	Copyright (C) 2009, nasukoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/
#include "StdAfx.h"
#include <stdlib.h>
#include "CLayoutMgr.h"
#include "CLayout.h" // 2002/2/10 aroka
#include "doc/logic/CDocLineMgr.h" // 2002/2/10 aroka
#include "charset/charcode.h"
#include "agent/CSearchAgent.h"

/* 文字列置換 */
LayoutReplaceResult CLayoutMgr::ReplaceData_CLayoutMgr(const LayoutReplaceArg& edit)
{
	m_enableExtendedEol = legacy::shareddata::RequireSharedDataCapabilities().SearchSettings().Snapshot().EnablesExtendedEol();
	m_freshLoadLayoutComplete = false;
	++m_layoutGeneration;
	CLayoutInt	nWork_nLines = m_nLines;	//変更前の全行数の保存	@@@ 2002.04.19 MIK

	/* 置換先頭位置のレイアウト情報 */
	EColorIndexType	nCurrentLineType = COLORIDX_DEFAULT;
	CLayoutColorInfo*	colorInfo = nullptr;
	CLayoutInt		nLineWork = edit.sDelRange.GetFrom().GetY2();

	CLayout*		pLayoutWork = SearchLineByLayoutY( edit.sDelRange.GetFrom().GetY2() );
	if( pLayoutWork ){
		while( 0 != pLayoutWork->GetLogicOffset() ){
			pLayoutWork = pLayoutWork->GetPrevLayout();
			--nLineWork;
		}
		nCurrentLineType = pLayoutWork->GetColorTypePrev();
		colorInfo = pLayoutWork->GetLayoutExInfo()->DetachColorInfo();
	}else if( GetLineCount() == edit.sDelRange.GetFrom().GetY2() ){
		// 2012.01.05 最終行のRedo/Undoでの色分けが正しくないのを修正
		nCurrentLineType = m_nLineTypeBot;
		colorInfo = m_cLayoutExInfoBot.DetachColorInfo();
	}

	/*
	||  カーソル位置変換
	||  レイアウト位置(行頭からの表示桁位置、折り返しあり行位置) →
	||  物理位置(行頭からのバイト数、折り返し無し行位置)
	*/
	CLogicPoint ptFrom;
	CLogicPoint ptTo;
	LayoutToLogic( edit.sDelRange.GetFrom(), &ptFrom );
	LayoutToLogic( edit.sDelRange.GetTo(), &ptTo );

	/* 指定範囲のデータを置換(削除 & データを挿入)
	  Fromを含む位置からToの直前を含むデータを削除する
	  Fromの位置へテキストを挿入する
	*/
	const auto replacement = CSearchAgent(m_pcDocLineMgr).ReplaceData(
		{ CLogicRange(ptFrom, ptTo), edit.pcmemDeleted, edit.pInsData, edit.nDelSeq },
		m_enableExtendedEol);

	/*--- 変更された行のレイアウト情報を再生成 ---*/
	/* 論理行の指定範囲に該当するレイアウト情報を削除して */
	/* 削除した範囲の直前のレイアウト情報のポインタを返す */

	CLayoutInt	nModifyLayoutLinesOld = CLayoutInt(0);
	CLayout* pLayoutPrev;
	CLogicInt nWork;
	nWork = t_max( replacement.nDeletedLineNum, replacement.nInsLineNum );

	if( pLayoutWork ){
		pLayoutPrev = DeleteLayoutAsLogical(
			pLayoutWork,
			nLineWork,
			ptFrom.GetY2(),
			ptFrom.GetY2() + nWork,
			ptFrom,
			&nModifyLayoutLinesOld
		);

		/* 指定行より後の行のレイアウト情報について、論理行番号を指定行数だけシフトする */
		/* 論理行が削除された場合は０より小さい行数 */
		/* 論理行が挿入された場合は０より大きい行数 */
		if( 0 != replacement.nInsLineNum - replacement.nDeletedLineNum ){
			ShiftLogicalLineNum(
				pLayoutPrev,
				replacement.nInsLineNum - replacement.nDeletedLineNum
			);
		}
	}else{
		pLayoutPrev = m_pLayoutBot;
	}

	/* 指定レイアウト行に対応する論理行の次の論理行から指定論理行数だけ再レイアウトする */
	CLogicInt	nRowNum;
	if( nullptr == pLayoutPrev ){
		if( nullptr == m_pLayoutTop ){
			nRowNum = m_pcDocLineMgr->GetLineCount();
		}else{
			nRowNum = m_pLayoutTop->GetLogicLineNo();
		}
	}
	else{
		if( nullptr == pLayoutPrev->GetNextLayout() ){
			nRowNum =
				m_pcDocLineMgr->GetLineCount() -
				pLayoutPrev->GetLogicLineNo() - CLogicInt(1);
		}else{
			nRowNum =
				pLayoutPrev->m_pNext->GetLogicLineNo() -
				pLayoutPrev->GetLogicLineNo() - CLogicInt(1);
		}
	}

	// 2009.08.28 nasukoji	テキスト最大幅算出用の引数を設定
	const CalTextWidthArg ctwArg{
		edit.sDelRange.GetFrom(),
		edit.sDelRange.GetTo().GetY2() - edit.sDelRange.GetFrom().GetY2(),
		nWork_nLines,
		edit.pInsData && !edit.pInsData->empty()
	};

	/* 指定レイアウト行に対応する論理行の次の論理行から指定論理行数だけ再レイアウトする */
	CLayoutInt nAddInsLineNum;
	const auto modifiedLines = DoLayout_Range(
		pLayoutPrev,
		nRowNum,
		ptFrom,
		nCurrentLineType,
		colorInfo,
		&ctwArg,
		&nAddInsLineNum
	);

	// A fixed line count can still require repainting everything below a wrap change.
	const auto delta = m_nLines - nWork_nLines;
	const auto repaintDelta = delta == 0 ? nModifyLayoutLinesOld - modifiedLines : delta;
	const auto start = edit.sDelRange.GetFrom().GetY2();
	CLayoutPoint next;
	LogicToLayout(replacement.ptNewPos, &next);
	return {repaintDelta, start, modifiedLines + start - 1, next, replacement.nInsSeq,
		next.GetY2() > edit.sDelRange.GetTo().GetY2()};
}
