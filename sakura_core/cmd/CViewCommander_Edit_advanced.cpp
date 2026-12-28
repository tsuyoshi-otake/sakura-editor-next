/*!	@file
@brief CViewCommanderクラスのコマンド(編集系 高度な操作(除単語/行操作))関数群

	2012/12/17	CViewCommander.cpp,CViewCommander_New.cppから分離
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000-2001, jepro, genta, みつ
	Copyright (C) 2001, MIK, Stonee, Misaka, asa-o, novice, hor, YAZAKI
	Copyright (C) 2002, hor, YAZAKI, novice, genta, aroka, Azumaiya, minfu, MIK, oak, すなふき, Moca, ai
	Copyright (C) 2003, MIK, genta, かろと, zenryaku, Moca, ryoji, naoh, KEITA, じゅうじ
	Copyright (C) 2004, isearch, Moca, gis_dur, genta, crayonzen, fotomo, MIK, novice, みちばな, Kazika
	Copyright (C) 2005, genta, novice, かろと, MIK, Moca, D.S.Koba, aroka, ryoji, maru
	Copyright (C) 2006, genta, aroka, ryoji, かろと, fon, yukihane, Moca
	Copyright (C) 2007, ryoji, maru, Uchi
	Copyright (C) 2008, ryoji, nasukoji
	Copyright (C) 2009, ryoji, nasukoji
	Copyright (C) 2010, ryoji
	Copyright (C) 2011, ryoji
	Copyright (C) 2012, Moca, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holders to use this code for other purpose.
*/

#include "StdAfx.h"
#include "CViewCommander.h"
#include "CViewCommander_inline.h"

#include "uiparts/CWaitCursor.h"
#include "util/os.h"
#include <memory>
#include "mem/CMemoryIterator.h"	// @@@ 2002.09.28 YAZAKI
#include "CSelectLang.h"

/* インデント ver1 */
void CViewCommander::Command_INDENT( wchar_t wcChar, EIndentType eIndent )
{
	using namespace WCODE;

#if 1	// ↓ここを残せば選択幅ゼロを最大にする（従来互換挙動）。無くても Command_INDENT() ver0 が適切に動作するように変更されたので、削除しても特に不都合にはならない。
	// From Here 2001.12.03 hor
	/* SPACEorTABインンデントで矩形選択桁がゼロの時は選択範囲を最大にする */
	//	Aug. 14, 2005 genta 折り返し幅をLayoutMgrから取得するように
	if( INDENT_NONE != eIndent && m_pCommanderView->GetSelectionInfo().IsBoxSelecting() && GetSelect().GetFrom().x==GetSelect().GetTo().x ){
		m_pCommanderView->GetSelectionInfo().SetSelectionRangeToX( GetDocument()->m_cLayoutMgr.GetMaxLineLayout() );
		m_pCommanderView->RedrawAll();
		return;
	}
	// To Here 2001.12.03 hor
#endif
	Command_INDENT( &wcChar, CLogicInt(1), eIndent );
	return;
}

