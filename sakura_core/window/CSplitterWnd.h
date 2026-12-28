/*!	@file
	@brief 分割線ウィンドウクラス

	@author Norio Nakatani
	@date 1998/07/07 新規作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2002, aroka, YAZAKI
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/
#ifndef SAKURA_CSPLITTERWND_8F27B39C_B96B_4964_ACD8_E157A146F892_H_
#define SAKURA_CSPLITTERWND_8F27B39C_B96B_4964_ACD8_E157A146F892_H_
#pragma once

#include "CWnd.h"

#include "cxx/WindowMessage.hpp"

class CEditWnd;

/*-----------------------------------------------------------------------
クラスの宣言
-----------------------------------------------------------------------*/

#define MAXCOUNTOFVIEW	4

/*!
	@brief 分割線ウィンドウクラス
	
	４分割ウィンドウの管理と分割線の描画を行う。
	
	@date 2002.2.17 YAZAKI CShareDataのインスタンスは、CProcessにひとつあるのみ。
*/
class CSplitterWnd final : public CWnd
{
public:
	/*
	||  Constructors
	*/
	explicit CSplitterWnd(CEditWnd& frame);
private: // 2002/2/3 aroka
	/*
	||  Attributes & Operations
	*/
	// The containing frame owns both this splitter and all its views.
	CEditWnd& m_frame;

	int				m_nAllSplitRows = 1;		/* 分割行数 */
	int				m_nAllSplitCols = 1;		/* 分割桁数 */
	int				m_nVSplitPos = 0;			/* 垂直分割位置 */
	int				m_nHSplitPos = 0;			/* 水平分割位置 */
	cxx::WindowMessage::Handle m_ChildWndArr[MAXCOUNTOFVIEW]{};		/* 子ウィンドウ配列 */
	int				m_nChildWndCount = 0;		/*!< 有効な子ウィンドウ配列の数 */
	HCURSOR			m_hcurOld = nullptr;		/* もとのマウスカーソル */
	int				m_bDragging = 0;			/* 分割バーをドラッグ中か */
	int				m_nDragPosX = 0;			/* ドラッグ位置Ｘ */
	int				m_nDragPosY = 0;			/* ドラッグ位置Ｙ */
	int				m_nActivePane = 0;			/* アクティブなペイン */
public: // 2002/2/3 aroka
	[[nodiscard]] bool Create();
	void RefreshViews();
	void DoSplit(int nHorizontal, int nVertical);	/* ウィンドウの分割 */
	void SetActivePane(int nIndex);	/* アクティブペインの設定 */
	int GetPrevPane( void );	/* 前のペインを返す */
	int GetNextPane( void );	/* 次のペインを返す */
	int GetFirstPane( void );	/* 最初のペインを返す */
	int GetLastPane( void );	/* 最後のペインを返す */

	void VSplitOnOff( void );	/* 縦分割ＯＮ／ＯＦＦ */
	void HSplitOnOff( void );	/* 横分割ＯＮ／ＯＦＦ */
	void VHSplitOnOff( void );	/* 縦横分割ＯＮ／ＯＦＦ */
	int GetAllSplitRows(){ return m_nAllSplitRows;} // 2002/2/3 aroka
	int GetAllSplitCols(){ return m_nAllSplitCols;} // 2002/2/3 aroka
	LRESULT DispatchEvent(cxx::WindowMessage::Handle window, UINT message,
		cxx::WindowMessage::Word word, cxx::WindowMessage::Long param) override;

private:
	LRESULT DispatchEvent_WM_APP(cxx::WindowMessage::Handle, UINT message,
		cxx::WindowMessage::Word word, cxx::WindowMessage::Long param) override;
	void Paint(cxx::WindowMessage::Handle window);
	void ResizePanes();
	void TrackSplit(int x, int y);
	void BeginSplit(int x, int y);
	void EndSplit();
	void ToggleSplit(int x, int y);

	/*
	||  実装ヘルパ関数
	*/
	int HitTestSplitter(int xPos, int yPos);	/* 分割バーへのヒットテスト */
	void DrawSplitter(int xPos, int yPos, int bEraseOld);	/* 分割トラッカーの表示 */
};
#endif /* SAKURA_CSPLITTERWND_8F27B39C_B96B_4964_ACD8_E157A146F892_H_ */
