/*!	@file
	@brief 文書ウィンドウの管理

	@author kobake
	@date	2008/04/14 作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000-2001, genta, jepro
	Copyright (C) 2001, asa-o, MIK, hor, Misaka, Stonee, YAZAKI
	Copyright (C) 2002, genta, hor, YAZAKI, Azumaiya, KK, novice, minfu, ai, aroka, MIK
	Copyright (C) 2003, genta, MIK, Moca
	Copyright (C) 2004, genta, Moca, novice, Kazika, isearch
	Copyright (C) 2005, genta, Moca, MIK, ryoji, maru
	Copyright (C) 2006, genta, aroka, fon, yukihane, ryoji
	Copyright (C) 2007, ryoji, maru
	Copyright (C) 2008, ryoji
	Copyright (C) 2009, nasukoji
	Copyright (C) 2010, Moca
	Copyright (C) 2012, ryoji, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/
#include "StdAfx.h"
#include "CEditView.h"
#include "cxx/ResourceHolder.hpp"
#include "CRuler.h"
#include "env/DLLSHAREDATA.h"
#include "window/CEditWnd.h"
#include "types/CTypeSupport.h"
#include <limits.h>
#include <algorithm>
#include "config/app_constants.h"
#include "apiwrap/DarkMode.h"
#include "apiwrap/StdApi.h"
#include "theme/CThemeService.h"

/*! スクロールバー作成
	@date 2006.12.19 ryoji 新規作成（CEditView::Createから分離）
*/
BOOL CEditView::CreateScrollBar()
{
	SCROLLINFO	si;

	/* A fit-to-document minimap has no independent scroll position. */
	m_hwndVScrollBar = nullptr;
	if( !m_bMiniMap ){
		m_hwndVScrollBar = ::CreateWindowEx(
		0L,									/* no extended styles */
		WC_SCROLLBAR,						/* scroll bar control class */
		nullptr,								/* text for window title bar */
		WS_CHILD | SBS_VERT,					/* hidden scroll model; overlay owns pixels */
		0,									/* horizontal position */
		0,									/* vertical position */
		200,								/* width of the scroll bar */
		CW_USEDEFAULT,						/* default height */
		GetHwnd(),								/* handle of main window */
		(HMENU) nullptr,						/* no menu for a scroll bar */
		G_AppInstance(),						/* instance owning this window */
		(LPVOID) nullptr						/* pointer not needed */
	);
	si.cbSize = sizeof( si );
	si.fMask = SIF_ALL | SIF_DISABLENOSCROLL;
	si.nMin  = 0;
	si.nMax  = 29;
	si.nPage = 10;
	si.nPos  = 0;
	si.nTrackPos = 1;
		::SetScrollInfo( m_hwndVScrollBar, SB_CTL, &si, TRUE );
		// 実体のコントロールはスクロールモデルとして残し、描画は Explorer と同じ
		// VS Code 風オーバーレイに任せる。
		(void)m_cOverlayVScrollBar.Create( GetHwnd(), m_hwndVScrollBar,
			[this]( int position ){
				// 要求位置を直接渡す。OnVScroll の SB_THUMBPOSITION は隠し control の
				// nTrackPos を読み直すが、追跡していない control では現在位置になる (#447)。
				const auto scrolled = ScrollAtV( CLayoutInt( position * m_nVScrollRate ) );
				if( !ApiWrap::GetKeyState_Shift() ){
					SyncScrollV( scrolled );
				}
			},
			workbench::controls::OverlayScrollbarSource::ScrollbarControl );
	}

	/* スクロールバーの作成 */
	m_hwndHScrollBar = nullptr;
	if( ViewSettings().m_sWindow.m_bScrollBarHorz && !m_bMiniMap ){	/* 水平スクロールバーを使う */
		m_hwndHScrollBar = ::CreateWindowEx(
			0L,									/* no extended styles */
			WC_SCROLLBAR,						/* scroll bar control class */
			nullptr,								/* text for window title bar */
			WS_CHILD | SBS_HORZ,					/* hidden scroll model; overlay owns pixels */
			0,									/* horizontal position */
			0,									/* vertical position */
			200,								/* width of the scroll bar */
			CW_USEDEFAULT,						/* default height */
			GetHwnd(),								/* handle of main window */
			(HMENU) nullptr,						/* no menu for a scroll bar */
			G_AppInstance(),						/* instance owning this window */
			(LPVOID) nullptr						/* pointer not needed */
		);
		si.cbSize = sizeof( si );
		si.fMask = SIF_ALL | SIF_DISABLENOSCROLL;
		si.nMin  = 0;
		si.nMax  = 29;
		si.nPage = 10;
		si.nPos  = 0;
		si.nTrackPos = 1;
		::SetScrollInfo( m_hwndHScrollBar, SB_CTL, &si, TRUE );
		// 縦と同じく、実体は残したまま VS Code 風オーバーレイに描かせる。
		(void)m_cOverlayHScrollBar.Create( GetHwnd(), m_hwndHScrollBar,
			[this]( int position ){
				SyncScrollH( ScrollAtH( CLayoutInt( position ) ) );
			},
			workbench::controls::OverlayScrollbarSource::ScrollbarControl );
	}

	/* サイズボックス */
	if( ViewSettings().m_sWindow.m_nFUNCKEYWND_Place == 0 ){	/* ファンクションキー表示位置／0:上 1:下 */
		::ShowWindow( m_hwndSizeBoxPlaceholder, SW_HIDE );
		::ShowWindow( m_hwndSizeBox, SW_SHOW );
	}else{
		::ShowWindow( m_hwndSizeBox, SW_HIDE );
		::ShowWindow( m_hwndSizeBoxPlaceholder, SW_SHOW );
	}

	DarkMode::setChildCtrlsTheme(GetHwnd());

	return TRUE;
}