/* インデント ver0 */
/*
	選択された各行の範囲の直前に、与えられた文字列( pData )を挿入する。
	@param eIndent インデントの種別
*/
void CViewCommander::Command_INDENT( const wchar_t* const pData, const CLogicInt nDataLen, EIndentType eIndent )
{
	if( nDataLen <= 0 ) return;

	CLayoutRange sSelectOld;		//範囲選択
	CLayoutPoint ptInserted;		//挿入後の挿入位置
	const struct IsIndentCharSpaceTab{
		IsIndentCharSpaceTab(){}
		bool operator()( const wchar_t ch ) const
		{ return ch == WCODE::SPACE || ch == WCODE::TAB; }
	} IsIndentChar;
	struct SSoftTabData {
		SSoftTabData( CLayoutXInt nTab, int width ) : m_nTab((Int)nTab), m_nXWidth(width - 1), m_nSpWidth(width) {}
		operator const wchar_t* ()
		{
			if (m_spaces.empty()) m_spaces.assign(m_nTab, WCODE::SPACE);
			return m_spaces.c_str();
		}
		// TAB=4 だとしても、TAB="x"幅*4 なのでSPとは幅が違うので、PPFontだとレイアウト上は桁が一致しません
		// @see CConvert_TabToSpace::DoConvert() convert/CConvert_TabToSpace.cpp
		// とりあえずCMemoryIterator/CLayoutMgr::GetActualTabSpace互換で計算してx幅での個数分を追加する
		// nColまでの文字のGetKetaOfCharとGetTabSpaceKetasを使うとTAB指定文字数分になる
		int Len( CLayoutInt nCol ) { return (m_nTab + m_nXWidth - ((Int)nCol + m_nXWidth) % m_nTab) / m_nSpWidth; }
	private:
		std::wstring m_spaces;
		int m_nTab;
		int m_nXWidth;
		int m_nSpWidth;
	} stabData( GetDocument()->m_cLayoutMgr.GetTabSpace(), GetDocument()->m_cLayoutMgr.GetWidthPerKeta() );

	const bool bSoftTab = ( eIndent == INDENT_TAB && m_pCommanderView->m_pTypeData->Indentation().InsertsSpaces() );
	GetDocument()->m_cDocEditor.SetModified(true,true);	//	Jan. 22, 2002 genta

	if( !m_pCommanderView->GetSelectionInfo().IsTextSelected() ){			/* テキストが選択されているか */
		if( INDENT_NONE != eIndent && !bSoftTab ){
			// ※矩形選択ではないので Command_WCHAR から呼び戻しされるようなことはない
			Command_WCHAR( pData[0] );	// 1文字入力
		}
		else{
			// ※矩形選択ではないのでここへ来るのは実際にはソフトタブのときだけ
			if( bSoftTab && !m_pCommanderView->IsInsMode() ){
				DelCharForOverwrite(pData, nDataLen);
			}
			m_pCommanderView->InsertData_CEditView(
				GetCaret().GetCaretLayoutPos(),
				!bSoftTab? pData: stabData,
				!bSoftTab? nDataLen: stabData.Len(GetCaret().GetCaretLayoutPos().GetX2()),
				&ptInserted,
				true
			);
			GetCaret().MoveCursor( ptInserted, true );
			GetCaret().RememberCurrentColumn();
		}
		return;
	}
	const bool bDrawSwitchOld = m_pCommanderView->SetDrawSwitch(false);	// 2002.01.25 hor
	/* 矩形範囲選択中か */
	if( m_pCommanderView->GetSelectionInfo().IsBoxSelecting() ){
// 2012.10.31 Moca 上書きモードのときの選択範囲削除をやめる
// 2014.06.02 Moca 旧仕様を選べるように
		if( m_pCommanderView->ViewSettings().m_sEdit.m_bOverWriteBoxDelete ){
			// From Here 2001.12.03 hor
			/* 上書モードのときは選択範囲削除 */
			if( ! m_pCommanderView->IsInsMode() /* Oct. 2, 2005 genta */){
				sSelectOld = GetSelect();
				m_pCommanderView->DeleteData( false );
				m_pCommanderView->GetSelectionInfo().ReplaceSelectionRange(sSelectOld);
				m_pCommanderView->GetSelectionInfo().SetBoxSelect(true);
			}
			// To Here 2001.12.03 hor
		}

		/* 2点を対角とする矩形を求める */
		CLayoutRange rcSel;
		TwoPointToRange(
			&rcSel,
			GetSelect().GetFrom(),	// 範囲選択開始
			GetSelect().GetTo()		// 範囲選択終了
		);
		/* 現在の選択範囲を非選択状態に戻す */
		m_pCommanderView->GetSelectionInfo().DisableSelectArea( false/*true 2002.01.25 hor*/ );

		/*
			文字を直前に挿入された文字が、それにより元の位置からどれだけ後ろにずれたか。
			これに従い矩形選択範囲を後ろにずらす。
		*/
		CLayoutInt minOffset( -1 );
		/*
			■全角文字の左側の桁揃えについて
			(1) eIndent == INDENT_TAB のとき
				選択範囲がタブ境界にあるときにタブを入力すると、全角文字の前半が選択範囲から
				はみ出している行とそうでない行でタブの幅が、1から設定された最大までと大きく異なり、
				最初に選択されていた文字を選択範囲内にとどめておくことができなくなる。
				最初は矩形選択範囲内にきれいに収まっている行にはタブを挿入せず、ちょっとだけはみ
				出している行にだけタブを挿入することとし、それではどの行にもタブが挿入されない
				とわかったときはやり直してタブを挿入する。
			(2) eIndent == INDENT_SPACE のとき（※従来互換的な動作）
				幅1で選択している場合のみ全角文字の左側を桁揃えする。
				最初は矩形選択範囲内にきれいに収まっている行にはスペースを挿入せず、ちょっとだけはみ
				出している行にだけスペースを挿入することとし、それではどの行にもスペースが挿入されない
				とわかったときはやり直してスペースを挿入する。
		*/
		bool alignFullWidthChar = eIndent == INDENT_TAB && 0 == rcSel.GetFrom().x % this->GetDocument()->m_cLayoutMgr.GetTabSpace();
#if 1	// ↓ここを残せば選択幅1のSPACEインデントで全角文字を揃える機能(2)が追加される。
		alignFullWidthChar = alignFullWidthChar || (eIndent == INDENT_SPACE && 1 == rcSel.GetTo().x - rcSel.GetFrom().x);
#endif
		CWaitCursor cWaitCursor( m_pCommanderView->GetHwnd(), 1000 < rcSel.GetTo().y - rcSel.GetFrom().y );
		CEditView::EditProgress progress(*m_pCommanderView, cWaitCursor.IsEnable());
		for( bool insertionWasDone = false; ; alignFullWidthChar = false ) {
			minOffset = CLayoutInt( -1 );
			for( CLayoutInt nLineNum = rcSel.GetFrom().y; nLineNum <= rcSel.GetTo().y; ++nLineNum ){
				const CLayout* pcLayout = GetDocument()->m_cLayoutMgr.SearchLineByLayoutY( nLineNum );
				//	Nov. 6, 2002 genta NULLチェック追加
				//	これがないとEOF行を含む矩形選択中の文字列入力で落ちる
				// Every unvisited endpoint starts at column zero, including the
				// virtual line after EOF and an unset selection coordinate.
				CLogicInt nIdxFrom(0), nIdxTo(0);
				CLayoutInt xLayoutFrom(0), xLayoutTo(0);
				bool reachEndOfLayout = !pcLayout;
				if( pcLayout ) {
					/* 指定された桁に対応する行のデータ内の位置を調べる */
					auto it = GetDocument()->m_cLayoutMgr.CreateCMemoryIterator(pcLayout);
					// The selected columns are ordered. Continue scanning from the first
					// result to resolve the second without a table of output pointers.
					const auto locate = [&](CLayoutInt column, CLogicInt& index, CLayoutInt& layoutX) {
						for (; !it.end(); it.addDelta()) {
							if (column == it.getColumn()) break;
							it.scanNext();
							if (column < it.getColumn() + it.getColumnDelta()) break;
						}
						index = it.getIndex();
						layoutX = it.getColumn();
					};
					if (rcSel.GetFrom().x >= 0) {
						locate(rcSel.GetFrom().x, nIdxFrom, xLayoutFrom);
						if (rcSel.GetTo().x >= 0) locate(rcSel.GetTo().x, nIdxTo, xLayoutTo);
					}
					reachEndOfLayout = it.end();
				}
				const bool emptyLine = ! pcLayout || 0 == pcLayout->GetLengthWithoutEOL();
				const bool selectionIsOutOfLine = reachEndOfLayout && (
					(pcLayout && pcLayout->GetLayoutEol().IsValid()) ? xLayoutFrom == xLayoutTo : xLayoutTo < rcSel.GetFrom().x
				);

				// 入力文字の挿入位置
				const CLayoutPoint ptInsert( selectionIsOutOfLine ? rcSel.GetFrom().x : xLayoutFrom, nLineNum );

				/* TABやスペースインデントの時 */
				if( INDENT_NONE != eIndent ) {
					if( emptyLine || selectionIsOutOfLine ) {
						continue; // インデント文字をインデント対象が存在しない部分(改行文字の後ろや空行)に挿入しない。
					}
					/*
						入力がインデント用の文字のとき、ある条件で入力文字を挿入しないことで
						インデントを揃えることができる。
						http://sakura-editor.sourceforge.net/cgi-bin/cyclamen/cyclamen.cgi?log=dev&v=4103
					*/
					if( nIdxFrom == nIdxTo // 矩形選択範囲の右端までに範囲の左端にある文字の末尾が含まれておらず、
						&& IsIndentChar( pcLayout->GetPtr()[nIdxFrom] ) // その、末尾の含まれていない文字がインデント文字であり、
						&& rcSel.GetFrom().x < rcSel.GetTo().x // 幅0矩形選択ではない(<<互換性とインデント文字挿入の使い勝手のために除外する)とき。
					) {
						continue;
					}
					/*
						全角文字の左側の桁揃え
					*/
					if( alignFullWidthChar
						&& (ptInsert.x == rcSel.GetFrom().x || IsIndentChar( pcLayout->GetPtr()[nIdxFrom] ))
					) {	// 文字の左側が範囲にぴったり収まっている
						minOffset = CLayoutInt(0);
						continue;
					}
				}

				/* 現在位置にデータを挿入 */
				m_pCommanderView->InsertData_CEditView(
					ptInsert,
					!bSoftTab? pData: stabData,
					!bSoftTab? nDataLen: stabData.Len(ptInsert.x),
					&ptInserted,
					false
				);
				insertionWasDone = true;
				minOffset = t_min(
					0 <= minOffset ? minOffset : this->GetDocument()->m_cLayoutMgr.GetMaxLineLayout(),
					ptInsert.x <= ptInserted.x ? ptInserted.x - ptInsert.x : t_max( CLayoutInt(0), this->GetDocument()->m_cLayoutMgr.GetMaxLineLayout() - ptInsert.x)
				);

				GetCaret().MoveCursor( ptInserted, false );
				GetCaret().RememberCurrentColumn();

				progress.Update((Int)nLineNum, (Int)rcSel.GetTo().y);
			}
			if( insertionWasDone || !alignFullWidthChar ) {
				break; // ループの必要はない。(1.文字の挿入が行われたから。2.そうではないが文字の挿入を控えたせいではないから)
			}
		}

		progress.Finish();

		// 挿入された文字の分だけ選択範囲を後ろにずらし、rcSelにセットする。
		if( 0 < minOffset ) {
			rcSel.GetFromPointer()->x = t_min( rcSel.GetFrom().x + minOffset, this->GetDocument()->m_cLayoutMgr.GetMaxLineLayout() );
			rcSel.GetToPointer()->x = t_min( rcSel.GetTo().x + minOffset, this->GetDocument()->m_cLayoutMgr.GetMaxLineLayout() );
		}

		/* カーソルを移動 */
		GetCaret().MoveCursor( rcSel.GetFrom(), true );
		GetCaret().RememberCurrentColumn();

		if( !m_pCommanderView->m_bDoing_UndoRedo ){	/* アンドゥ・リドゥの実行中か */
			/* 操作の追加 */
			GetOpeBlk()->AppendOpe(
				std::make_unique<CMoveCaretOpe>(
					GetCaret().GetCaretLogicPos()	// 操作前後のキャレット位置
				)
			);
		}
		m_pCommanderView->GetSelectionInfo().SetSelectionRangeFrom(rcSel.GetFrom());	//範囲選択開始位置
		m_pCommanderView->GetSelectionInfo().SetSelectionRangeTo(rcSel.GetTo());		//範囲選択終了位置
		m_pCommanderView->GetSelectionInfo().SetBoxSelect(true);
	}
	else if( GetSelect().IsLineOne() ){	// 通常選択(1行内)
		if( INDENT_NONE != eIndent && !bSoftTab ){
			// ※矩形選択ではないので Command_WCHAR から呼び戻しされるようなことはない
			Command_WCHAR( pData[0] );	// 1文字入力
		}
		else{
			// ※矩形選択ではないのでここへ来るのは実際にはソフトタブのときだけ
			m_pCommanderView->DeleteData( false );
			m_pCommanderView->InsertData_CEditView(
				GetCaret().GetCaretLayoutPos(),
				!bSoftTab? pData: stabData,
				!bSoftTab? nDataLen: stabData.Len(GetCaret().GetCaretLayoutPos().GetX2()),
				&ptInserted,
				false
			);
			GetCaret().MoveCursor( ptInserted, true );
			GetCaret().RememberCurrentColumn();
		}
	}
	else{	// 通常選択(複数行)
		sSelectOld.SetFrom(CLayoutPoint(CLayoutInt(0),GetSelect().GetFrom().y));
		sSelectOld.SetTo  (CLayoutPoint(CLayoutInt(0),GetSelect().GetTo().y  ));
		if( GetSelect().GetTo().x > 0 ){
			++sSelectOld.GetToPointer()->y;
		}

		// 現在の選択範囲を非選択状態に戻す
		m_pCommanderView->GetSelectionInfo().DisableSelectArea( false );

		CWaitCursor cWaitCursor( m_pCommanderView->GetHwnd(), 1000 < sSelectOld.GetTo().GetY2() - sSelectOld.GetFrom().GetY2() );
		CEditView::EditProgress progress(*m_pCommanderView, cWaitCursor.IsEnable());

		for( CLayoutInt i = sSelectOld.GetFrom().GetY2(); i < sSelectOld.GetTo().GetY2(); ++i ){
			CLayoutInt nLineCountPrev = GetDocument()->m_cLayoutMgr.GetLineCount();
			const CLayout* pcLayout = GetDocument()->m_cLayoutMgr.SearchLineByLayoutY( i );
			if( nullptr == pcLayout ||						//	テキストが無いEOLの行は無視
				pcLayout->GetLogicOffset() > 0 ||				//	折り返し行は無視
				pcLayout->GetLengthWithoutEOL() == 0 ){	//	改行のみの行は無視する。
				continue;
			}

			/* カーソルを移動 */
			GetCaret().MoveCursor( CLayoutPoint(CLayoutInt(0), i), false );
			GetCaret().RememberCurrentColumn();

			/* 現在位置にデータを挿入 */
			m_pCommanderView->InsertData_CEditView(
				CLayoutPoint(CLayoutInt(0),i),
				!bSoftTab? pData: stabData,
				!bSoftTab? nDataLen: stabData.Len(CLayoutInt(0)),
				&ptInserted,
				false
			);
			/* カーソルを移動 */
			GetCaret().MoveCursor( ptInserted, false );
			GetCaret().RememberCurrentColumn();

			if ( nLineCountPrev != GetDocument()->m_cLayoutMgr.GetLineCount() ){
				//	行数が変化した!!
				sSelectOld.GetToPointer()->y += GetDocument()->m_cLayoutMgr.GetLineCount() - nLineCountPrev;
			}
			progress.Update((Int)i, (Int)sSelectOld.GetTo().GetY());
		}

		progress.Finish();

		m_pCommanderView->GetSelectionInfo().ReplaceSelectionRange(sSelectOld);

		// From Here 2001.12.03 hor
		GetCaret().MoveCursor( GetSelect().GetTo(), true );
		GetCaret().RememberCurrentColumn();
		if( !m_pCommanderView->m_bDoing_UndoRedo ){	/* アンドゥ・リドゥの実行中か */
			GetOpeBlk()->AppendOpe(
				std::make_unique<CMoveCaretOpe>(
					GetCaret().GetCaretLogicPos()	// 操作前後のキャレット位置
				)
			);
		}
		// To Here 2001.12.03 hor
	}
	/* 再描画 */
	m_pCommanderView->SetDrawSwitch(bDrawSwitchOld);	// 2002.01.25 hor
	m_pCommanderView->RedrawAll();			// 2002.01.25 hor	// 2009.07.25 ryoji Redraw()->RedrawAll()
	return;
}

/* 逆インデント */
void CViewCommander::Command_UNINDENT( wchar_t wcChar )
{
	//	Aug. 9, 2003 genta
	//	選択されていない場合に逆インデントした場合に
	//	注意メッセージを出す
	if( !m_pCommanderView->GetSelectionInfo().IsTextSelected() ){	/* テキストが選択されているか */
		EIndentType eIndent;
		switch( wcChar ){
		case WCODE::TAB:
			eIndent = INDENT_TAB;	// ※[SPACEの挿入]オプションが ON ならソフトタブにする（Wiki BugReport/66）
			break;
		case WCODE::SPACE:
			eIndent = INDENT_SPACE;
			break;
		default:
			eIndent = INDENT_NONE;
		}
		Command_INDENT( wcChar, eIndent );
		m_pCommanderView->SendStatusMessage(LS(STR_ERR_UNINDENT1));
		return;
	}

	/* 矩形範囲選択中か */
	if( m_pCommanderView->GetSelectionInfo().IsBoxSelecting() ){
		ErrorBeep();
//**********************************************
//	 箱型逆インデントについては、保留とする (1998.10.22)
//**********************************************
	}
	else{
		GetDocument()->m_cDocEditor.SetModified(true,true);	//	Jan. 22, 2002 genta

		CLayoutRange sSelectOld;	//範囲選択
		sSelectOld.SetFrom(CLayoutPoint(CLayoutInt(0),GetSelect().GetFrom().y));
		sSelectOld.SetTo  (CLayoutPoint(CLayoutInt(0),GetSelect().GetTo().y  ));
		if( GetSelect().GetTo().x > 0 ){
			++sSelectOld.GetToPointer()->y;
		}

		/* 現在の選択範囲を非選択状態に戻す */
		m_pCommanderView->GetSelectionInfo().DisableSelectArea( false );

		CWaitCursor cWaitCursor( m_pCommanderView->GetHwnd(), 1000 < sSelectOld.GetTo().GetY() - sSelectOld.GetFrom().GetY() );
		CEditView::EditProgress progress(*m_pCommanderView, cWaitCursor.IsEnable());

		CLogicInt		nDelLen;
		for( CLayoutInt i = sSelectOld.GetFrom().GetY2(); i < sSelectOld.GetTo().GetY2(); ++i ){
			CLayoutInt nLineCountPrev = GetDocument()->m_cLayoutMgr.GetLineCount();

			const CLayout*	pcLayout;
			CLogicInt		nLineLen;
			const wchar_t*	pLine = GetDocument()->m_cLayoutMgr.GetLineStr( i, &nLineLen, &pcLayout );
			if( nullptr == pcLayout || pcLayout->GetLogicOffset() > 0 ){ //折り返し以降の行はインデント処理を行わない
				continue;
			}

			if( WCODE::TAB == wcChar ){
				if( pLine[0] == wcChar ){
					nDelLen = CLogicInt(1);
				}
				else{
					//削り取る半角スペース数 (1～タブ幅分) -> nDelLen
					CLogicInt i2;
					CLogicInt nTabSpaces = CLogicInt((Int)GetDocument()->m_cLayoutMgr.GetTabSpaceKetas());
					for( i2 = CLogicInt(0); i2 < nLineLen; ++i2 ){
						if( WCODE::SPACE != pLine[i2] ){
							break;
						}
						//	Sep. 23, 2002 genta LayoutMgrの値を使う
						if( i2 >= nTabSpaces ){
							break;
						}
					}
					if( 0 == i2 ){
						continue;
					}
					nDelLen = i2;
				}
			}
			else{
				if( pLine[0] != wcChar ){
					continue;
				}
				nDelLen = CLogicInt(1);
			}

			/* カーソルを移動 */
			GetCaret().MoveCursor( CLayoutPoint(CLayoutInt(0), i), false );
			GetCaret().RememberCurrentColumn();

			/* 指定位置の指定長データ削除 */
			m_pCommanderView->DeleteData2(
				CLayoutPoint(CLayoutInt(0),i),
				nDelLen,	// 2001.12.03 hor
				nullptr
			);
			if ( nLineCountPrev != GetDocument()->m_cLayoutMgr.GetLineCount() ){
				//	行数が変化した!!
				sSelectOld.GetToPointer()->y += GetDocument()->m_cLayoutMgr.GetLineCount() - nLineCountPrev;
			}
			progress.Update((Int)i, (Int)sSelectOld.GetTo().GetY());
		}
		progress.Finish();
		m_pCommanderView->GetSelectionInfo().ReplaceSelectionRange(sSelectOld);	//範囲選択

		// From Here 2001.12.03 hor
		GetCaret().MoveCursor( GetSelect().GetTo(), true );
		GetCaret().RememberCurrentColumn();
		if( !m_pCommanderView->m_bDoing_UndoRedo ){	/* アンドゥ・リドゥの実行中か */
			GetOpeBlk()->AppendOpe(
				std::make_unique<CMoveCaretOpe>(
					GetCaret().GetCaretLogicPos()	// 操作前後のキャレット位置
				)
			);
		}
		// To Here 2001.12.03 hor
	}

	/* 再描画 */
	m_pCommanderView->RedrawAll();	// 2002.01.25 hor	// 2009.07.25 ryoji Redraw()->RedrawAll()
}