/*! スクロールバー破棄
	@date 2006.12.19 ryoji 新規作成
*/
void CEditView::DestroyScrollBar()
{
	m_cOverlayVScrollBar.Destroy();
	m_cOverlayHScrollBar.Destroy();
	if( m_hwndVScrollBar )
	{
		::DestroyWindow( m_hwndVScrollBar );
		m_hwndVScrollBar = nullptr;
	}

	if( m_hwndHScrollBar )
	{
		::DestroyWindow( m_hwndHScrollBar );
		m_hwndHScrollBar = nullptr;
	}

	::ShowWindow( m_hwndSizeBox, SW_HIDE );
	::ShowWindow( m_hwndSizeBoxPlaceholder, SW_HIDE );
}

// The message carries only a 16-bit thumb position. Keep that value when
// the control has been detached or the 32-bit query fails.
static int ThumbPosition(cxx::WindowMessage::Handle bar, int code, int messagePosition)
{
	if (!bar || (code != SB_THUMBTRACK && code != SB_THUMBPOSITION)) return messagePosition;
	SCROLLINFO info{};
	info.cbSize = sizeof(info);
	info.fMask = SIF_TRACKPOS;
	return ::GetScrollInfo(bar, SB_CTL, &info) ? info.nTrackPos : messagePosition;
}

/*! 垂直スクロールバーメッセージ処理

	@param nScrollCode [in]	スクロール種別 (Windowsから渡されるもの)
	@param nPos [in]		スクロール位置(THUMBTRACK用)
	@retval	実際にスクロールした行数

	@date 2004.09.11 genta スクロール行数を返すように．
		未使用のhwndScrollBar引数削除．
*/
CLayoutInt CEditView::OnVScroll( int nScrollCode, int nPos )
{
	CLayoutInt nScrollVal = CLayoutInt(0);

	nPos = ThumbPosition(m_hwndVScrollBar, nScrollCode, nPos);

	switch( nScrollCode ){
	case SB_LINEDOWN:
//		for( i = 0; i < 4; ++i ){
//			ScrollAtV( GetTextArea().GetViewTopLine() + 1 );
//		}
		nScrollVal = ScrollAtV( GetTextArea().GetViewTopLine() + ViewSettings().m_sGeneral.m_nRepeatedScrollLineNum );
		break;
	case SB_LINEUP:
//		for( i = 0; i < 4; ++i ){
//			ScrollAtV( GetTextArea().GetViewTopLine() - 1 );
//		}
		nScrollVal = ScrollAtV( GetTextArea().GetViewTopLine() - ViewSettings().m_sGeneral.m_nRepeatedScrollLineNum );
		break;
	case SB_PAGEDOWN:
		nScrollVal = ScrollAtV( GetTextArea().GetBottomLine() );
		break;
	case SB_PAGEUP:
		nScrollVal = ScrollAtV( GetTextArea().GetViewTopLine() - GetTextArea().VisibleRows() );
		break;
	case SB_THUMBPOSITION:
		nScrollVal = ScrollAtV( CLayoutInt(nPos), FALSE );
		break;
	case SB_THUMBTRACK:
		nScrollVal = ScrollAtV( CLayoutInt(nPos), FALSE );
		break;
	case SB_TOP:
		nScrollVal = ScrollAtV( CLayoutInt(0) );
		break;
	case SB_BOTTOM:
		nScrollVal = ScrollAtV(( m_pcEditDoc->m_cLayoutMgr.GetLineCount() ) - GetTextArea().VisibleRows() );
		break;
	default:
		break;
	}
	return nScrollVal;
}