//	from CViewCommander_New.cpp
/*! TRIM Step1
	非選択時はカレント行を選択して m_pCommanderView->ConvSelectedArea → ConvMemory へ
	@author hor
	@date 2001.12.03 hor 新規作成
*/
void CViewCommander::Command_TRIM(
	BOOL bLeft	//!<  [in] FALSE: 右TRIM / それ以外: 左TRIM
)
{
	bool bBeDisableSelectArea = false;
	CViewSelect& cViewSelect = m_pCommanderView->GetSelectionInfo();

	if(!cViewSelect.IsTextSelected()){	//	非選択時は行選択に変更
		cViewSelect.SetSelectionRangeFrom(
			CLayoutPoint(
				CLayoutInt(0),
				GetCaret().GetCaretLayoutPos().GetY()
			)
		);
		cViewSelect.SetSelectionRangeTo(
			CLayoutPoint(
				GetDocument()->m_cLayoutMgr.GetMaxLineLayout(),
				GetCaret().GetCaretLayoutPos().GetY()
			)
		);
		bBeDisableSelectArea = true;
	}

	if(bLeft){
		m_pCommanderView->ConvSelectedArea( F_LTRIM );
	}
	else{
		m_pCommanderView->ConvSelectedArea( F_RTRIM );
	}

	if(bBeDisableSelectArea)
		cViewSelect.DisableSelectArea( true );
}