/*! 水平スクロールバーメッセージ処理

	@param nScrollCode [in]	スクロール種別 (Windowsから渡されるもの)
	@param nPos [in]		スクロール位置(THUMBTRACK用)
	@retval	実際にスクロールした桁数

	@date 2004.09.11 genta スクロール桁数を返すように．
		未使用のhwndScrollBar引数削除．
*/
CLayoutInt CEditView::OnHScroll( int nScrollCode, int nPos )
{
	const CLayoutInt nHScrollNum = GetTextMetrics().GetLayoutXDefault(CKetaXInt(4));
	CLayoutInt nScrollVal = CLayoutInt(0);

	nPos = ThumbPosition(m_hwndHScrollBar, nScrollCode, nPos);

	GetRuler().SetRedrawFlag(); // YAZAKI
	switch( nScrollCode ){
	case SB_LINELEFT:
		nScrollVal = ScrollAtH( GetTextArea().GetViewLeftCol() - nHScrollNum );
		break;
	case SB_LINERIGHT:
		nScrollVal = ScrollAtH( GetTextArea().GetViewLeftCol() + nHScrollNum );
		break;
	case SB_PAGELEFT:
		nScrollVal = ScrollAtH( GetTextArea().GetViewLeftCol() - GetTextArea().VisibleColumns() );
		break;
	case SB_PAGERIGHT:
		nScrollVal = ScrollAtH( GetTextArea().GetRightCol() );
		break;
	case SB_THUMBPOSITION:
		nScrollVal = ScrollAtH( CLayoutInt(nPos), FALSE );
//		MYTRACE( L"nPos=%d\n", nPos );
		break;
	case SB_THUMBTRACK:
		nScrollVal = ScrollAtH( CLayoutInt(nPos), FALSE );
//		MYTRACE( L"nPos=%d\n", nPos );
		break;
	case SB_LEFT:
		nScrollVal = ScrollAtH( CLayoutInt(0) );
		break;
	case SB_RIGHT:
		//	Aug. 14, 2005 genta 折り返し幅をLayoutMgrから取得するように
		nScrollVal = ScrollAtH( m_pcEditDoc->m_cLayoutMgr.GetMaxLineKetas() - GetTextArea().VisibleColumns() );
		break;
	default:
		break;
	}
	return nScrollVal;
}

static void setScrollInfoIfNeeded(cxx::WindowMessage::Handle hWndScrollBar, int nMax, UINT nPage, int nPos, BOOL bRedraw)
{
	SCROLLINFO siPrev{};
	siPrev.cbSize = sizeof(siPrev);
	siPrev.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
	if (!::GetScrollInfo( hWndScrollBar, SB_CTL, &siPrev )) {
		return;
	}
	// nPage と nPos を範囲内に収める
	// https://docs.microsoft.com/en-ca/windows/desktop/api/winuser/nf-winuser-setscrollinfo#remarks
	constexpr int nMin = 0;
	const UINT nPageMax = (UINT)(nMax - nMin + 1);
	if (nPage > nPageMax) {
		nPage = nPageMax;
	}
	if (nPos < nMin) {
		nPos = nMin;
	}
	if (nPos > nMax) {
		nPos = nMax;
	}
	if (siPrev.nMin != 0
		|| siPrev.nMax != nMax
		|| siPrev.nPage != nPage
		|| siPrev.nPos != nPos)
	{
		SCROLLINFO si{};
		si.cbSize = sizeof( si );
		si.fMask = SIF_ALL | SIF_DISABLENOSCROLL;
		si.nMin  = 0;
		si.nMax  = nMax;
		si.nPage = nPage;
		si.nPos  = nPos;
		::SetScrollInfo( hWndScrollBar, SB_CTL, &si, bRedraw );
	}
}

/** スクロールバーの状態を更新する

	タブバーのタブ切替時は SIF_DISABLENOSCROLL フラグでの有効化／無効化が正常に動作しない
	（不可視でサイズ変更していることによる影響か？）ので SIF_DISABLENOSCROLL で有効／無効
	の切替に失敗した場合には強制切替する

	@date 2008.05.24 ryoji 有効／無効の強制切替を追加
	@date 2008.06.08 ryoji 水平スクロール範囲にぶら下げ余白を追加
	@date 2009.08.28 nasukoji	「折り返さない」選択時のスクロールバー調整
*/
void CEditView::AdjustScrollBars( BOOL bRedraw )
{
	if( !GetDrawSwitch() ){
		return;
	}

	bool bEnable;

	if( nullptr != m_hwndVScrollBar ){
		/* 垂直スクロールバー */
		const CLayoutInt	nEofMargin = CLayoutInt(2); // EOFとその下のマージン
		const CLayoutInt	nAllLines = m_pcEditDoc->m_cLayoutMgr.GetLineCount() + nEofMargin;
		int	nVScrollRate = 1;
#ifdef _WIN64
		/* nAllLines / nVScrollRate < INT_MAX となる整数nVScrollRateを求める */
		// 64bit版用スクロール率
		while( nAllLines / nVScrollRate > INT_MAX ){
			++nVScrollRate;
		}
#endif

		setScrollInfoIfNeeded(m_hwndVScrollBar,
							  (Int)nAllLines / nVScrollRate - 1,					/* 全行数 */
							  (Int)GetTextArea().VisibleRows() / nVScrollRate,		/* 表示域の行数 */
							  (Int)GetTextArea().GetViewTopLine() / nVScrollRate,	/* 表示域の一番上の行(0開始) */
							  bRedraw
		);
		m_nVScrollRate = nVScrollRate;				/* 垂直スクロールバーの縮尺 */
		
		//	Nov. 16, 2002 genta
		//	縦スクロールバーがDisableになったときは必ず全体が画面内に収まるように
		//	スクロールさせる
		//	2005.11.01 aroka 判定条件誤り修正 (バーが消えてもスクロールしない)
		bEnable = ( GetTextArea().VisibleRows() < nAllLines );
		if( bEnable != (::IsWindowEnabled( m_hwndVScrollBar ) != 0) ){
			::EnableWindow( m_hwndVScrollBar, bEnable? TRUE: FALSE );	// SIF_DISABLENOSCROLL 誤動作時の強制切替
		}
		if( !bEnable ){
			ScrollAtV( CLayoutInt(0) );
		}
		UpdateOverlayVScrollBar();
	}
	if( nullptr != m_hwndHScrollBar ){
		/* 水平スクロールバー */
		setScrollInfoIfNeeded(m_hwndHScrollBar,
							  (Int)GetRightEdgeForScrollBar() - 1,		// 2009.08.28 nasukoji	スクロールバー制御用の右端座標を取得
							  (Int)GetTextArea().VisibleColumns(),			/* 表示域の桁数 */
							  (Int)GetTextArea().GetViewLeftCol(),		/* 表示域の一番左の桁(0開始) */
							  bRedraw
		);

		//	2006.1.28 aroka 判定条件誤り修正 (バーが消えてもスクロールしない)
		bEnable = ( GetTextArea().VisibleColumns() < GetRightEdgeForScrollBar() );
		if( bEnable != (::IsWindowEnabled( m_hwndHScrollBar ) != 0) ){
			::EnableWindow( m_hwndHScrollBar, bEnable? TRUE: FALSE );	// SIF_DISABLENOSCROLL 誤動作時の強制切替
		}
		UpdateOverlayHScrollBar();
		if( !bEnable ){
			ScrollAtH( CLayoutInt(0) );
		}
	}
	// VS Code の Markdown scroll sync: 表示先頭行が変わったらプレビューを追従させる。
	// キャレット移動によるスクロール（ミニマップのドラッグを含む）は ScrollAtV を
	// 通らず、ここが両方の経路が必ず通る合流点になる。
	Frame().SyncMarkdownPreviewToEditorScroll( *this );
	MarkRenderDamage(editor::rendering::EEditViewDamage::Scrollbar);

}