//	from CViewCommander_New.cpp
/*!	物理行のソートに使う構造体*/
class LineSortEntry final {
public:
	LineSortEntry(const CNativeW& line, CStringRef key) : m_line(&line), m_key(key) {}
	const CNativeW& Line() const noexcept { return *m_line; }
	const CStringRef& Key() const noexcept { return m_key; }

private:
	const CNativeW* m_line;
	CStringRef m_key;
};

inline int CNativeW_comp(const CNativeW& lhs, const CNativeW& rhs )
{
	// 比較長には終端NULを含めないといけない
	return wmemcmp(lhs.GetStringPtr(), rhs.GetStringPtr(),
			t_min(lhs.GetStringLength() + 1, rhs.GetStringLength() + 1));
}

/*!	物理行のソートに使う関数(昇順) */
bool SortByLineAsc (const LineSortEntry& lhs, const LineSortEntry& rhs) {return CNativeW_comp(lhs.Line(), rhs.Line()) < 0;}

/*!	物理行のソートに使う関数(降順) */
bool SortByLineDesc(const LineSortEntry& lhs, const LineSortEntry& rhs) {return CNativeW_comp(lhs.Line(), rhs.Line()) > 0;}

inline int CStringRef_comp(const CStringRef& c1, const CStringRef& c2)
{
	int ret = wmemcmp(c1.GetPtr(), c2.GetPtr(), t_min(c1.GetLength(), c2.GetLength()));
	if( ret == 0 ){
		return c1.GetLength() - c2.GetLength();
	}
	return ret;
}

/*!	物理行のソートに使う関数(昇順) */
bool SortByKeyAsc(const LineSortEntry& lhs, const LineSortEntry& rhs)  {return CStringRef_comp(lhs.Key(), rhs.Key()) < 0 ;}

/*!	物理行のソートに使う関数(降順) */
bool SortByKeyDesc(const LineSortEntry& lhs, const LineSortEntry& rhs) {return CStringRef_comp(lhs.Key(), rhs.Key()) > 0 ;}