/*! 指定上端行位置へスクロール

	@param nPos [in] スクロール位置
	@param bRedrawScrollBar [in] スクロールバーを再描画するかどうか
	@retval 実際にスクロールした行数 (正:下方向/負:上方向)

	@date 2004.09.11 genta 行数を戻り値として返すように．(同期スクロール用)
*/
CLayoutInt CEditView::ScrollAtV( CLayoutInt nPos, BOOL bRedrawScrollBar )
{
	CLayoutInt	nScrollRowNum;
	RECT		rcScrol;
	RECT		rcClip;
	if( nPos < 0 ){
		nPos = CLayoutInt(0);
	}
	else if( (m_pcEditDoc->m_cLayoutMgr.GetLineCount() + 2 )- GetTextArea().VisibleRows() < nPos ){
		nPos = ( m_pcEditDoc->m_cLayoutMgr.GetLineCount() + CLayoutInt(2) ) - GetTextArea().VisibleRows();
		if( nPos < 0 ){
			nPos = CLayoutInt(0);
		}
	}
	if( GetTextArea().GetViewTopLine() == nPos ){
		return CLayoutInt(0);	//	スクロール無し。
	}
	/* 垂直スクロール量（行数）の算出 */
	nScrollRowNum = GetTextArea().GetViewTopLine() - nPos;

	/* スクロール */
	if( t_abs( nScrollRowNum ) >= GetTextArea().VisibleRows() ){
		GetTextArea().SetViewTopLine( CLayoutInt(nPos) );
		CMyRect rect = GetTextArea().GetAreaRect();
		rect.left = 0;
		::InvalidateRect( GetHwnd(), &rect, FALSE );
	}else{
		rcScrol.left = 0;
		rcScrol.right = GetTextArea().GetAreaRight();
		rcScrol.top = GetTextArea().GetAreaTop();
		rcScrol.bottom = GetTextArea().GetAreaBottom();
		if( nScrollRowNum > 0 ){
			rcScrol.bottom =
				GetTextArea().GetAreaBottom() -
				(Int)nScrollRowNum * GetTextMetrics().GetHankakuDy();
			GetTextArea().SetViewTopLine( CLayoutInt(nPos) );
			rcClip.left = 0;
			rcClip.right = GetTextArea().GetAreaRight();
			rcClip.top = GetTextArea().GetAreaTop();
			rcClip.bottom =
				GetTextArea().GetAreaTop() + (Int)nScrollRowNum * GetTextMetrics().GetHankakuDy();
		}
		else if( nScrollRowNum < 0 ){
			rcScrol.top =
				GetTextArea().GetAreaTop() - (Int)nScrollRowNum * GetTextMetrics().GetHankakuDy();
			GetTextArea().SetViewTopLine( CLayoutInt(nPos) );
			rcClip.left = 0;
			rcClip.right = GetTextArea().GetAreaRight();
			rcClip.top =
				GetTextArea().GetAreaBottom() +
				(Int)nScrollRowNum * GetTextMetrics().GetHankakuDy();
			rcClip.bottom = GetTextArea().GetAreaBottom();
		}
		if( GetDrawSwitch() ){
			RECT rcClip2 = {0,0,0,0};
			ScrollDraw(nScrollRowNum, CLayoutInt(0), rcScrol, rcClip, rcClip2);
		}
	}

	/* スクロールバーの状態を更新する */
	AdjustScrollBars(bRedrawScrollBar);

	/* キャレットの表示・更新 */
	GetCaret().ShowEditCaret();

	MarkRenderDamage(
		editor::rendering::EEditViewDamage::BaseText
		| editor::rendering::EEditViewDamage::Selection
		| editor::rendering::EEditViewDamage::Caret
		| editor::rendering::EEditViewDamage::Scrollbar
		| editor::rendering::EEditViewDamage::Minimap);
	MiniMapRedraw(false);

	return -nScrollRowNum;	//方向が逆なので符号反転が必要
}