/*!	@brief 物理行のソート

	非選択時は何も実行しない．矩形選択時は、その範囲をキーにして物理行をソート．
	
	@note とりあえず改行コードを含むデータをソートしているので、
	ファイルの最終行はソート対象外にしています
	@author hor
	@date 2001.12.03 hor 新規作成
	@date 2001.12.21 hor 選択範囲の調整ロジックを訂正
	@date 2010.07.27 行ソートでコピーを減らす/NULより後ろも比較対照に
	@date 2013.06.19 Moca 矩形選択時最終行に改行がない場合は付加+ソート後の最終行の改行を削除
*/
void CViewCommander::Command_SORT(BOOL bAsc)	//bAsc:TRUE=昇順,FALSE=降順
{
	CLayoutRange sRangeA;
	CLogicRange sSelectOld;

	int			nColumnFrom, nColumnTo;
	CLayoutInt	nCF(0), nCT(0);
	CLayoutInt	nCaretPosYOLD;
	bool		bBeginBoxSelectOld;
	int			j;
	std::vector<LineSortEntry> sta;

	if( !m_pCommanderView->GetSelectionInfo().IsTextSelected() ){			/* テキストが選択されているか */
		return;
	}

	if( m_pCommanderView->GetSelectionInfo().IsBoxSelecting() ){
		sRangeA=m_pCommanderView->GetSelectionInfo().GetSelectionRange();
		if( m_pCommanderView->GetSelectionInfo().GetSelectionRange().GetFrom().x==m_pCommanderView->GetSelectionInfo().GetSelectionRange().GetTo().x ){
			//	Aug. 14, 2005 genta 折り返し幅をLayoutMgrから取得するように
			m_pCommanderView->GetSelectionInfo().SetSelectionRangeToX( GetDocument()->m_cLayoutMgr.GetMaxLineLayout() );
		}
		if(m_pCommanderView->GetSelectionInfo().GetSelectionRange().GetFrom().x<m_pCommanderView->GetSelectionInfo().GetSelectionRange().GetTo().x){
			nCF=m_pCommanderView->GetSelectionInfo().GetSelectionRange().GetFrom().GetX2();
			nCT=m_pCommanderView->GetSelectionInfo().GetSelectionRange().GetTo().GetX2();
		}else{
			nCF=m_pCommanderView->GetSelectionInfo().GetSelectionRange().GetTo().GetX2();
			nCT=m_pCommanderView->GetSelectionInfo().GetSelectionRange().GetFrom().GetX2();
		}
	}
	bBeginBoxSelectOld=m_pCommanderView->GetSelectionInfo().IsBoxSelecting();
	nCaretPosYOLD=GetCaret().GetCaretLayoutPos().GetY();
	GetDocument()->m_cLayoutMgr.LayoutToLogic(
		m_pCommanderView->GetSelectionInfo().GetSelectionRange(),
		&sSelectOld
	);

	if( bBeginBoxSelectOld ){
		++sSelectOld.GetToPointer()->y;
	}
	else{
		// カーソル位置が行頭じゃない ＆ 選択範囲の終端に改行コードがある場合は
		// その行も選択範囲に加える
		if ( sSelectOld.GetTo().x > 0 ) {
			// 2006.03.31 Moca nSelectLineToOldは、物理行なのでLayout系からDocLine系に修正
			const CDocLine* pcDocLine = GetDocument()->m_cDocLineMgr.GetLine( sSelectOld.GetTo().GetY2() );
			if( nullptr != pcDocLine && pcDocLine->GetEol().IsValid() ){
				++sSelectOld.GetToPointer()->y;
			}
		}
	}
	sSelectOld.SetFromX(CLogicInt(0));
	sSelectOld.SetToX(CLogicInt(0));

	//行選択されてない
	if(sSelectOld.IsLineOne()){
		return;
	}

	sta.reserve(sSelectOld.GetTo().GetY2() - sSelectOld.GetFrom().GetY2() );
	for( CLogicInt i = sSelectOld.GetFrom().GetY2(); i < sSelectOld.GetTo().y; ++i ){
		const CDocLine* pcDocLine = GetDocument()->m_cDocLineMgr.GetLine( i );
		const CNativeW& cmemLine = pcDocLine->_GetDocLineDataWithEOL();
		const wchar_t* pLine = cmemLine.GetStringPtr();
		CLogicInt nLineLenWithoutEOL = pcDocLine->GetLengthWithoutEOL();
		if( nullptr == pLine ) continue;
		CStringRef key{};
		if( bBeginBoxSelectOld ){
			nColumnFrom = m_pCommanderView->LineColumnToIndex( pcDocLine, nCF );
			nColumnTo   = m_pCommanderView->LineColumnToIndex( pcDocLine, nCT );
			if(nColumnTo<nLineLenWithoutEOL){	// BOX選択範囲の右端が行内に収まっている場合
				// 2006.03.31 genta std::string::assignを使って一時変数削除
				key = CStringRef( &pLine[nColumnFrom], nColumnTo-nColumnFrom );
			}else if(nColumnFrom<nLineLenWithoutEOL){	// BOX選択範囲の右端が行末より右にはみ出している場合
				key = CStringRef( &pLine[nColumnFrom], nLineLenWithoutEOL-nColumnFrom );
			}else{
				// 選択範囲の左端もはみ出している==データなし
				key = CStringRef( L"", 0 );
			}
		}
		sta.emplace_back(cmemLine, key);
	}
	const wchar_t* pStrLast = nullptr; // 最後の行に改行がなければそのポインタ
	if( !sta.empty() ){
		pStrLast = sta.back().Line().GetStringPtr();
		int nlen = sta.back().Line().GetStringLength();
		if( 0 < nlen ){
			if( WCODE::IsLineDelimiter(pStrLast[nlen-1], m_pCommanderView->ViewSettings().m_sEdit.m_bEnableExtEol) ){
				pStrLast = nullptr;
			}
		}
	}
	if( bBeginBoxSelectOld ){
		if(bAsc){
			std::stable_sort(sta.begin(), sta.end(), SortByKeyAsc);
		}else{
			std::stable_sort(sta.begin(), sta.end(), SortByKeyDesc);
		}
	}else{
		if(bAsc){
			std::stable_sort(sta.begin(), sta.end(), SortByLineAsc);
		}else{
			std::stable_sort(sta.begin(), sta.end(), SortByLineDesc);
		}
	}
	COpeLineData repData;
	j=(int)sta.size();
	repData.reserve(sta.size());
	int opeSeq = GetDocument()->m_cDocEditor.History().GetNextSeq();
	for (int i=0; i<j; i++){
		const auto& source = sta[i].Line();
		CNativeW text(source.GetStringPtr(), source.GetStringLength());
		if( pStrLast == source.GetStringPtr() ){
			// 元最終行に改行がないのでつける
			CEol cWork = GetDocument()->m_cDocEditor.GetNewLineCode();
			text.AppendString(cWork.GetValue2(), cWork.GetLen());
		}
		if( pStrLast && i + 1 == j ){
			// 最終行の改行を削除
			int length = text.GetStringLength();
			const bool extEol = m_pCommanderView->ViewSettings().m_sEdit.m_bEnableExtEol;
			while( 0 < length && WCODE::IsLineDelimiter(text[length - 1], extEol) ){
				--length;
			}
			text._SetStringLength(length);
		}
		repData.emplace_back(std::move(text), opeSeq);
	}

	CLayoutRange sSelectOld_Layout;
	GetDocument()->m_cLayoutMgr.LogicToLayout(sSelectOld, &sSelectOld_Layout);
	m_pCommanderView->ReplaceData_CEditView3(
		sSelectOld_Layout,
		nullptr,
		&repData,
		false,
		m_pCommanderView->m_bDoing_UndoRedo?nullptr:GetOpeBlk(),
		opeSeq,
		nullptr
	);

	//	選択エリアの復元
	if(bBeginBoxSelectOld){
		m_pCommanderView->GetSelectionInfo().SetBoxSelect(bBeginBoxSelectOld);
		m_pCommanderView->GetSelectionInfo().ReplaceSelectionRange(sRangeA);
	}else{
		m_pCommanderView->GetSelectionInfo().ReplaceSelectionRange(sSelectOld_Layout);
	}
	if(nCaretPosYOLD==m_pCommanderView->GetSelectionInfo().GetSelectionRange().GetFrom().y || m_pCommanderView->GetSelectionInfo().IsBoxSelecting() ) {
		GetCaret().MoveCursor( m_pCommanderView->GetSelectionInfo().GetSelectionRange().GetFrom(), true );
	}else{
		GetCaret().MoveCursor( m_pCommanderView->GetSelectionInfo().GetSelectionRange().GetTo(), true );
	}
	GetCaret().RememberCurrentColumn();
	if( !m_pCommanderView->m_bDoing_UndoRedo ){	/* アンドゥ・リドゥの実行中か */
		GetOpeBlk()->AppendOpe(
			std::make_unique<CMoveCaretOpe>(
				GetCaret().GetCaretLogicPos()	// 操作前後のキャレット位置
			)
		);
	}
	m_pCommanderView->RedrawAll();
}