/*! 指定左端桁位置へスクロール

	@param nPos [in] スクロール位置
	@param bRedrawScrollBar [in] スクロールバーを再描画するかどうか
	@retval 実際にスクロールした桁数 (正:右方向/負:左方向)

	@date 2004.09.11 genta 桁数を戻り値として返すように．(同期スクロール用)
	@date 2008.06.08 ryoji 水平スクロール範囲にぶら下げ余白を追加
	@date 2009.08.28 nasukoji	「折り返さない」選択時右に行き過ぎないようにする
*/
CLayoutInt CEditView::ScrollAtH( CLayoutInt nPos, BOOL bRedrawScrollBar )
{
	RECT		rcScrol;
	RECT		rcClip2;
	if( nPos < 0 ){
		nPos = CLayoutInt(0);
	}
	//	Aug. 18, 2003 ryoji 変数のミスを修正
	//	ウィンドウの幅をきわめて狭くしたときに編集領域が行番号から離れてしまうことがあった．
	//	Aug. 14, 2005 genta 折り返し幅をLayoutMgrから取得するように
	else if( GetRightEdgeForScrollBar() + GetWrapOverhang() - GetTextArea().VisibleColumns()  < nPos ){
		nPos = GetRightEdgeForScrollBar() + GetWrapOverhang() - GetTextArea().VisibleColumns() ;
		//	May 29, 2004 genta 折り返し幅よりウィンドウ幅が大きいときにWM_HSCROLLが来ると
		//	nPosが負の値になることがあり，その場合にスクロールバーから編集領域が
		//	離れてしまう．
		if( nPos < 0 )
			nPos = CLayoutInt(0);
	}
	if( GetTextArea().GetViewLeftCol() == nPos ){
		return CLayoutInt(0);
	}
	/* 水平スクロール量（文字数）の算出 */
	const CLayoutInt	nScrollColNum = GetTextArea().GetViewLeftCol() - nPos;

	/* スクロール */
	if( t_abs( nScrollColNum ) >= GetTextArea().VisibleColumns() /*|| abs( nScrollRowNum ) >= GetTextArea().VisibleRows()*/ ){
		GetTextArea().SetViewLeftCol( nPos );
		::InvalidateRect( GetHwnd(), nullptr, FALSE );
	}else{
		rcScrol.left = 0;
		rcScrol.right = GetTextArea().GetAreaRight();
		rcScrol.top = GetTextArea().GetAreaTop();
		rcScrol.bottom = GetTextArea().GetAreaBottom();
		int nScrollColPxWidth = GetTextMetrics().GetCharPxWidth(nScrollColNum);
		if( nScrollColNum > 0 ){
			rcScrol.left = GetTextArea().GetAreaLeft();
			rcScrol.right =
				GetTextArea().GetAreaRight() - nScrollColPxWidth;
			rcClip2.left = GetTextArea().GetAreaLeft();
			rcClip2.right = GetTextArea().GetAreaLeft() + nScrollColPxWidth;
			rcClip2.top = GetTextArea().GetAreaTop();
			rcClip2.bottom = GetTextArea().GetAreaBottom();
		}
		else if( nScrollColNum < 0 ){
			rcScrol.left = GetTextArea().GetAreaLeft() - nScrollColPxWidth;
			rcClip2.left =
				GetTextArea().GetAreaRight() + nScrollColPxWidth;
			rcClip2.right = GetTextArea().GetAreaRight();
			rcClip2.top = GetTextArea().GetAreaTop();
			rcClip2.bottom = GetTextArea().GetAreaBottom();
		}
		GetTextArea().SetViewLeftCol( nPos );
		if( GetDrawSwitch() ){
			RECT rcClip = {0,0,0,0};
			ScrollDraw(CLayoutInt(0), nScrollColNum, rcScrol, rcClip, rcClip2);
		}
	}
	//	2006.1.28 aroka 判定条件誤り修正 (バーが消えてもスクロールしない)
	// 先にAdjustScrollBarsを呼んでしまうと、二度目はここまでこないので、
	// GetRuler().DispRulerが呼ばれない。そのため、順序を入れ替えた。
	GetRuler().SetRedrawFlag(); // ルーラーを再描画する。
	HDC hdc = ::GetDC( GetHwnd() );
	GetRuler().DispRuler( hdc );
	::ReleaseDC( GetHwnd(), hdc );

	/* スクロールバーの状態を更新する */
	AdjustScrollBars(bRedrawScrollBar);

	/* キャレットの表示・更新 */
	GetCaret().ShowEditCaret();

	MarkRenderDamage(
		editor::rendering::EEditViewDamage::BaseText
		| editor::rendering::EEditViewDamage::Selection
		| editor::rendering::EEditViewDamage::Caret
		| editor::rendering::EEditViewDamage::Scrollbar
		| editor::rendering::EEditViewDamage::Minimap);
	return -nScrollColNum;	//方向が逆なので符号反転が必要
}

void CEditView::ScrollDraw(CLayoutInt nScrollRowNum, CLayoutInt nScrollColNum, const RECT& rcScroll, const RECT& rcClip, const RECT& rcClip2)
{
	MarkRenderDamage(
		editor::rendering::EEditViewDamage::BaseText
		| editor::rendering::EEditViewDamage::Selection
		| editor::rendering::EEditViewDamage::Caret);
	const CTextArea& area = GetTextArea();

	// 背景は画面に対して固定か
	bool bBackImgFixed = IsBkBitmap() &&
		((0 != nScrollRowNum && !m_pTypeData->Background().ScrollY()) ||
		 (0 != nScrollColNum && !m_pTypeData->Background().ScrollX()));
	if( bBackImgFixed ){
		CMyRect rcBody = area.GetAreaRect();
		rcBody.left = 0; // 行番号も移動
		rcBody.top = area.GetRulerHeight();
		InvalidateRect(&rcBody, FALSE);
	}else{
		int nScrollColPxWidth = GetTextMetrics().GetCharPxWidth(nScrollColNum);
		ScrollWindowEx(
			nScrollColPxWidth,	// 水平スクロール量
			(Int)nScrollRowNum * GetTextMetrics().GetHankakuDy(),	// 垂直スクロール量
			&rcScroll,	/* スクロール長方形の構造体のアドレス */
			nullptr, nullptr , nullptr, SW_INVALIDATE
		);
		// From Here 2007.09.09 Moca 互換BMPによる画面バッファ
		if( m_hbmpCompatBMP ){
			// 互換BMPもスクロール処理のためにBitBltで移動させる
			::BitBlt(
				m_hdcCompatDC,
				rcScroll.left + nScrollColPxWidth,
				rcScroll.top  + (Int)nScrollRowNum * GetTextMetrics().GetHankakuDy(),
				rcScroll.right - rcScroll.left, rcScroll.bottom - rcScroll.top,
				m_hdcCompatDC, rcScroll.left, rcScroll.top, SRCCOPY
			);
		}

		if( 0 < area.GetTopYohaku() &&
		  IsBkBitmap() &&
		  ((0 != nScrollRowNum && m_pTypeData->Background().ScrollY()) || (0 != nScrollColNum && m_pTypeData->Background().ScrollX())) ){
			// Scrollのときにルーラー余白更新
			CMyRect rcTopYohaku;
			if( CTypeSupport(this, COLORIDX_TEXT).GetBackColor() == CTypeSupport(this, COLORIDX_GYOU).GetBackColor() ){
				rcTopYohaku.left = 0;
			}else{
				rcTopYohaku.left = area.GetLineNumberWidth();
			}
			rcTopYohaku.top  = area.GetRulerHeight();
			rcTopYohaku.right  = area.GetAreaRight();
			rcTopYohaku.bottom = area.GetAreaTop();
			HDC hdcSelf = GetDC();
			HDC hdcBgImg = GetBackImageDC(hdcSelf);
			if( hdcBgImg != nullptr ){
				HBITMAP hOldBmp = (HBITMAP)::SelectObject(hdcBgImg, m_pcEditDoc->m_hBackImg);
				DrawBackImage(hdcSelf, rcTopYohaku, hdcBgImg);
				SelectObject(hdcBgImg, hOldBmp);
			}
			ReleaseDC(hdcSelf);
		}
		if( IsBkBitmap() && 0 != nScrollColNum && m_pTypeData->Background().ScrollX() ){
			// 行番号背景のために更新
			CMyRect rcLineNum;
			area.GenerateLineNumberRect(&rcLineNum);
			InvalidateRect( &rcLineNum, FALSE );
		}
	}
	// カーソルの縦線がテキストと行番号の隙間にあるとき、スクロール時に縦線領域を更新
	if( nScrollColNum != 0 && m_nOldCursorLineX == GetTextArea().GetAreaLeft() - 1 ){
		RECT rcClip3;
		rcClip3.left   = m_nOldCursorLineX - (m_nOldCursorVLineWidth - 1);
		rcClip3.right  = m_nOldCursorLineX + 1;
		rcClip3.top    = GetTextArea().GetAreaTop();
		rcClip3.bottom = GetTextArea().GetAreaBottom();
		InvalidateRect( &rcClip3, FALSE );
	}
	// To Here 2007.09.09 Moca

	if( nScrollRowNum != 0 ){
		InvalidateRect( &rcClip, FALSE );
		if( nScrollColNum != 0 ){
			RECT lineNumClip;
			GetTextArea().GenerateLineNumberRect(&lineNumClip);
			InvalidateRect( &lineNumClip, FALSE );
		}
	}
	if( nScrollColNum != 0 ){
		InvalidateRect( &rcClip2, FALSE );
	}
}