//	from CViewCommander_New.cpp
/*! @brief 物理行のマージ

	連続する物理行で内容が同一の物を1行にまとめます．
	
	矩形選択時はなにも実行しません．
	
	@note 改行コードを含むデータを比較しているので、
	ファイルの最終行はソート対象外にしています
	
	@author hor
	@date 2001.12.03 hor 新規作成
	@date 2001.12.21 hor 選択範囲の調整ロジックを訂正
*/
void CViewCommander::Command_MERGE(void)
{
	CLayoutInt		nCaretPosYOLD;
	const wchar_t*	pLinew;
	CLogicInt		nLineLen;
	int			j;
	CLayoutInt		nMergeLayoutLines;

	if( !m_pCommanderView->GetSelectionInfo().IsTextSelected() ){			/* テキストが選択されているか */
		return;
	}
	if( m_pCommanderView->GetSelectionInfo().IsBoxSelecting() ){
		return;
	}

	nCaretPosYOLD=GetCaret().GetCaretLayoutPos().GetY();
	CLogicRange sSelectOld; //範囲選択
	GetDocument()->m_cLayoutMgr.LayoutToLogic(
		m_pCommanderView->GetSelectionInfo().GetSelectionRange(),
		&sSelectOld
	);

	// 2001.12.21 hor
	// カーソル位置が行頭じゃない ＆ 選択範囲の終端に改行コードがある場合は
	// その行も選択範囲に加える
	if ( sSelectOld.GetTo().x > 0 ) {
#if 0
		const CLayout* pcLayout=GetDocument()->m_cLayoutMgr.SearchLineByLayoutY(m_pCommanderView->GetSelectionInfo().GetSelectionRange().GetTo().GetY2()); //2007.10.09 kobake 単位混在バグ修正
		if( NULL != pcLayout && pcLayout->GetLayoutEol().IsValid() ){
			sSelectOld.GetToPointer()->y++;
			//sSelectOld.GetTo().y++;
		}
#else
		// 2010.08.22 Moca ソートと仕様を合わせる
		const CDocLine* pcDocLine = GetDocument()->m_cDocLineMgr.GetLine( sSelectOld.GetTo().GetY2() );
		if( nullptr != pcDocLine && pcDocLine->GetEol().IsValid() ){
			++sSelectOld.GetToPointer()->y;
		}
#endif
	}

	sSelectOld.SetFromX(CLogicInt(0));
	sSelectOld.SetToX(CLogicInt(0));

	//行選択されてない
	if(sSelectOld.IsLineOne()){
		return;
	}

	j=GetDocument()->m_cDocLineMgr.GetLineCount();
	nMergeLayoutLines = GetDocument()->m_cLayoutMgr.GetLineCount();

	CLayoutRange sSelectOld_Layout;
	GetDocument()->m_cLayoutMgr.LogicToLayout(sSelectOld, &sSelectOld_Layout);

	// 2010.08.22 NUL対応修正
	std::vector<CStringRef> lineArr;
	pLinew=nullptr;
	int nLineLenw = 0;
	bool bMerge = false;
	lineArr.reserve(sSelectOld.GetTo().y - sSelectOld.GetFrom().GetY2());
	for( CLogicInt i = sSelectOld.GetFrom().GetY2(); i < sSelectOld.GetTo().y; ++i ){
		const wchar_t*	pLine = CDocLine::GetDocLineStrWithEOL_Safe(GetDocument()->m_cDocLineMgr.GetLine(i), &nLineLen);
		if( nullptr == pLine ) continue;
		if( nullptr == pLinew || nLineLen != nLineLenw || wmemcmp(pLine, pLinew, nLineLen) ){
			lineArr.push_back( CStringRef(pLine, nLineLen) );
		}else{
			bMerge = true;
		}
		pLinew=pLine;
		nLineLenw=nLineLen;
	}
	if( bMerge ){
		COpeLineData repData;
		int nSize = (int)lineArr.size();
		repData.reserve(nSize);
		int opeSeq = GetDocument()->m_cDocEditor.History().GetNextSeq();
		for( int idx = 0; idx < nSize; idx++ ){
			repData.emplace_back(lineArr[idx].GetPtr(), lineArr[idx].GetLength(), opeSeq);
		}
		m_pCommanderView->ReplaceData_CEditView3(
			sSelectOld_Layout,
			nullptr,
			&repData,
			false,
			m_pCommanderView->m_bDoing_UndoRedo?nullptr:GetOpeBlk(),
			opeSeq,
			nullptr
		);
	}else{
		// 2010.08.23 未変更なら変更しない
	}

	j-=GetDocument()->m_cDocLineMgr.GetLineCount();
	nMergeLayoutLines -= GetDocument()->m_cLayoutMgr.GetLineCount();

	//	選択エリアの復元
	CLayoutRange restoredSelection(sSelectOld_Layout);
	// 2010.08.22 座標混在バグ
	restoredSelection.GetToPointer()->y -= nMergeLayoutLines;
	m_pCommanderView->GetSelectionInfo().ReplaceSelectionRange(restoredSelection);

	if(nCaretPosYOLD==m_pCommanderView->GetSelectionInfo().GetSelectionRange().GetFrom().y){
		GetCaret().MoveCursor( m_pCommanderView->GetSelectionInfo().GetSelectionRange().GetFrom(), true );
	}else{
		GetCaret().MoveCursor( m_pCommanderView->GetSelectionInfo().GetSelectionRange().GetTo(), true );
	}
	GetCaret().RememberCurrentColumn();
	if( !m_pCommanderView->m_bDoing_UndoRedo ){	/* アンドゥ・リドゥの実行中か */
		GetOpeBlk()->AppendOpe(
			std::make_unique<CMoveCaretOpe>(
				GetCaret().GetCaretLogicPos()	// 操作前後のキャレット位置
			)
		);
	}
	m_pCommanderView->RedrawAll();

	if(j){
		TopOkMessage( m_pCommanderView->GetHwnd(), LS(STR_ERR_DLGEDITVWCMDNW7), j);
	}else{
		InfoMessage( m_pCommanderView->GetHwnd(), LS(STR_ERR_DLGEDITVWCMDNW8) );
	}
}

//	from CViewCommander_New.cpp
/* メニューからの再変換対応 minfu 2002.04.09

	@date 2010.03.17 ATOK用はSCS_SETRECONVERTSTRING => ATRECONVERTSTRING_SETに変更
		2002.11.20 Stoneeさんの情報
*/
void CViewCommander::Command_Reconvert(void)
{
	//サイズを取得
	LRESULT nSize = m_pCommanderView->SetReconvertStruct(nullptr);
	if( 0 == nSize )  // サイズ０の時は何もしない
		return ;

	{
		//現在のIMEが対応しているかどうか
		//IMEのプロパティ
		if ( !(ImmGetProperty(GetKeyboardLayout(0),IGP_SETCOMPSTR) & SCS_CAP_SETRECONVERTSTRING) ){
			//対応IMEなし
			return ;
		}
	}

	// Keep both the IME context and the trailing UTF-16 payload alive for
	// the two synchronous IME calls, including selection-change callbacks.
	const cxx::InputMethodContext input(m_pCommanderView->GetHwnd());
	if (!input.Get()) return;
	const auto freeBuffer = [](RECONVERTSTRING* buffer) noexcept {
		::HeapFree(GetProcessHeap(), 0, buffer);
	};
	const std::unique_ptr<RECONVERTSTRING, decltype(freeBuffer)> buffer(
		static_cast<RECONVERTSTRING*>(::HeapAlloc(GetProcessHeap(), HEAP_GENERATE_EXCEPTIONS, nSize)), freeBuffer);
	if (!buffer) return;
	buffer->dwSize = static_cast<DWORD>(nSize);
	buffer->dwVersion = 0;
	if (!m_pCommanderView->SetReconvertStruct(buffer.get())) return;

	//変換範囲の調整
	::ImmSetCompositionString(input.Get(), SCS_QUERYRECONVERTSTRING, buffer.get(), buffer->dwSize, nullptr, 0);
	m_pCommanderView->SetSelectionFromReonvert(buffer.get());
	::ImmSetCompositionString(input.Get(), SCS_SETRECONVERTSTRING, buffer.get(), buffer->dwSize, nullptr, 0);
}