void CEditView::MiniMapRedraw(bool bUpdateAll)
{
	(void)bUpdateAll;
	if( this == &Frame().GetActiveView() && Frame().GetMiniMap().GetHwnd() ){
		CEditView& miniMap = Frame().GetMiniMap();
		miniMap.RevealMiniMapForScroll();
		miniMap.MarkRenderDamage(
			editor::rendering::EEditViewDamage::BaseText
			| editor::rendering::EEditViewDamage::Minimap);
		// The document-wide scale means a line-count or viewport change can affect
		// every row. Painting is still bounded to O(height) GDI calls.
		::InvalidateRect( miniMap.GetHwnd(), nullptr, FALSE );
		Frame().RecordStartupMiniMapImmediateUpdate();
	}
}

/*!	垂直同期スクロール

	垂直同期スクロールがONならば，対応するウィンドウを指定行数同期スクロールする
	
	@param line [in] スクロール行数 (正:下方向/負:上方向/0:何もしない)
	
	@author asa-o
	@date 2001.06.20 asa-o 新規作成
	@date 2004.09.11 genta 関数化

	@note 動作の詳細は設定や機能拡張により変更になる可能性がある

*/
void CEditView::SyncScrollV( CLayoutInt line )
{
	if( ViewSettings().m_sWindow.m_bSplitterWndVScroll && line != 0
		&& Frame().IsEnablePane(m_nMyIndex^0x01)
		&& 0 <= m_nMyIndex
	){
		CEditView&	editView = Frame().GetView(m_nMyIndex^0x01);
		// 同期時はスクロール差分ではなく縦位置そのものを一致させる。
		editView.ScrollAtV( GetTextArea().GetViewTopLine() );
	}
}

/*!	水平同期スクロール

	水平同期スクロールがONならば，対応するウィンドウを指定行数同期スクロールする．
	
	@param col [in] スクロール桁数 (正:右方向/負:左方向/0:何もしない)
	
	@author asa-o
	@date 2001.06.20 asa-o 新規作成
	@date 2004.09.11 genta 関数化

	@note 動作の詳細は設定や機能拡張により変更になる可能性がある
*/
void CEditView::SyncScrollH( CLayoutInt col )
{
	if( ViewSettings().m_sWindow.m_bSplitterWndHScroll && col != 0
		&& Frame().IsEnablePane(m_nMyIndex^0x02)
		&& 0 <= m_nMyIndex
	){
		CEditView&	cEditView = Frame().GetView(m_nMyIndex^0x02);
		const auto target = cEditView.GetHwnd();
		cxx::ResourceHolder<&::ReleaseDC> dc{ target };
		if (target) dc.reset(::GetDC(target));

		// 同期時は差分を保たず、横位置を一致させる。
		cEditView.ScrollAtH(GetTextArea().GetViewLeftCol());
		GetRuler().SetRedrawFlag(); //2002.02.25 Add By KK スクロール時ルーラー全体を描きなおす。
		if (dc && Frame().IsEnablePane(m_nMyIndex ^ 0x02) &&
			target == Frame().GetView(m_nMyIndex ^ 0x02).GetHwnd()) {
			GetRuler().DispRuler(dc.get());
		}
	}
}

/** 折り返し桁以後のぶら下げ余白計算
	@date 2008.06.08 ryoji 新規作成
*/
CLayoutInt CEditView::GetWrapOverhang( void ) const
{
	CLayoutInt nMargin = GetTextMetrics().GetLayoutXDefault(CKetaXInt(1));	// 折り返し記号
	if (!m_pTypeData->Wrapping().HideHangingText()) {	// ぶら下げを隠す時はスキップ	2012/11/30 Uchi
		if( m_pTypeData->Wrapping().HangNewline() )
			nMargin += GetTextMetrics().GetLayoutXDefault(CKetaXInt(1));	// 改行ぶら下げ
		if( m_pTypeData->Wrapping().HangPunctuation() )
			nMargin += GetTextMetrics().GetLayoutXDefault(CKetaXInt(2));	// 句読点ぶら下げ
	}
	return CLayoutInt( nMargin );
}

/** 「右端で折り返す」用にビューの桁数から折り返し桁数を計算する
	@param nViewColNum	[in] ビューの桁数
	@retval 折り返し桁数
	@date 2008.06.08 ryoji 新規作成
*/
CKetaXInt CEditView::ViewColNumToWrapColNum( CLayoutXInt nViewColNum ) const
{
	// ぶら下げ余白を差し引く
	CKetaXInt nKeta = CKetaXInt((Int)(nViewColNum - GetWrapOverhang())) / (Int)GetTextMetrics().GetLayoutXDefault();

	// MINLINEKETAS未満の時はMINLINEKETASで折り返しとする
	if( nKeta < CKetaXInt(MINLINEKETAS) ){
		nKeta = CKetaXInt(MINLINEKETAS);		// 折り返し幅の最小桁数に設定
	}

	return nKeta;
}

/*!
	@brief  スクロールバー制御用に右端座標を取得する

	「折り返さない」
		フリーカーソル状態の時はテキストの幅よりも右側へカーソルが移動できる
		ので、それを考慮したスクロールバーの制御が必要。
		本関数は、下記の内で最も大きな値（右端の座標）を返す。
		　・テキストの右端
		　・キャレット位置
		　・選択範囲の右端
	
	「指定桁で折り返す」
	「右端で折り返す」
		上記の場合折り返し桁以後のぶら下げ余白計算

	@return     右端のレイアウト座標を返す

	@note   「折り返さない」選択時は、スクロール後にキャレットが見えなく
	        ならない様にするために右マージンとして半角3個分固定で加算する。

	@date 2009.08.28 nasukoji	新規作成
*/
CLayoutInt CEditView::GetRightEdgeForScrollBar( void )
{
	// 折り返し桁以後のぶら下げ余白計算
	CLayoutXInt nWidth = m_pcEditDoc->m_cLayoutMgr.GetMaxLineLayout() + GetWrapOverhang();
	
	if( m_pcEditDoc->m_nTextWrapMethodCur == WRAP_NO_TEXT_WRAP ){
		CLayoutInt nRightEdge = m_pcEditDoc->m_cLayoutMgr.GetMaxTextWidth();	// テキストの最大幅

		// 選択範囲あり かつ 範囲の右端がテキストの幅より右側
		if( GetSelectionInfo().IsTextSelected() ){
			// 開始位置・終了位置のより右側にある方で比較
			if( GetSelectionInfo().GetSelectionRange().GetFrom().GetX2() < GetSelectionInfo().GetSelectionRange().GetTo().GetX2() ){
				if( nRightEdge < GetSelectionInfo().GetSelectionRange().GetTo().GetX2() )
					nRightEdge = GetSelectionInfo().GetSelectionRange().GetTo().GetX2();
			}else{
				if( nRightEdge < GetSelectionInfo().GetSelectionRange().GetFrom().GetX2() )
					nRightEdge = GetSelectionInfo().GetSelectionRange().GetFrom().GetX2();
			}
		}

		// フリーカーソルモード かつ キャレット位置がテキストの幅より右側
		if( ViewSettings().m_sGeneral.m_bIsFreeCursorMode && nRightEdge < GetCaret().GetCaretLayoutPos().GetX2() )
			nRightEdge = GetCaret().GetCaretLayoutPos().GetX2();

		// 右マージン分（3桁）を考慮しつつnWidthを超えないようにする
		CLayoutXInt layout3Keta = GetTextMetrics().GetLayoutXDefault(CKetaXInt(3));
		nWidth = t_min( nRightEdge + layout3Keta, nWidth );
	}

	return nWidth;
}

/*! オーバーレイ縦スクロールバーの見た目と位置を現在のテーマ・DPI に合わせる */
void CEditView::UpdateOverlayVScrollBar()
{
	if( nullptr == m_hwndVScrollBar ){
		return;
	}
	const auto mode = ViewSettings().m_sWindow.m_bDarkMode
		? theme::ThemeMode::Dark : theme::ThemeMode::Light;
	const auto palette = theme::CThemeService::EffectivePalette( mode );
	const auto colors = workbench::controls::ResolveOverlayScrollbarColors(palette, palette.Color(theme::ColorRole::Canvas));
	m_cOverlayVScrollBar.SetColors( colors );
	m_cOverlayVScrollBar.SetDpi( std::max( 1u, ::GetDpiForWindow( GetHwnd() ) ) );
	// 実体のコントロールは非表示なので、置き場所は明示的に与える。
	RECT rcBar{};
	::GetWindowRect( m_hwndVScrollBar, &rcBar );
	::MapWindowPoints( nullptr, GetHwnd(), reinterpret_cast<LPPOINT>( &rcBar ), 2 );
	m_cOverlayVScrollBar.SetBounds( rcBar );
	m_cOverlayVScrollBar.Update();
}

/*! オーバーレイ横スクロールバーの見た目と位置を現在のテーマ・DPI に合わせる */
void CEditView::UpdateOverlayHScrollBar()
{
	if( nullptr == m_hwndHScrollBar ){
		return;
	}
	const auto mode = ViewSettings().m_sWindow.m_bDarkMode
		? theme::ThemeMode::Dark : theme::ThemeMode::Light;
	const auto palette = theme::CThemeService::EffectivePalette( mode );
	const auto colors = workbench::controls::ResolveOverlayScrollbarColors(palette, palette.Color(theme::ColorRole::Canvas));
	m_cOverlayHScrollBar.SetColors( colors );
	m_cOverlayHScrollBar.SetDpi( std::max( 1u, ::GetDpiForWindow( GetHwnd() ) ) );
	RECT rcBar{};
	::GetWindowRect( m_hwndHScrollBar, &rcBar );
	::MapWindowPoints( nullptr, GetHwnd(), reinterpret_cast<LPPOINT>( &rcBar ), 2 );
	m_cOverlayHScrollBar.SetBounds( rcBar );
	m_cOverlayHScrollBar.Update();
}
