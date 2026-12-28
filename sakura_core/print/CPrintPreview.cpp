/*!	@file
	@brief 印刷プレビュー管理クラス

	@author YAZAKI
	@date 2002/1/11 新規作成
*/
/*
	Copyright (C) 2001, Stonee, jepro, genta
	Copyright (C) 2002, YAZAKI, aroka, MIK, genta
	Copyright (C) 2003, genta, かろと, おきた, KEITA
	Copyright (C) 2005, D.S.Koba
	Copyright (C) 2006, ryoji, Moca
	Copyright (C) 2008, nasukoji
	Copyright (C) 2012, ossan (ossan@ongs.net)
	Copyright (C) 2013, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include <algorithm>
#include "CPrintPreview.h"
#include "uiparts/HandCursor.h"
#include "doc/layout/CLayout.h"
#include "window/CEditWnd.h"
#include "dlg/CDlgCancel.h" /// 2002/2/3 aroka from here
#include "dlg/CDlgInput1.h" /// 2007.02.11 Moca
#include "CEditApp.h"
#include "uiparts/CGraphics.h"
#include "util/window.h"
#include "util/shell.h"
#include "env/CSakuraEnvironment.h"
// CColorStrategyは本来はCEditViewが必要だが、CEditWnd.hあたりでinclude済み
#include "view/colors/CColorStrategy.h"
#include "apiwrap/StdApi.h"
#include "apiwrap/StdControl.h"
#include "CSelectLang.h"
#include "sakura_rc.h"
#include "config/system_constants.h"
#include "apiwrap/DarkMode.h"

#define MIN_PREVIEW_ZOOM 10
#define MAX_PREVIEW_ZOOM 400

#define		LINE_RANGE_X	48		/* 水平方向の１回のスクロール幅 */
#define		LINE_RANGE_Y	24		/* 垂直方向の１回のスクロール幅 */

#define		PAGE_RANGE_X	160		/* 水平方向の１回のページスクロール幅 */
#define		PAGE_RANGE_Y	160		/* 垂直方向の１回のページスクロール幅 */

CPrint CPrintPreview::m_cPrint;		//!< 現在のプリンター情報 2003.05.02 かろと

/*! コンストラクタ
	印刷プレビューを表示するために必要な情報を初期化、領域確保。
	コントロールも作成する。
*/
CPrintPreview::CPrintPreview(CEditWnd* pParentWnd ) :
	m_pParentWnd( pParentWnd ),
	m_pLayoutMgr_Print(std::make_unique<CLayoutMgr>()) // 印刷用のレイアウト情報の作成
{
	/* 印刷プレビュー コントロール 作成 */
	CreatePrintPreviewControls();

	// 再描画用コンパチブルDC
	HDC hdc = ::GetDC( pParentWnd->GetHwnd() );
	m_hdcCompatDC = ::CreateCompatibleDC( hdc );
	::ReleaseDC( pParentWnd->GetHwnd(), hdc );
}

int CPrintPreview::LineNumberColumns() const
{
	return m_pParentWnd->GetActiveView().GetTextArea().DetectWidthOfLineNumberArea_calculate(m_pLayoutMgr_Print.get());
}

CPrintPreview::~CPrintPreview()
{
	/* 印刷プレビュー コントロール 破棄 */
	DestroyPrintPreviewControls();
	
	/* 印刷用のレイアウト情報の削除 */
	m_pLayoutMgr_Print.reset();
	
	/* フォント幅キャッシュを編集モードに戻す */
	SelectCharWidthCache( CWM_FONT_EDIT, CWM_CACHE_NEUTRAL );

	// 2006.08.17 Moca CompatDC削除。CEditWndから移設
	// 再描画用メモリBMP
	if( m_hbmpCompatBMP != nullptr ){
		// 再描画用メモリBMP(OLD)
		::SelectObject( m_hdcCompatDC, m_hbmpCompatBMPOld );
		::DeleteObject( m_hbmpCompatBMP );
	}
	// 再描画用コンパチブルDC
	if( m_hdcCompatDC != nullptr ){
		::DeleteDC( m_hdcCompatDC );
	}
}

/*!	印刷プレビュー時の、WM_PAINTを処理

	@date 2007.02.11 Moca プレビューを滑らかにする機能．
		拡大描画してから縮小することでアンチエイリアス効果を出す．
*/
LRESULT CPrintPreview::OnPaint(cxx::WindowMessage::Handle hwnd)
{
	PAINTSTRUCT		ps;
	HDC				hdcOld = ::BeginPaint( hwnd, &ps );
	HDC				hdc = m_hdcCompatDC;	//	親ウィンドウのComatibleDCに描く

	/* 印刷プレビュー 操作バー */
	
	// BMPはあとで縮小コピーするので拡大して作画する必要あり

	// クライアント領域全体をグレーで塗りつぶす
	{
		RECT bmpRc;
		::GetClientRect( hwnd, &bmpRc );
		bmpRc.right  = (bmpRc.right  * m_nbmpCompatScale) / COMPAT_BMP_BASE;
		bmpRc.bottom = (bmpRc.bottom * m_nbmpCompatScale) / COMPAT_BMP_BASE;
		::MyFillRect( hdc, bmpRc, (HBRUSH)::GetStockObject( GRAY_BRUSH ) );
	}

	// ツールバー高さ -> nToolBarHeight
	int nToolBarHeight = 0;
	if( nullptr != m_hwndPrintPreviewBar ){
		RECT rc;
		::GetWindowRect( m_hwndPrintPreviewBar, &rc );
		nToolBarHeight = rc.bottom - rc.top;
	}

	// プリンター情報の表示 -> IDD_PRINTPREVIEWBAR右上のSTATICへ
	WCHAR	szText[1024];
	ApiWrap::DlgItem_SetText(
		m_hwndPrintPreviewBar,
		IDC_STATIC_PRNDEV,
		m_pPrintSetting->m_mdmDevMode.DeviceName()
	);

	// 要素情報の表示 -> IDD_PRINTPREVIEWBAR右下のSTATICへ
	WCHAR	szPaperName[256];
	CPrint::GetPaperName( m_pPrintSetting->m_mdmDevMode.PaperSize() , szPaperName );
	auto_sprintf(
		szText,
		L"%s  %s",
		szPaperName,
		(m_pPrintSetting->m_mdmDevMode.Orientation() & DMORIENT_LANDSCAPE) ? LS(STR_ERR_DLGPRNPRVW1) : LS(STR_ERR_DLGPRNPRVW2)
	);
	ApiWrap::DlgItem_SetText( m_hwndPrintPreviewBar, IDC_STATIC_PAPER, szText );

	// バックグラウンド モードを変更
	::SetBkMode( hdc, TRANSPARENT );

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                        マッピング                           //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	// マッピングモードの変更
	int nMapModeOld =
	::SetMapMode( hdc, MM_LOMETRIC );
	::SetMapMode( hdc, MM_ANISOTROPIC );

	// 出力倍率の変更
	SIZE			sz;
	::GetWindowExtEx( hdc, &sz );
	int nCx = sz.cx;
	int nCy = sz.cy;
	nCx = (int)( ((long)nCx) * 100L / ((long)m_nPreview_Zoom) );
	nCy = (int)( ((long)nCy) * 100L / ((long)m_nPreview_Zoom) );
	// 作画時は、 COMPAT_BMP_SCALE/COMPAT_BMP_BASE倍の座標 (SetWindowExtExは逆なので反対になる)
	nCx = (nCx * COMPAT_BMP_BASE) / m_nbmpCompatScale;
	nCy = (nCy * COMPAT_BMP_BASE) / m_nbmpCompatScale;
	::SetWindowExtEx( hdc, nCx, nCy, &sz );

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                         フォント                            //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	// フォント作成
	CreateFonts( hdc );
	// 印刷用半角フォントに設定し、以前のフォントを保持
	HFONT	hFontOld = (HFONT)::SelectObject( hdc, m_hFontHan );

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           原点                              //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	// 操作ウィンドウの下に物理座標原点を移動
	POINT poViewPortOld;
	::SetViewportOrgEx(
		hdc,
		((-1 * m_nPreviewHScrollPos) * m_nbmpCompatScale) / COMPAT_BMP_BASE, 
		((nToolBarHeight + m_nPreviewVScrollPos) * m_nbmpCompatScale) / COMPAT_BMP_BASE,
		&poViewPortOld
	);

	// 以下 0.1mm座標でレンダリング

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           背景                              //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	// 用紙の描画
	int	nDirectY = -1;	//	Y座標の下をプラス方向にするため？
	::Rectangle( hdc,
		m_nPreview_ViewMarginLeft,
		nDirectY * ( m_nPreview_ViewMarginTop ),
		m_nPreview_ViewMarginLeft + m_nPreview_PaperAllWidth + 1,
		nDirectY * (m_nPreview_ViewMarginTop + m_nPreview_PaperAllHeight + 1 )
	);

	// マージン枠の表示
	CGraphics gr(hdc);
	gr.SetPen( RGB(128,128,128) ); // 2006.08.14 Moca 127を128に変更
	::Rectangle( hdc,
		m_nPreview_ViewMarginLeft + m_pPrintSetting->LeftMargin(),
		nDirectY * ( m_nPreview_ViewMarginTop + m_pPrintSetting->TopMargin() ),
		m_nPreview_ViewMarginLeft + m_nPreview_PaperAllWidth - m_pPrintSetting->RightMargin() + 1,
		nDirectY * ( m_nPreview_ViewMarginTop + m_nPreview_PaperAllHeight - m_pPrintSetting->BottomMargin() )
	);
	gr.ClearPen();

	::SetTextColor( hdc, RGB( 0, 0, 0 ) );

	CMyRect cRect;	/* 紙の大きさをあらわすRECT */
	cRect.left   = m_nPreview_ViewMarginLeft +                             m_pPrintSetting->LeftMargin() + 5;
	cRect.right  = m_nPreview_ViewMarginLeft + m_nPreview_PaperAllWidth - (m_pPrintSetting->RightMargin() + 5);
	cRect.top    = nDirectY * ( m_nPreview_ViewMarginTop +                              m_pPrintSetting->TopMargin() + 5);
	cRect.bottom = nDirectY * ( m_nPreview_ViewMarginTop + m_nPreview_PaperAllHeight - (m_pPrintSetting->BottomMargin() + 5));

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                         テキスト                            //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

	int nHeaderHeight = CPrint::CalcHeaderHeight( m_pPrintSetting );

	// ヘッダー
	if( nHeaderHeight ){
		DrawHeaderFooter( hdc, cRect, true );
	}

	CColorStrategy* pStrategyStart = DrawPageTextFirst( m_nCurPageNum );

	// 印刷/印刷プレビュー ページテキストの描画
	DrawPageText(
		hdc,
		m_nPreview_ViewMarginLeft + m_pPrintSetting->LeftMargin(),
		m_nPreview_ViewMarginTop  + m_pPrintSetting->TopMargin() + nHeaderHeight*2,
		m_nCurPageNum,
		nullptr,
		pStrategyStart
	);

	// フッター
	if( CPrint::CalcFooterHeight( m_pPrintSetting ) ){
		DrawHeaderFooter( hdc, cRect, false );
	}

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                          後始末                             //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//	印刷前のフォントに戻す
	::SelectObject( hdc, hFontOld );

	// マッピングモードの変更
	::SetMapMode( hdc, nMapModeOld );

	//	印刷用フォント破棄
	DestroyFonts();

	// 物理座標原点をもとに戻す
	::SetViewportOrgEx( hdc, poViewPortOld.x, poViewPortOld.y, nullptr );

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                       実画面へ転送                          //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	// メモリＤＣを利用した再描画の場合はメモリＤＣに描画した内容を画面へコピーする
	// The destination is in device pixels. Only the source uses the
	// supersampling ratio, so the invalidated region needs no DPtoLP.
	if( 1 == (m_nbmpCompatScale / COMPAT_BMP_BASE) ){
		::BitBlt(
			hdcOld,
			ps.rcPaint.left,
			ps.rcPaint.top,
			ps.rcPaint.right - ps.rcPaint.left,
			ps.rcPaint.bottom - ps.rcPaint.top,
			hdc,
			ps.rcPaint.left,
			ps.rcPaint.top,
			SRCCOPY
		);
	}
	else{
		int stretchModeOld = SetStretchBltMode( hdcOld, STRETCH_HALFTONE );
		::StretchBlt(
			hdcOld,
			ps.rcPaint.left,
			ps.rcPaint.top,
			ps.rcPaint.right - ps.rcPaint.left,
			ps.rcPaint.bottom - ps.rcPaint.top,
			hdc,
			(ps.rcPaint.left * m_nbmpCompatScale) / COMPAT_BMP_BASE,
			(ps.rcPaint.top * m_nbmpCompatScale) / COMPAT_BMP_BASE,
			((ps.rcPaint.right - ps.rcPaint.left) * m_nbmpCompatScale) / COMPAT_BMP_BASE,
			((ps.rcPaint.bottom - ps.rcPaint.top) * m_nbmpCompatScale) / COMPAT_BMP_BASE,
			SRCCOPY
		);
		SetStretchBltMode( hdcOld, stretchModeOld );
	}
	::EndPaint( hwnd, &ps );
	return 0L;
}

LRESULT CPrintPreview::OnSize(UINT mode, int cx, int cy)
{
	/* 印刷プレビュー 操作バー */
	int nToolBarHeight = 0;
	if( nullptr != m_hwndPrintPreviewBar ){
		RECT			rc;
		::GetWindowRect( m_hwndPrintPreviewBar, &rc );
		nToolBarHeight = rc.bottom - rc.top;
		::MoveWindow( m_hwndPrintPreviewBar, 0, 0, cx, nToolBarHeight, TRUE );
	}

	/* 印刷プレビュー 垂直スクロールバーウィンドウ */
	int	nCxVScroll = ::GetSystemMetrics( SM_CXVSCROLL );
	int	nCyVScroll = ::GetSystemMetrics( SM_CYVSCROLL );
	if( nullptr != m_hwndVScrollBar ){
		::MoveWindow( m_hwndVScrollBar, cx - nCxVScroll, nToolBarHeight, nCxVScroll, cy - nCyVScroll - nToolBarHeight, TRUE );
	}
	
	/* 印刷プレビュー 水平スクロールバーウィンドウ */
	int	nCxHScroll = ::GetSystemMetrics( SM_CXHSCROLL );
	int	nCyHScroll = ::GetSystemMetrics( SM_CYHSCROLL );
	if( nullptr != m_hwndHScrollBar ){
		::MoveWindow( m_hwndHScrollBar, 0, cy - nCyHScroll, cx - nCxVScroll, nCyHScroll, TRUE );
	}
	
	/* 印刷プレビュー サイズボックスウィンドウ */
	if( nullptr != m_hwndSizeBox){
		::MoveWindow( m_hwndSizeBox, cx - nCxVScroll, cy - nCyHScroll, nCxHScroll, nCyVScroll, TRUE );
	}

	HDC			hdc = ::GetDC( m_pParentWnd->GetHwnd() );
	int nMapModeOld = ::SetMapMode( hdc, MM_LOMETRIC );
	::SetMapMode( hdc, MM_ANISOTROPIC );

	/* 出力倍率の変更 */
	SIZE		sz;
	::GetWindowExtEx( hdc, &sz );
	int nCx = sz.cx;
	int nCy = sz.cy;
	nCx = (int)( ((long)nCx) * 100L / ((long)m_nPreview_Zoom) );
	nCy = (int)( ((long)nCy) * 100L / ((long)m_nPreview_Zoom) );
	::SetWindowExtEx( hdc, nCx, nCy, &sz );

	/* ビューのサイズ */
	POINT		po;
	po.x = m_nPreview_PaperAllWidth + m_nPreview_ViewMarginLeft * 2;
	po.y = m_nPreview_PaperAllHeight + m_nPreview_ViewMarginTop * 2;
	::LPtoDP( hdc, &po, 1 );

	/* 再描画用メモリＢＭＰ */
	if( m_hbmpCompatBMP != nullptr ){
		::SelectObject( m_hdcCompatDC, m_hbmpCompatBMPOld );	/* 再描画用メモリＢＭＰ(OLD) */
		::DeleteObject( m_hbmpCompatBMP );
	}
	// 2007.02.11 Moca プレビューを滑らかにする
	if( BST_CHECKED == ::IsDlgButtonChecked( m_hwndPrintPreviewBar, IDC_CHECK_ANTIALIAS ) ){
		m_nbmpCompatScale = COMPAT_BMP_SCALE;
	}else{
		// Win9x: BASE = SCALE で 1:1
		m_nbmpCompatScale = COMPAT_BMP_BASE;
	}
	m_hbmpCompatBMP = ::CreateCompatibleBitmap( hdc, (cx * m_nbmpCompatScale + COMPAT_BMP_BASE - 1) / COMPAT_BMP_BASE,
		(cy * m_nbmpCompatScale + COMPAT_BMP_BASE - 1) / COMPAT_BMP_BASE);
	m_hbmpCompatBMPOld = (HBITMAP)::SelectObject( m_hdcCompatDC, m_hbmpCompatBMP );

	::SetMapMode( hdc, nMapModeOld );

	::ReleaseDC( m_pParentWnd->GetHwnd(), hdc );

	/* 印刷プレビュー：ビュー幅(ピクセル) */
	m_nPreview_ViewWidth = abs( po.x );
	
	/* 印刷プレビュー：ビュー高さ(ピクセル) */
	m_nPreview_ViewHeight = abs( po.y );
	
	/* 印刷プレビュー スクロールバー初期化 */
	InitPreviewScrollBar();
	
	/* 印刷プレビュー スクロールバーの初期化 */
	
	m_pParentWnd->SetDragPosOrg(CMyPoint(0,0));
	m_pParentWnd->SetDragMode(true);
	OnMouseMove({0, 0});
	m_pParentWnd->SetDragMode(false);
	//	SizeBox問題テスト
	if( nullptr != m_hwndSizeBox ){
		if( mode == SIZE_MAXIMIZED ){
			::ShowWindow( m_hwndSizeBox, SW_HIDE );
		}else
		if( mode == SIZE_RESTORED ){
			if( ::IsZoomed( m_pParentWnd->GetHwnd() ) ){
				::ShowWindow( m_hwndSizeBox, SW_HIDE );
			}else{
				::ShowWindow( m_hwndSizeBox, SW_SHOW );
			}
		}else{
			::ShowWindow( m_hwndSizeBox, SW_SHOW );
		}
	}
	::InvalidateRect( m_pParentWnd->GetHwnd(), nullptr, TRUE );
	return 0L;
}

/*!
	@date 2006.08.14 Moca SB_TOP, SB_BOTTOMへの対応
*/
LRESULT CPrintPreview::OnScroll(WORD code, cxx::WindowMessage::Handle scrollBar)
{
	// A delayed wheel notification may refer to a scrollbar of a previous preview.
	if (!scrollBar || (scrollBar != m_hwndVScrollBar && scrollBar != m_hwndHScrollBar)) return 0;
	SCROLLINFO info{};
	info.cbSize = sizeof(info);
	info.fMask = SIF_PAGE | SIF_POS | SIF_RANGE | SIF_TRACKPOS;
	if (!::GetScrollInfo(scrollBar, SB_CTL, &info)) return 0;

	// Keep the preview's position as the reference even if a driver updates
	// the control first. The vertical bitmap offset has the opposite sign.
	const bool vertical = scrollBar == m_hwndVScrollBar;
	const int current = vertical ? -m_nPreviewVScrollPos : m_nPreviewHScrollPos;
	const int last = std::max(0, info.nMax - static_cast<int>(info.nPage) + 1);
	int next = current;
	switch (code) {
	case SB_LINEUP:   next -= LINE_RANGE_Y; break;
	case SB_LINEDOWN: next += LINE_RANGE_Y; break;
	case SB_PAGEUP:   next -= PAGE_RANGE_Y; break;
	case SB_PAGEDOWN: next += PAGE_RANGE_Y; break;
	case SB_THUMBPOSITION:
	case SB_THUMBTRACK: next = info.nTrackPos; break;
	case SB_TOP: next = 0; break;
	case SB_BOTTOM: next = info.nMax; break;
	default: return 0;
	}
	next = std::clamp(next, 0, last);
	if (next == current) return 0;
	info.fMask = SIF_POS;
	info.nPos = next;
	::SetScrollInfo(scrollBar, SB_CTL, &info, TRUE);
	if (vertical) m_nPreviewVScrollPos = -next;
	else m_nPreviewHScrollPos = next;
	const int move = current - next;
	::ScrollWindowEx(m_pParentWnd->GetHwnd(), vertical ? 0 : move, vertical ? move : 0,
		nullptr, nullptr, nullptr, nullptr, SW_ERASE | SW_INVALIDATE);
	return 0;
}

LRESULT CPrintPreview::OnMouseMove(POINT point)
{
	/* 手カーソル */
	SetHandCursor();		// Hand Cursorを設定 2013/1/29 Uchi
	if( !m_pParentWnd->GetDragMode() ){
		return 0;
	}
	const auto [xPos, yPos] = point;
	RECT rc{};
	::GetClientRect(m_pParentWnd->GetHwnd(), &rc);
	if( !PtInRect( &rc, point ) ){	//	プレビュー内かチェック。
		return 0;
	}

	//	Y軸
	SCROLLINFO	siV;
	siV.cbSize = sizeof( siV );
	siV.fMask = SIF_PAGE | SIF_POS | SIF_RANGE | SIF_TRACKPOS;
	GetScrollInfo( m_hwndVScrollBar, SB_CTL, &siV );
	int			nMoveY;
	if( m_SCROLLBAR_VERT ){
		int		nNowPosY = siV.nTrackPos;
		nMoveY = m_pParentWnd->GetDragPosOrg().y - yPos;

		int		nNewPosY = nNowPosY + nMoveY;
		if( nNewPosY < 0 ){
			nNewPosY = 0;
		}else
		if( nNewPosY > (int)(siV.nMax - siV.nPage + 1) ){
			nNewPosY = (int)(siV.nMax - siV.nPage + 1);
		}
		nMoveY = nNowPosY - nNewPosY;
		siV.fMask = SIF_POS;
		siV.nPos = nNewPosY;
		SetScrollInfo( m_hwndVScrollBar, SB_CTL, &siV, TRUE );
		m_nPreviewVScrollPos = -1 * nNewPosY;
	}else{
		nMoveY = 0;
	}

	//	X軸
	SCROLLINFO	siH;
	siH.cbSize = sizeof( siH );
	siH.fMask = SIF_PAGE | SIF_POS | SIF_RANGE | SIF_TRACKPOS;
	GetScrollInfo( m_hwndHScrollBar, SB_CTL, &siH );
	int			nMoveX;
	if( m_SCROLLBAR_HORZ ){
		int		nNowPosX = siH.nTrackPos;
		nMoveX = m_pParentWnd->GetDragPosOrg().x - xPos;
		
		int		nNewPosX = nNowPosX + nMoveX;
		if( nNewPosX < 0 ){
			nNewPosX = 0;
		}else
		if( nNewPosX > (int)(siH.nMax - siH.nPage + 1) ){
			nNewPosX = (int)(siH.nMax - siH.nPage + 1);
		}
		nMoveX = nNowPosX - nNewPosX;
		siH.fMask = SIF_POS;
		siH.nPos = nNewPosX;
		SetScrollInfo( m_hwndHScrollBar, SB_CTL, &siH, TRUE );
		m_nPreviewHScrollPos = nNewPosX;
	}else{
		nMoveX = 0;
	}

	m_pParentWnd->SetDragPosOrg(CMyPoint(xPos,yPos));
	/* 描画 */
	ScrollWindowEx( m_pParentWnd->GetHwnd(), nMoveX, nMoveY, nullptr, nullptr, nullptr , nullptr, SW_ERASE | SW_INVALIDATE );
	return 0;
}

LRESULT CPrintPreview::OnMouseWheel(short zDelta)
{
	int		nScrollCode;
	if( 0 < zDelta ){
		nScrollCode = SB_LINEUP;
	}else{
		nScrollCode = SB_LINEDOWN;
	}

	int		i;
	for( i = 0; i < 3; ++i ){
		/* 印刷プレビュー 垂直スクロールバーメッセージ処理 WM_VSCROLL */
		::PostMessageAny( m_pParentWnd->GetHwnd(), WM_VSCROLL, MAKELONG( nScrollCode, 0 ), cxx::WindowMessage::ToLong(m_hwndVScrollBar) );

		/* 処理中のユーザー操作を可能にする */
		if( !::BlockingHook( nullptr ) ){
			return -1;
		}
	}
	return 0;
}

void CPrintPreview::OnChangeSetting()
{
	if( m_bLockSetting ){
		m_bDemandUpdateSetting = true;
		return;
	}
	m_bDemandUpdateSetting = false;
	*m_pPrintSetting = *m_pPrintSettingOrg;
	OnChangePrintSetting();
}

void CPrintPreview::OnChangePrintSetting( void )
{
	HDC		hdc = ::GetDC( m_pParentWnd->GetHwnd() );
	::SetMapMode( hdc, MM_LOMETRIC ); //MM_HIMETRIC それぞれの論理単位は、0.01 mm にマップされます
	::SetMapMode( hdc, MM_ANISOTROPIC );

	::EnumFontFamilies(
		hdc,
		nullptr,
		(FONTENUMPROC)CPrintPreview::MyEnumFontFamProc,
		cxx::WindowMessage::ToLong(this)
	);
	SelectCharWidthCache( CWM_FONT_PRINT, CWM_CACHE_LOCAL );
	const LOGFONT aLogFontArray[] = {m_lfPreviewHan, m_lfPreviewZen};
	InitCharWidthCacheFromDC( aLogFontArray, CWM_FONT_PRINT, hdc );

	bool bLockOld = m_bLockSetting;
	m_bLockSetting = true;

	// 2009.08.08 印刷で用紙サイズ、横指定が効かない問題対応 syat
	/* DEVMODE構造体が設定されていなかったら既定のプリンターを設定 */
	if( m_pPrintSetting->m_mdmDevMode.DeviceName()[0] == L'\0' ){
		GetDefaultPrinterInfo();
	}

	/* 印刷プレビュー表示情報 */
	m_nPreview_LineNumberColumns = 0;	/* 行番号エリアの幅(文字数) */

	/* 行番号を表示するか */
	if( m_pPrintSetting->ShowLineNumbers() ){
		/* 行番号表示に必要な桁数を計算 */
		m_nPreview_LineNumberColumns = LineNumberColumns();
	}
	/* 現在のページ設定の、用紙サイズと用紙方向を反映させる */
	m_pPrintSetting->PreparePaper();

	/* 印刷/プレビューに必要な情報を取得 */
	WCHAR	szErrMsg[1024];
	if( !m_cPrint.GetPrintMetrics(
		&m_pPrintSetting->m_mdmDevMode,	/* プリンター設定 DEVMODE用*/
		&m_nPreview_PaperAllWidth,		/* 用紙幅 */
		&m_nPreview_PaperAllHeight,		/* 用紙高さ */
		&m_nPreview_PaperWidth,			/* 用紙印刷有効幅 */
		&m_nPreview_PaperHeight,		/* 用紙印刷有効高さ */
		&m_nPreview_PaperOffsetLeft,	/* 印刷可能位置左端 */
		&m_nPreview_PaperOffsetTop,		/* 印刷可能位置上端 */
		szErrMsg						/* エラーメッセージ格納場所 */
	) ){
		/* エラーの場合、A4縦(210mm×297mm)で初期化 */
		m_nPreview_PaperAllWidth = 210 * 10;	/* 用紙幅 */
		m_nPreview_PaperAllHeight = 297 * 10;	/* 用紙高さ */
		m_nPreview_PaperWidth = 210 * 10;		/* 用紙印刷有効幅 */
		m_nPreview_PaperHeight = 297 * 10;		/* 用紙印刷有効高さ */
		m_nPreview_PaperOffsetLeft = 0;			/* 印刷可能位置左端 */
		m_nPreview_PaperOffsetTop = 0;			/* 印刷可能位置上端 */
		// DEVMODE構造体もA4縦で初期化 2003.07.03 かろと
		m_pPrintSetting->m_mdmDevMode.UsePreviewPaper(m_nPreview_PaperWidth, m_nPreview_PaperHeight);
	}else{
		if( m_pPrintSetting->PaperSize() != m_pPrintSetting->m_mdmDevMode.PaperSize() ){
			WCHAR	szPaperNameOld[256];
			WCHAR	szPaperNameNew[256];
			/* 用紙の名前を取得 */
			CPrint::GetPaperName( m_pPrintSetting->PaperSize() , szPaperNameOld );
			CPrint::GetPaperName( m_pPrintSetting->m_mdmDevMode.PaperSize() , szPaperNameNew );

			TopWarningMessage(
				m_pParentWnd->GetHwnd(),
				LS(STR_ERR_DLGPRNPRVW3),
				m_pPrintSetting->m_mdmDevMode.DeviceName(),
				szPaperNameOld,
				szPaperNameNew
			);
		}
	}
	/* 現在のページ設定の、用紙サイズと用紙方向を反映させる(エラーでA4縦になった場合も考慮してif文の外へ移動 2003.07.03 かろと) */
	m_pPrintSetting->AcceptDriverPaper();	// 用紙方向の反映忘れを修正 2003/07/03 かろと

	// プリンター設定はここで変更されるがそれぞれのウィンドウで再設定するので更新メッセージは投げない
	*m_pPrintSettingOrg = *m_pPrintSetting;

	m_nPreview_ViewMarginLeft = 8 * 10;		/* 印刷プレビュー：ビュー左端と用紙の間隔(1/10mm単位) */
	m_nPreview_ViewMarginTop = 8 * 10;		/* 印刷プレビュー：ビュー左端と用紙の間隔(1/10mm単位) */

	/* 行あたりの文字数(行番号込み) */
	m_bPreview_EnableColumns = CKetaXInt( CPrint::CalculatePrintableColumns( m_pPrintSetting, m_nPreview_PaperAllWidth, m_nPreview_LineNumberColumns ) );	/* 印字可能桁数/ページ */
	/* 縦方向の行数 */
	m_bPreview_EnableLines = CPrint::CalculatePrintableLines( m_pPrintSetting, m_nPreview_PaperAllHeight );			/* 印字可能行数/ページ */

	// 印字可能領域がない場合は印刷プレビューを終了する 2013.5.10 aroka
	if( m_bPreview_EnableColumns == 0 || m_bPreview_EnableLines == 0 ){
		CEditWnd* pcEditWnd = m_pParentWnd;
		pcEditWnd->PrintPreviewModeONOFF();
		pcEditWnd->SendStatusMessage( LS(STR_ERR_DLGPRNPRVW3_1) );
		return;
	}

	/* 印刷用のレイアウト管理情報の初期化 */
	m_pLayoutMgr_Print->Create( m_pParentWnd->GetDocument(), &m_pParentWnd->GetDocument()->m_cDocLineMgr );

	/* 印刷用のレイアウト情報の変更 */
	// タイプ別設定をコピー
	m_typePrint = m_pParentWnd->GetDocument()->m_cDocType.GetDocumentAttribute();
	const auto& documentLayout = m_pParentWnd->GetDocument()->m_cLayoutMgr;
	m_typePrint.ConfigurePrintLayout({
		m_bPreview_EnableColumns, documentLayout.GetTabSpaceKetas(), documentLayout.TabStops().Mode(),
		m_pPrintSetting->WordWrap(), m_pPrintSetting->KinsokuHead(), m_pPrintSetting->KinsokuTail(),
		m_pPrintSetting->KinsokuReturn(), m_pPrintSetting->KinsokuPunctuation(),
	});
	const auto layout = m_typePrint.Layout();
	m_pLayoutMgr_Print->SetLayoutInfo(true, false, m_typePrint, layout.TabWidth(), layout.TsvMode(),
		layout.WrapWidth(), CLayoutXInt(m_pPrintSetting->FontWidth()), nullptr);
	m_nAllPageNum = (WORD)((Int)m_pLayoutMgr_Print->GetLineCount() / ( m_bPreview_EnableLines * m_pPrintSetting->Columns() ));		/* 全ページ数 */
	if( 0 < m_pLayoutMgr_Print->GetLineCount() % ( m_bPreview_EnableLines * m_pPrintSetting->Columns() ) ){
		m_nAllPageNum++;
	}
	if( m_nAllPageNum <= m_nCurPageNum ){	/* 現在のページ */
		m_nCurPageNum = 0;
	}

	/* WM_SIZE 処理 */
	RECT	rc;
	::GetClientRect( m_pParentWnd->GetHwnd(), &rc );
	OnSize(SIZE_RESTORED, rc.right - rc.left, rc.bottom - rc.top);
	::ReleaseDC( m_pParentWnd->GetHwnd(), hdc );
	/* プレビュー ページ指定 */
	OnPreviewGoPage( m_nCurPageNum );
	m_bLockSetting = bLockOld;

	// 2014.07.23 レイアウト行番号で行番号幅が合わない時は再計算
	if( m_pPrintSetting->ShowLineNumbers() ){
		/* 行番号表示に必要な桁数を計算 */
		int tempLineNum = LineNumberColumns();
		if( m_nPreview_LineNumberColumns != tempLineNum ){
			OnChangeSetting();
		}
	}
	if( m_bDemandUpdateSetting ){
		// やりなおし
		OnChangeSetting();
	}
	return;
}

/*! @brief ページ番号直接指定によるジャンプ

	@author Moca
**/
void CPrintPreview::OnPreviewGoDirectPage( void )
{
	const int  INPUT_PAGE_NUM_LEN = 12;

	CDlgInput1 cDlgInputPage;
	WCHAR      szMessage[512];
	WCHAR      szPageNum[INPUT_PAGE_NUM_LEN];
	
	auto_sprintf( szMessage, LS(STR_ERR_DLGPRNPRVW4) , m_nAllPageNum );
	auto_sprintf( szPageNum, L"%d", m_nCurPageNum + 1 );

	BOOL bDlgInputPageResult=cDlgInputPage.DoModal(
		CEditApp::getInstance()->GetAppInstance(),
		m_hwndPrintPreviewBar, 
		LS(STR_ERR_DLGPRNPRVW5),
		szMessage,
		int(std::size(szPageNum)) - 1,
		szPageNum
	);
	if( FALSE != bDlgInputPageResult ){
		int i;
		auto nPageNumLen = int(wcslen(szPageNum));
		for( i = 0; i < nPageNumLen;  i++ ){
			if( !(L'0' <= szPageNum[i] &&  szPageNum[i] <= L'9') ){
				return;
			}
		}
		int nPage = _wtoi( szPageNum );
		OnPreviewGoPage( nPage - 1 );
	}
}

void CPrintPreview::OnPreviewGoPage( int nPage )
{
	if( m_nAllPageNum <= nPage ){	/* 現在のページ */
		nPage = m_nAllPageNum - 1;
	}
	if( 0 > nPage ){				/* 現在のページ */
		nPage = 0;
	}
	m_nCurPageNum = (short)nPage;

	//	2008.01.29 nasukoji	印刷枚数が2枚の時操作できなくなることへの対処（SetFocusを移動）
	//	2008.02.01 genta : ボタンのフォーカスが元の動作になるようにするため，
	//		前ボタンのDisableを後ろへ移動した．
	//		操作できない現象は「次へ」がDisableにも関わらずフォーカスを与えていたため．
	//		次・前どちらも，ボタン有効化→フォーカス移動→ボタン無効化の順にした
	if( 0 < m_nCurPageNum ){
		//	前のページボタンをオン
		::EnableWindow( ::GetDlgItem( m_hwndPrintPreviewBar, IDC_BUTTON_PREVPAGE ), TRUE );
	}

	if( m_nAllPageNum <= m_nCurPageNum + 1 ){
		//	最後のページのときは、次のページボタンをオフ。
		//	Jul. 18, 2001 genta FocusのあるWindowをDisableにすると操作できなくなるのを回避
		//	Mar. 9, 2003 genta 1ページしか無いときは「前へ」ボタンもDisableされているので、
		//	最後のページまで達したら「戻る」にフォーカスを移すように
		::SetFocus( ::GetDlgItem( m_hwndPrintPreviewBar, IDCANCEL ));
		::EnableWindow( ::GetDlgItem( m_hwndPrintPreviewBar, IDC_BUTTON_NEXTPAGE ), FALSE );
	}else{
		//	次のページボタンをオン。
		::EnableWindow( ::GetDlgItem( m_hwndPrintPreviewBar, IDC_BUTTON_NEXTPAGE ), TRUE );
	}

	if( 0 == m_nCurPageNum ){
		//	最初のページのときは、前のページボタンをオフ。
		//	Jul. 18, 2001 genta FocusのあるWindowをDisableにすると操作できなくなるのを回避
		::SetFocus( ::GetDlgItem( m_hwndPrintPreviewBar, IDC_BUTTON_NEXTPAGE ));
		::EnableWindow( ::GetDlgItem( m_hwndPrintPreviewBar, IDC_BUTTON_PREVPAGE ), FALSE );
	}
	wchar_t	szEdit[1024];
	auto_sprintf( szEdit, LS(STR_ERR_DLGPRNPRVW6), m_nCurPageNum + 1, m_nAllPageNum );
	ApiWrap::DlgItem_SetText( m_hwndPrintPreviewBar, IDC_STATIC_PAGENUM, szEdit );

	auto_sprintf( szEdit, L"%d %%", m_nPreview_Zoom );
	ApiWrap::DlgItem_SetText( m_hwndPrintPreviewBar, IDC_STATIC_ZOOM, szEdit );

	::InvalidateRect( m_pParentWnd->GetHwnd(), nullptr, TRUE );
	return;
}

void CPrintPreview::OnPreviewZoom( BOOL bZoomUp )
{
	if( bZoomUp ){
		m_nPreview_Zoom += 10;	/* 印刷プレビュー倍率 */
		if( MAX_PREVIEW_ZOOM < m_nPreview_Zoom ){
			m_nPreview_Zoom = MAX_PREVIEW_ZOOM;
		}
	}else{
		/* スクロール位置を調整 */
		m_nPreviewVScrollPos = 0;
		m_nPreviewHScrollPos = 0;

		m_nPreview_Zoom -= 10;	/* 印刷プレビュー倍率 */
		if( MIN_PREVIEW_ZOOM > m_nPreview_Zoom ){
			m_nPreview_Zoom = MIN_PREVIEW_ZOOM;
		}
	}
	
	//	縮小ボタンのON/OFF
	if( MIN_PREVIEW_ZOOM == m_nPreview_Zoom ){
		// 2013.05.30 FocusがDisableなウィンドウだとマウススクロールできない対策
		const auto focus = ::GetFocus();
		if( focus == GetDlgItem( m_hwndPrintPreviewBar, IDC_BUTTON_ZOOMDOWN ) ){
			::SetFocus( m_pParentWnd->GetHwnd() );
		}
		::EnableWindow( ::GetDlgItem( m_hwndPrintPreviewBar, IDC_BUTTON_ZOOMDOWN ), FALSE );
	}else{
		::EnableWindow( ::GetDlgItem( m_hwndPrintPreviewBar, IDC_BUTTON_ZOOMDOWN ), TRUE );
	}
	//	拡大ボタンのON/OFF
	if( MAX_PREVIEW_ZOOM == m_nPreview_Zoom ){
		// 2013.05.30 FocusがDisableなウィンドウだとマウススクロールできない対策
		const auto focus = ::GetFocus();
		if( focus == GetDlgItem( m_hwndPrintPreviewBar, IDC_BUTTON_ZOOMUP ) ){
			::SetFocus( m_pParentWnd->GetHwnd() );
		}
		::EnableWindow( ::GetDlgItem( m_hwndPrintPreviewBar, IDC_BUTTON_ZOOMUP ), FALSE );
	}else{
		::EnableWindow( ::GetDlgItem( m_hwndPrintPreviewBar, IDC_BUTTON_ZOOMUP ), TRUE );
	}

	wchar_t	szEdit[1024];
	auto_sprintf( szEdit, L"%d %%", m_nPreview_Zoom );
	ApiWrap::DlgItem_SetText( m_hwndPrintPreviewBar, IDC_STATIC_ZOOM, szEdit );

	/* WM_SIZE 処理 */
	RECT		rc1;
	::GetClientRect( m_pParentWnd->GetHwnd(), &rc1 );
	OnSize(SIZE_RESTORED, rc1.right - rc1.left, rc1.bottom - rc1.top);

	/* 印刷プレビュー スクロールバー初期化 */
	InitPreviewScrollBar();

	/* 再描画 */
	::InvalidateRect( m_pParentWnd->GetHwnd(), nullptr, TRUE );
	return;
}

/*!
	滑らか
	チェック時、2倍(COMPAT_BMP_SCALE/COMPAT_BMP_BASE)サイズでレンダリングする
*/
void CPrintPreview::OnCheckAntialias( void )
{
	/* WM_SIZE 処理 */
	RECT	rc;
	::GetClientRect( m_pParentWnd->GetHwnd(), &rc );
	OnSize(SIZE_RESTORED, rc.right - rc.left, rc.bottom - rc.top);
}

/*!
	印刷
*/
void CPrintPreview::OnPrint( void )
{
	HDC			hdc;
	WCHAR		szJobName[256 + 1];
	WCHAR		szProgress[100];
	WCHAR		szErrMsg[1024];
	int			nDirectY = -1;
	int			i;
	HFONT		hFontOld;	//	OnPrint以前のフォント

	if( 0 == m_nAllPageNum ){
		TopWarningMessage( m_pParentWnd->GetHwnd(), LS(STR_ERR_DLGPRNPRVW7) );
		return;
	}

	/* プリンターに渡すジョブ名を生成 */
	if( ! m_pParentWnd->GetDocument()->m_cDocFile.GetFilePathClass().IsValidPath() ){	/* 現在編集中のファイルのパス */
		wcscpy( szJobName, LS(STR_NO_TITLE2) );
	}else{
		WCHAR	szFileName[_MAX_FNAME];
		WCHAR	szExt[_MAX_EXT];
		_wsplitpath_s( m_pParentWnd->GetDocument()->m_cDocFile.GetFilePath(), nullptr, 0, nullptr, 0, szFileName, std::size(szFileName), szExt, std::size(szExt) );
		auto_snprintf_s(szJobName, std::size(szJobName), L"%s%s", szFileName, szExt );
	}

	/* 印刷範囲を指定できるプリンターダイアログを作成 */
	//	2003.05.02 かろと
	PRINTDLG pd;
	memset_raw( &pd, 0, sizeof(pd) );
#ifndef _DEBUG
// Debugモードで、hwndOwnerを指定すると、Win2000では落ちるので・・・
	pd.hwndOwner = m_pParentWnd->GetHwnd();
#endif
	pd.nMinPage = 1;
	pd.nMaxPage = m_nAllPageNum;
	pd.nFromPage = 1;
	pd.nToPage = m_nAllPageNum;
	pd.Flags = PD_ALLPAGES | PD_NOSELECTION | PD_USEDEVMODECOPIESANDCOLLATE;

	m_bLockSetting = true; // プリント設定でページ数がきまるのでロックする

	if( !m_cPrint.PrintDlg(&pd, &m_pPrintSetting->m_mdmDevMode) ){
		m_bLockSetting = false;
		if( m_bDemandUpdateSetting ){
			OnChangePrintSetting();
		}
		return;
	}
	if( m_pPrintSettingOrg->m_mdmDevMode != m_pPrintSetting->m_mdmDevMode ){
		m_pPrintSettingOrg->m_mdmDevMode = m_pPrintSetting->m_mdmDevMode;
		// 自分はLockで更新しない
		CAppNodeGroupHandle(0).PostMessageToAllEditors(
			MYWM_CHANGESETTING,
			0,
			PM_PRINTSETTING,
			CEditWnd::getInstance()->GetHwnd()
		);
	}

	// 印刷開始ページと、印刷ページ数を確認
	WORD		nFrom;
	WORD		nNum;
	if( 0 != (pd.Flags & PD_PAGENUMS) ){	// 2003.05.02 かろと
		nFrom = pd.nFromPage - 1;
		nNum  = pd.nToPage - nFrom;
	}else{
		nFrom = 0;
		nNum  = m_nAllPageNum;
	}

	/* 印刷過程を表示して、キャンセルするためのダイアログを作成 */
	CDlgCancel	cDlgPrinting;
	cDlgPrinting.DoModeless( CEditApp::getInstance()->GetAppInstance(), m_pParentWnd->GetHwnd(), IDD_PRINTING );
	ApiWrap::DlgItem_SetText( cDlgPrinting.GetHwnd(), IDC_STATIC_JOBNAME, szJobName );
	ApiWrap::DlgItem_SetText( cDlgPrinting.GetHwnd(), IDC_STATIC_PROGRESS, L"" );	// XPS対応 2013/5/8 Uchi

	/* 親ウィンドウを無効化 */
	::EnableWindow( m_pParentWnd->GetHwnd(), FALSE );

	// 2013.06.10 Moca キーワード強調設定をロックして、印刷中に共通設定を更新されないようにする
	CShareDataLockCounter lock;

	/* 印刷 ジョブ開始 */
	if( !m_cPrint.PrintOpen(
		szJobName,
		&m_pPrintSetting->m_mdmDevMode,	/* プリンター設定 DEVMODE用*/
		&hdc,
		szErrMsg						/* エラーメッセージ格納場所 */
	) ){
//		MYTRACE( L"%s\n", szErrMsg );
	}

	// 印刷用半角フォントと、印刷用全角フォントを作成
	CreateFonts( hdc );
	// 現在のフォントを印刷用半角フォントに設定＆以前のフォントを保持
	hFontOld = (HFONT)::SelectObject( hdc, m_hFontHan );

	/* 紙の大きさをあらわすRECTを設定 */
	CMyRect cRect;
	cRect.left   =                             m_pPrintSetting->LeftMargin() - m_nPreview_PaperOffsetLeft + 5;
	cRect.right  = m_nPreview_PaperAllWidth - (m_pPrintSetting->RightMargin() + m_nPreview_PaperOffsetLeft + 5);
	cRect.top    = nDirectY * (                              m_pPrintSetting->TopMargin() - m_nPreview_PaperOffsetTop + 5 );
	cRect.bottom = nDirectY * ( m_nPreview_PaperAllHeight - (m_pPrintSetting->BottomMargin() + m_nPreview_PaperOffsetTop + 5) );

	/* ヘッダー・フッターの$pを展開するために、m_nCurPageNumを保持 */
	WORD	nCurPageNumOld = m_nCurPageNum;
	CColorStrategy* pStrategy = DrawPageTextFirst( m_nCurPageNum );
	for( i = 0; i < nNum; ++i ){
		m_nCurPageNum = nFrom + (WORD)i;

		/* 印刷過程を表示 */
		//	Jun. 18, 2001 genta ページ番号表示の計算ミス修正
		auto_sprintf( szProgress, L"%d/%d", i + 1, nNum );
		ApiWrap::DlgItem_SetText( cDlgPrinting.GetHwnd(), IDC_STATIC_PROGRESS, szProgress );

		/* 印刷 ページ開始 */
		CPrint::PrintStartPage( hdc );

		//	From Here Jun. 26, 2003 かろと / おきた
		//	Windows 95/98ではStartPage()関数の呼び出し時に、属性はリセットされて既定値へ戻ります．
		//	このとき開発者は次のページの印刷を始める前にオブジェクトを選択し直し，
		//	マッピングモードをもう一度設定しなければなりません
		//	Windows NT/2000ではStartPageでも属性はリセットされません．

		/* マッピングモードの変更 */
		::SetMapMode( hdc, MM_LOMETRIC );		//それぞれの論理単位は、0.1 mm にマップされます
		::SetMapMode( hdc, MM_ANISOTROPIC );	//論理単位は、任意にスケーリングされた軸上の任意の単位にマップされます

		// 現在のフォントを印刷用半角フォントに設定
		::SelectObject( hdc, m_hFontHan );
		//	To Here Jun. 26, 2003 かろと / おきた

		int nHeaderHeight = CPrint::CalcHeaderHeight( m_pPrintSetting );

		// ヘッダー印刷
		if( nHeaderHeight ){
			DrawHeaderFooter( hdc, cRect, true );
		}

		const CLayoutInt	nPageTopLineNum = CLayoutInt( ((nFrom + i) * m_pPrintSetting->Columns()) * m_bPreview_EnableLines );
		const CLayout*		pcPageTopLayout = m_pLayoutMgr_Print->SearchLineByLayoutY( nPageTopLineNum );
		if (m_pPrintSetting->UseColor()
			&& !(i == 0)
			&& pcPageTopLayout->GetLogicOffset() == 0) {
			pStrategy = m_pool->GetStrategyByColor(pcPageTopLayout->GetColorTypePrev());
			m_pool->NotifyOnStartScanLogic();
			if (pStrategy) {
				pStrategy->InitStrategyStatus();
				pStrategy->SetStrategyColorInfo(pcPageTopLayout->GetColorInfo());
			}
		}
		// 印刷/印刷プレビュー ページテキストの描画
		pStrategy = DrawPageText(
			hdc,
			m_pPrintSetting->LeftMargin() - m_nPreview_PaperOffsetLeft ,
			m_pPrintSetting->TopMargin() - m_nPreview_PaperOffsetTop + nHeaderHeight*2,
			nFrom + i,
			&cDlgPrinting,
			pStrategy
		);

		// フッター印刷
		if( CPrint::CalcFooterHeight( m_pPrintSetting ) ){
			DrawHeaderFooter( hdc, cRect, false );
		}

		/* 印刷 ページ終了 */
		CPrint::PrintEndPage( hdc );

		/* 中断ボタン押下チェック */
		if( cDlgPrinting.IsCanceled() ){
			break;
		}
	}
	//	印刷前のフォントに戻す 2003.05.02 かろと hdc解放の前に処理順序を変更
	::SelectObject( hdc, hFontOld );

	/* 印刷 ジョブ終了 */
	CPrint::PrintClose( hdc );

	//	印刷用フォント破棄
	DestroyFonts();

	::EnableWindow( m_pParentWnd->GetHwnd(), TRUE );
	cDlgPrinting.CloseDialog( 0 );

	m_nCurPageNum = nCurPageNumOld;

	m_bLockSetting = false;

	// 印刷が終わったら、Previewから抜ける 2003.05.02 かろと
	m_pParentWnd->PrintPreviewModeONOFF();
	return;
}

// Tab文字をSpace文字に置換え
static void Tab2Space(wchar_t* pTrg)
{
	for (;*pTrg != L'\0'; pTrg++) {
		if (*pTrg == L'\t')	*pTrg = L' ';
	}
}

/*! 印刷/印刷プレビュー ヘッダー･フッターの描画
*/
void CPrintPreview::DrawHeaderFooter( HDC hdc, const CMyRect& rect, bool bHeader )
{
	bool		bFontSetting = m_pPrintSetting->BandFont(bHeader).lfFaceName[0] != L'\0';
	const int	nWorkLen = 1024;
	wchar_t		szWork[1024 + 1];
	int			nLen;

	if (bFontSetting) {
		// フォント指定有り
		HFONT	hFontForce = nullptr;
		HFONT	hFontOld = nullptr;

		// フォント作成
		LOGFONT	lf = m_pPrintSetting->BandFont(bHeader);
		lf.lfHeight = -m_pPrintSetting->BandPointSize(bHeader) * 254 / 720;	// フォントのサイズ計算(pt->1/10mm)
		hFontForce = ::CreateFontIndirect( &lf );

		// フォント設定
		hFontOld = (HFONT)::SelectObject( hdc, hFontForce );

		// TextMetricの取得
		TEXTMETRIC	tm;
		::GetTextMetrics( hdc, &tm );

		// Y座標基準
		int		nY = bHeader ? rect.top : rect.bottom + tm.tmHeight;

		// 左寄せ
		CSakuraEnvironment::ExpandParameter(
			m_pPrintSetting->Forms(bHeader)[POS_LEFT],
			szWork, nWorkLen);
		Tab2Space( szWork );
		::ExtTextOut(
			hdc,
			rect.left,
			nY,
			0,
			nullptr,
			PSZ_ARGS(szWork),
			nullptr
		);

		// 中央寄せ
		CSakuraEnvironment::ExpandParameter(
			m_pPrintSetting->Forms(bHeader)[POS_CENTER],
			szWork, nWorkLen);
		Tab2Space( szWork );
		SIZE	Size;
		nLen = (int)wcslen(szWork);
		::GetTextExtentPoint32W( hdc, szWork, nLen, &Size);		//テキスト幅
		::ExtTextOut(
			hdc,
			( rect.right + rect.left - Size.cx) / 2,
			nY,
			0,
			nullptr,
			szWork,
			nLen,
			nullptr
		);

		// 右寄せ
		CSakuraEnvironment::ExpandParameter(
			m_pPrintSetting->Forms(bHeader)[POS_RIGHT],
			szWork, nWorkLen);
		Tab2Space( szWork );
		nLen = (int)wcslen(szWork);
		::GetTextExtentPoint32W( hdc, szWork, nLen, &Size);		//テキスト幅
		::ExtTextOut(
			hdc,
			rect.right - Size.cx,
			nY,
			0,
			nullptr,
			szWork,
			nLen,
			nullptr
		);
		// フォントの戻し
		::SelectObject( hdc, hFontOld );
		::DeleteObject( hFontForce );
	}
	else {
		int		nTextWidth;

		// 文字間隔
		int nDx = m_pPrintSetting->FontWidth();
		int spaceing = 0;

		// Y座標基準
		int nY = bHeader ? rect.top : rect.bottom + m_pPrintSetting->FontHeight();

		// 左寄せ
		CSakuraEnvironment::ExpandParameter(
			m_pPrintSetting->Forms(bHeader)[POS_LEFT],
			szWork, nWorkLen);
		nLen = (int)wcslen( szWork );
		Print_DrawLine(
			hdc,
			CMyPoint(
				rect.left,
				nY
			),
			szWork,
			nLen,
			0,
			nLen,
			CLayoutInt(0)
		);

		// 中央寄せ
		CSakuraEnvironment::ExpandParameter(
			m_pPrintSetting->Forms(bHeader)[POS_CENTER],
			szWork, nWorkLen);
		nLen = (int)wcslen( szWork );
		std::vector<int> vDxArray;
		nTextWidth = CTextMetrics::CalcTextWidth2(szWork, nLen, nDx, spaceing, vDxArray); //テキスト幅
		Print_DrawLine(
			hdc,
			CMyPoint(
				( rect.right + rect.left - nTextWidth) / 2,
				nY
			),
			szWork,
			nLen,
			0,
			nLen,
			CLayoutInt(0)
		);

		// 右寄せ
		CSakuraEnvironment::ExpandParameter(
			m_pPrintSetting->Forms(bHeader)[POS_RIGHT],
			szWork, nWorkLen);
		nLen = (int)wcslen( szWork );
		nTextWidth = CTextMetrics::CalcTextWidth2(szWork, nLen, nDx, spaceing, vDxArray); //テキスト幅
		Print_DrawLine(
			hdc,
			CMyPoint(
				rect.right - nTextWidth,
				nY
			),
			szWork,
			nLen,
			0,
			nLen,
			CLayoutInt(0)
		);
	}
}

/* 印刷/印刷プレビュー ページテキストの色分け処理
	最初のページ用
	@date 2013.05.19 Moca 新規追加 
*/
CColorStrategy* CPrintPreview::DrawPageTextFirst(int nPageNum)
{
	// ページトップの色指定を取得
	CColorStrategy*	pStrategy = nullptr;
	if (m_pPrintSetting->UseColor()) {
		m_pool = CColorStrategyPool::getInstance();
		m_pool->SetCurrentView(&(m_pParentWnd->GetActiveView()));

		const CLayoutInt	nPageTopLineNum = CLayoutInt( (nPageNum * m_pPrintSetting->Columns()) * m_bPreview_EnableLines );
		const CLayout*		pcPageTopLayout = m_pLayoutMgr_Print->SearchLineByLayoutY( nPageTopLineNum );

		if (pcPageTopLayout != nullptr) {
			const CLogicInt		nPageTopOff = pcPageTopLayout->GetLogicOffset();

			// ページトップの物理行の先頭を検索
			while (pcPageTopLayout->GetLogicOffset()) {
				pcPageTopLayout = pcPageTopLayout->GetPrevLayout();
			}

			// 論理行先頭のCColorStrategy取得
			pStrategy = m_pool->GetStrategyByColor( pcPageTopLayout->GetColorTypePrev() );
			m_pool->NotifyOnStartScanLogic();
			if (pStrategy) {
				pStrategy->InitStrategyStatus();
				pStrategy->SetStrategyColorInfo(pcPageTopLayout->GetColorInfo());
			}
			if (nPageTopOff) {
				CStringRef	csr = pcPageTopLayout->GetDocLineRef()->GetStringRefWithEOL();
				CLogicInt	iLogic;
				for ( iLogic = 0; iLogic < nPageTopOff; ++iLogic) {
					bool bChange;
					pStrategy = GetColorStrategy( csr, iLogic, pStrategy, bChange );
				}
			}
		}
	}
	return pStrategy;
}

/* 印刷/印刷プレビュー ページテキストの描画
	DrawPageTextでは、行番号を（半角フォントで）印刷。
	本文はPrint_DrawLineにお任せ
	@date 2006.08.14 Moca 共通式のくくりだしと、コードの整理 
	@date 2013.05.19 Moca 色分け処理のpStrategyをページをまたいで利用する
*/
CColorStrategy* CPrintPreview::DrawPageText(
	HDC				hdc,
	int				nOffX,
	int				nOffY,
	int				nPageNum,
	const CDlgCancel*	pCDlgCancel,
	CColorStrategy* pStrategyStart
)
{
	int				nDirectY = -1;

	const int		nLineHeight = m_pPrintSetting->FontHeight() + ( m_pPrintSetting->FontHeight() * m_pPrintSetting->LineSpacing() / 100 );
	// 段と段の間隔の幅
	const int		nDanWidth = (Int)m_bPreview_EnableColumns * m_pPrintSetting->FontWidth() + m_pPrintSetting->ColumnGap();
	// 行番号の幅
	const int		nLineNumWidth = m_nPreview_LineNumberColumns * m_pPrintSetting->FontWidth();

	/* 半角フォントの情報を取得＆半角フォントに設定 */

	// ページトップの色指定を取得
	CColorStrategy*	pStrategy = pStrategyStart;

	int				nDan;	//	段数カウンタ
	int				i;		//	行数カウンタ
	for( nDan = 0; nDan < m_pPrintSetting->Columns(); ++nDan ){
		// 本文1桁目の左隅の座標(行番号がある場合はこの座標より左側)
		const int nBasePosX = nOffX + nDanWidth * nDan + nLineNumWidth * (nDan + 1);
		
		const int charWidth = m_pPrintSetting->FontWidth();
		for( i = 0; i < m_bPreview_EnableLines; ++i ){
			if( nullptr != pCDlgCancel ){
				/* 処理中のユーザー操作を可能にする */
				if( !::BlockingHook( pCDlgCancel->GetHwnd() ) ){
					return nullptr;
				}
			}

			/*	現在描画しようとしている行の物理行数（折り返しごとにカウントした行数）
				関係するものは、
				「ページ数（nPageNum）」
				「段数（m_pPrintSetting->Columns()）」
				「段数が1のときに、1ページあたりに何行入るか（m_bPreview_EnableLines）」
			*/
			const CLayoutInt nLineNum = CLayoutInt( (nPageNum * m_pPrintSetting->Columns() + nDan) * m_bPreview_EnableLines + i );
			const CLayout*	pcLayout = m_pLayoutMgr_Print->SearchLineByLayoutY( nLineNum );
			if( nullptr == pcLayout ){
				break;
			}
			/* 行番号を表示するか */
			if( m_pPrintSetting->ShowLineNumbers() ){
				wchar_t		szLineNum[64];	//	行番号を入れる。
				/* 行番号の表示 false=折り返し単位／true=改行単位 */
				if( m_pParentWnd->GetDocument()->m_cDocType.GetDocumentAttribute().Layout().UsesLogicalLineNumbers() ){
					/* 論理行番号表示モード */
					if( 0 != pcLayout->GetLogicOffset() ){ //折り返しレイアウト行
						wcscpy( szLineNum, L" " );
					}else{
						_itow( pcLayout->GetLogicLineNo() + 1, szLineNum, 10 );	/* 対応する論理行番号 */
					}
				}
				else{
					/* 物理行(レイアウト行)番号表示モード */
					_itow( (Int)nLineNum + 1, szLineNum, 10 );
				}

				/* 行番号区切り  0=なし 1=縦線 2=任意 */
				if( 2 == m_pParentWnd->GetDocument()->m_cDocType.GetDocumentAttribute().Layout().LineSeparatorStyle() ){
					wchar_t szLineTerm[2];
					szLineTerm[0] = m_pParentWnd->GetDocument()->m_cDocType.GetDocumentAttribute().Layout().LineSeparator();	/* 行番号区切り文字 */
					szLineTerm[1] = L'\0';
					wcscat( szLineNum, szLineTerm );
				}
				else{
					wcscat( szLineNum, L" " );
				}

				//文字列長
				const auto nLineCols = int(wcslen(szLineNum));

				//文字間隔配列を生成
				std::vector<int> vDxArray;
				int spacing = 0;
				const int* pDxArray = CTextMetrics::GenerateDxArray(&vDxArray, szLineNum, nLineCols, m_pPrintSetting->FontWidth(), spacing);

				::ExtTextOut(
					hdc,
					nBasePosX - nLineCols * charWidth,
					nDirectY * ( nOffY + nLineHeight * i + ( m_pPrintSetting->FontHeight() - m_nAscentHan ) ),
					0,
					nullptr,
					szLineNum,
					nLineCols,
					pDxArray
				);
			}

			const int nLineLen = pcLayout->GetLengthWithoutEOL();
			if( 0 == nLineLen ){
				continue;
			}

			// 物理行頭の色指定を取得
			if (m_pPrintSetting->UseColor()
				&& !(nDan == 0 && i == 0)
				&& pcLayout->GetLogicOffset() == 0) {
				pStrategy = m_pool->GetStrategyByColor(pcLayout->GetColorTypePrev());
				m_pool->NotifyOnStartScanLogic();
				if (pStrategy) {
					pStrategy->InitStrategyStatus();
					pStrategy->SetStrategyColorInfo(pcLayout->GetColorInfo());
				}
			}
			// 印刷／プレビュー 行描画
			pStrategy = Print_DrawLine(
				hdc,
				CMyPoint(
					nBasePosX,
					nDirectY * ( nOffY + nLineHeight * i )
				),
				pcLayout->GetDocLineRef()->GetPtr(),	// pcLayout->GetPtr(),
				(Int)pcLayout->GetDocLineRef()->GetLengthWithEOL(),
				(Int)pcLayout->GetLogicOffset(),
				nLineLen,
				pcLayout->GetIndent(), // 2006.05.16 Add Moca. レイアウトインデント分ずらす。
				m_pPrintSetting->UseColor() ? pcLayout : nullptr,
				pStrategy
			);
		}

		// 2006.08.14 Moca 行番号が縦線の場合は1度に引く
		if( m_pPrintSetting->ShowLineNumbers() &&
				1 == m_pParentWnd->GetDocument()->m_cDocType.GetDocumentAttribute().Layout().LineSeparatorStyle() ){
			// 縦線は本文と行番号の隙間1桁の中心に作画する(画面作画では、右詰め)
			::MoveToEx( hdc,
				nBasePosX - (m_pPrintSetting->FontWidth() / 2 ),
				nDirectY * nOffY,
				nullptr );
			::LineTo( hdc,
				nBasePosX - (m_pPrintSetting->FontWidth() / 2 ),
				nDirectY * ( nOffY + nLineHeight * i )
			);
		}
	}
	return pStrategy;
}

/* 印刷プレビュー スクロールバー初期化 */
void CPrintPreview::InitPreviewScrollBar( void )
{
	SCROLLINFO	si;
	RECT		rc;
	int			cx, cy;
	int			nToolBarHeight = 0;
	if( nullptr != m_hwndPrintPreviewBar ){
		::GetWindowRect( m_hwndPrintPreviewBar, &rc );
		nToolBarHeight = rc.bottom - rc.top;
	}
	::GetClientRect( m_pParentWnd->GetHwnd(), &rc );
	cx = rc.right - rc.left;
	cy = rc.bottom - rc.top - nToolBarHeight;

	if( nullptr != m_hwndVScrollBar ){
		/* 垂直スクロールバー */
		si.cbSize = sizeof( si );
		si.fMask = SIF_ALL | SIF_DISABLENOSCROLL;
		si.nMin  = 0;
		if( m_nPreview_ViewHeight <= cy - nToolBarHeight ){
			si.nMax  = cy - nToolBarHeight;			/* 全幅 */
			si.nPage = cy - nToolBarHeight;			/* 表示域の桁数 */
			si.nPos  = -1 * m_nPreviewVScrollPos;	/* 表示域の一番左の位置 */
			si.nTrackPos = 0;
			m_SCROLLBAR_VERT = FALSE;
		}else{
			si.nMax  = m_nPreview_ViewHeight;		/* 全幅 */
			si.nPage = cy - nToolBarHeight;			/* 表示域の桁数 */
			si.nPos  = -1 * m_nPreviewVScrollPos;	/* 表示域の一番左の位置 */
			si.nTrackPos = 100;
			m_SCROLLBAR_VERT = TRUE;
		}
		::SetScrollInfo( m_hwndVScrollBar, SB_CTL, &si, TRUE );
	}
	/* 印刷プレビュー 水平スクロールバーウィンドウハンドル */
	if( nullptr != m_hwndHScrollBar ){
		si.cbSize = sizeof( si );
		si.fMask = SIF_ALL | SIF_DISABLENOSCROLL;
		/* 水平スクロールバー */
//		si.cbSize = sizeof( si );
//		si.fMask = SIF_ALL;
		si.nMin  = 0;
		if( m_nPreview_ViewWidth <= cx ){
			si.nMax  = cx;							/* 全幅 */
			si.nPage = cx;							/* 表示域の桁数 */
			si.nPos  = m_nPreviewHScrollPos;		/* 表示域の一番左の位置 */
			si.nTrackPos = 0;
			m_SCROLLBAR_HORZ = FALSE;
		}else{
			si.nMax  = m_nPreview_ViewWidth;		/* 全幅 */
			si.nPage = cx;							/* 表示域の桁数 */
			si.nPos  = m_nPreviewHScrollPos;		/* 表示域の一番左の位置 */
			si.nTrackPos = 100;
			m_SCROLLBAR_HORZ = TRUE;
		}
		::SetScrollInfo( m_hwndHScrollBar, SB_CTL, &si, TRUE );
	}
	return;
}

/*! 印刷／プレビュー 行描画
	@param[in] nIndent 行頭折り返しインデント桁数

	@date 2006.08.14 Moca   折り返しインデントが印刷時に反映されるように
	@date 2007.08    kobake 機械的にUNICODE化
	@date 2007.12.12 kobake 全角フォントが反映されていない問題を修正
*/
CColorStrategy* CPrintPreview::Print_DrawLine(
	HDC				hdc,
	POINT			ptDraw, //!< 描画座標。HDC内部単位。
	const wchar_t*	pLine,
	int				nDocLineLen,
	int				nLineStart,
	int				nLineLen,
	CLayoutInt		nIndent,  // 2006.08.14 Moca 追加
	const CLayout*	pcLayout,	//!< 色付用Layout
	CColorStrategy*	pStrategyStart
)
{
	if (nLineLen == 0) {
		return pStrategyStart;
	}

	/*	pLineをスキャンして、半角文字は半角文字でまとめて、全角文字は全角文字でまとめて描画する。
	*/

	//文字間隔
	int nDx = m_pPrintSetting->FontWidth();
	int space = m_pLayoutMgr_Print->GetCharSpacing(); // 0

	//タブ幅取得
//	CLayoutInt nTabSpace = m_pParentWnd->GetDocument()->m_cLayoutMgr.GetTabSpace(); //	Sep. 23, 2002 genta LayoutMgrの値を使う
	CLayoutXInt nTabSpace = m_pLayoutMgr_Print->GetTabSpace();	// docから自分のLayoutMgrに変更

	CLayoutInt tabPadding = CLayoutInt(m_pLayoutMgr_Print->GetWidthPerKeta() - 1); //LayoutInt == 1描画単位

	//文字間隔配列を生成
	std::vector<int> vDxArray;
	const int* pDxArray = CTextMetrics::GenerateDxArray(
		&vDxArray,
		pLine + nLineStart,
		nLineLen,
		nDx,
		(Int)nTabSpace,
		(Int)nIndent,
		space
	);

	int nBgnLogic = nLineStart;	// TABを展開する前のバイト数で、pLineの何バイト目まで描画したか？
	int iLogic;					// pLineの何文字目をスキャン？
	CLayoutInt nLayoutX = nIndent;	// TABを展開した後のバイト数で、テキストの何バイト目まで描画したか？

	//文字種判定フラグ
	int nKind     = 0; //0:半角 1:全角 2:タブ
	int nKindLast = 2; //直前のnKind状態

	// 色設定	2012-03-07 ossan
	CStringRef cStringLine( pLine, nDocLineLen );
	CColorStrategy* pStrategy = pStrategyStart;
	// 2014.12.30 色はGetColorStrategyで次の色になる前に取得する必要がある
	int nColorIdx = ToColorInfoArrIndex( pStrategy ? pStrategy->GetStrategyColor() : COLORIDX_TEXT );

	for( iLogic = nLineStart; iLogic < nLineStart + nLineLen; 
			++iLogic, nKindLast = nKind ){
		//文字の種類
		if(pLine[iLogic]==WCODE::TAB){
			nKind = 2;
		}
		else if(0 == WCODE::GetFontNo(pLine[iLogic])){
			nKind = 0;
		}
		else{
			nKind = 1;
		}

		bool bChange = false;
		pStrategy = pcLayout ? GetColorStrategy(cStringLine, iLogic, pStrategy, bChange) : nullptr;

		// タブ文字出現 or 文字種(全角／半角)の境界 or 色指定の境界
		if (nKind != nKindLast || bChange) {
			//iLogicの直前までを描画
			if ( 0 < iLogic - nBgnLogic ) {
				Print_DrawBlock(
					hdc,
					ptDraw,		//!< 描画座標。HDC内部単位。
					pLine + nLineStart,
					iLogic - nBgnLogic,
					nKindLast,
					pcLayout,	//!< 色設定用Layout
					nColorIdx,
					nBgnLogic - nLineStart,
					nLayoutX,
					nDx,
					pDxArray
				);

				//桁進め
				if (nKindLast == 2) {
					nLayoutX += ( nTabSpace + tabPadding - (nLayoutX + tabPadding) % nTabSpace )
						+ nTabSpace * (iLogic - nBgnLogic - 1);
					}
				else{
					int		nIncrement = 0;
					for (int i = nBgnLogic - nLineStart; i < iLogic - nLineStart; i++) {
						nIncrement += pDxArray[i];
					}
					nLayoutX += nIncrement;
				}
				//ロジック進め
				nBgnLogic = iLogic;
			}
			if( bChange ){
				// 次のブロックの色
				nColorIdx = ToColorInfoArrIndex( pStrategy ? pStrategy->GetStrategyColor() : COLORIDX_TEXT );
			}
		}
	}

	//残りを描画
	if (0 < nLineStart + nLineLen - nBgnLogic) {
		Print_DrawBlock(
			hdc,
			ptDraw,		//!< 描画座標。HDC内部単位。
			pLine + nLineStart,
			nLineStart + nLineLen - nBgnLogic,
			nKindLast,
			pcLayout,	//!< 色設定用Layout
			nColorIdx,
			nBgnLogic - nLineStart,
			nLayoutX,
			nDx,
			pDxArray
		);
	}

	//フォントを元 (半角) に戻す
	::SelectObject( hdc, m_hFontHan );

	//色を元に戻す	2012-03-07 ossan
	if (pcLayout) {
		static_assert(static_cast<unsigned>(COLORIDX_TEXT) < COLORIDX_LAST);
		const ColorInfo& info = m_pParentWnd->GetDocument()->m_cDocType.GetDocumentAttribute().Syntax().Colors()[COLORIDX_TEXT];
		::SetTextColor(hdc, info.Colors().Text());
//		::SetBkColor(hdc, info.m_colBACK);
	}

	return pStrategy;
}

/*! 印刷／プレビュー ブロック描画
	@param[in] 

	@date 2013.05.01 Uchi Print_DrawLineから切り出し
*/
void CPrintPreview::Print_DrawBlock(
	HDC				hdc,
	POINT			ptDraw,		//!< 描画座標。HDC内部単位。
	const wchar_t*	pPhysicalLine,
	int				nBlockLen,	// iLogic - nBgnLogic
	int				nKind,
	const CLayout*	pcLayout,	//!< 色設定用Layout
	int				nColorIdx,
	int				nBgnPhysical,	// nBgnLogic - nLineStart
	CLayoutInt		nLayoutX,
	[[maybe_unused]] int				nDx,
	const int*		pDxArray
)
{
	if (nKind == 2 && pcLayout == nullptr) {
		// TABはカラーで無ければ印字不要
		return;
	}
	HFONT	hFont = (nKind == 1 ? m_hFontZen : m_hFontHan);
	// 色設定
	if (pcLayout) {
		if (-1 != nColorIdx) {
			const ColorInfo& info = m_pParentWnd->GetDocument()->m_cDocType.GetDocumentAttribute().Syntax().Colors()[nColorIdx];
			if (nKind == 2 && !info.Font().Underline()) {
				// TABは下線が無ければ印字不要
				return;
			}
			if (info.Font().Bold())
				if (info.Font().Underline())	hFont = (nKind == 1 ? m_hFontZen_bu: m_hFontHan_bu);	// 太字、下線
				else					hFont = (nKind == 1 ? m_hFontZen_b : m_hFontHan_b);		// 太字
			else
				if (info.Font().Underline())	hFont = (nKind == 1 ? m_hFontZen_u : m_hFontHan_u);		// 下線
			//	else					hFont = (nKind == 1 ? m_hFontZen   : m_hFontHan);		// 標準
			::SetTextColor( hdc, info.Colors().Text());
//			::SetBkColor( hdc, info.m_colBACK);
		}
	}
	const int charWidth = 1;
	::SelectObject( hdc, hFont );
	::ExtTextOut(
		hdc,
		ptDraw.x + (Int)nLayoutX * charWidth,
		ptDraw.y - ( m_pPrintSetting->FontHeight() - (nKind == 1 ? m_nAscentZen : m_nAscentHan) ),
		0,
		nullptr,
		&pPhysicalLine[nBgnPhysical],
		nBlockLen,
		&pDxArray[nBgnPhysical]
	);
}

/*! 指定ロジック位置のCColorStrategyを取得
	@param[in] 

	@date 2013.05.01 Uchi 新規作成
	@date 2014.12.30 Moca 正規表現の違う色が並んでいた場合に色替えできてなかったバグを修正
*/
CColorStrategy* CPrintPreview::GetColorStrategy(
	const CStringRef&	cStringLine,
	int					iLogic,
	CColorStrategy*		pStrategy,
	bool&				bChange
)
{
	if (pStrategy) {
		if (pStrategy->EndColor(cStringLine, iLogic)) {
			pStrategy = nullptr;
			bChange = true;
		}
	}
	if (!pStrategy) {
		for (int i=0; i < m_pool->GetStrategyCount(); i++) {
			if (m_pool->GetStrategy(i)->BeginColor(cStringLine, iLogic)) {
				pStrategy = m_pool->GetStrategy(i);
				bChange = true;
				break;
			}
		}
	}

	return pStrategy;
}

/*	印刷プレビューフォント（半角）を設定する
	typedef struct tagLOGFONT {
	   LONG lfHeight; 
	   LONG lfWidth; 
	   LONG lfEscapement; 
	   LONG lfOrientation; 
	   LONG lfWeight; 
	   BYTE lfItalic; 
	   BYTE lfUnderline; 
	   BYTE lfStrikeOut; 
	   BYTE lfCharSet; 
	   BYTE lfOutPrecision; 
	   BYTE lfClipPrecision; 
	   BYTE lfQuality; 
	   BYTE lfPitchAndFamily; 
	   WCHAR lfFaceName[LF_FACESIZE]; 
	} LOGFONT;
*/
void CPrintPreview::SetPreviewFontHan( const LOGFONT* lf )
{
	m_lfPreviewHan = *lf;

	//	PrintSettingからコピー
	m_lfPreviewHan.lfHeight			= m_pPrintSetting->FontHeight();
	m_lfPreviewHan.lfWidth	= 0;
	wcscpy(m_lfPreviewHan.lfFaceName, m_pPrintSetting->HalfWidthFont());
}

void CPrintPreview::SetPreviewFontZen( const LOGFONT* lf )
{
	m_lfPreviewZen = *lf;
	//	PrintSettingからコピー
	m_lfPreviewZen.lfHeight	= m_pPrintSetting->FontHeight();
	m_lfPreviewZen.lfWidth	= 0;
	wcscpy(m_lfPreviewZen.lfFaceName, m_pPrintSetting->FullWidthFont() );
}

int CALLBACK CPrintPreview::MyEnumFontFamProc(
	ENUMLOGFONT*	pelf,		// pointer to logical-font data
	[[maybe_unused]] NEWTEXTMETRIC*	pntm,		// pointer to physical-font data
	[[maybe_unused]] int				nFontType,	// type of font
	cxx::WindowMessage::Long			lParam 		// address of application-defined data
)
{
	CPrintPreview* pCPrintPreview = reinterpret_cast<CPrintPreview*>(lParam);
	if( 0 == wcscmp( pelf->elfLogFont.lfFaceName, pCPrintPreview->m_pPrintSetting->HalfWidthFont() ) ){
		pCPrintPreview->SetPreviewFontHan(&pelf->elfLogFont);
	}
	if( 0 == wcscmp( pelf->elfLogFont.lfFaceName, pCPrintPreview->m_pPrintSetting->FullWidthFont() ) ){
		pCPrintPreview->SetPreviewFontZen(&pelf->elfLogFont);
	}

	return 1;
}

/*!
	印刷プレビューに必要なコントロールを作成する
*/
void CPrintPreview::CreatePrintPreviewControls( void )
{
	/* 印刷プレビュー 操作バー */
	m_hwndPrintPreviewBar = ::CreateDialogParam(
		CSelectLang::getLangRsrcInstance(),					// handle to application instance
		MAKEINTRESOURCE( IDD_PRINTPREVIEWBAR ),				// identifies dialog box template name
		m_pParentWnd->GetHwnd(),							// handle to owner window
		CPrintPreview::PrintPreviewBar_DlgProc,	// pointer to dialog box procedure
		cxx::WindowMessage::ToLong(this)
	);

	/* 縦スクロールバーの作成 */
	m_hwndVScrollBar = ::CreateWindowEx(
		0L,									/* no extended styles			*/
		WC_SCROLLBAR,						/* scroll bar control class		*/
		nullptr,								/* text for window title bar	*/
		WS_VISIBLE | WS_CHILD | SBS_VERT,	/* scroll bar styles			*/
		0,									/* horizontal position			*/
		0,									/* vertical position			*/
		200,								/* width of the scroll bar		*/
		CW_USEDEFAULT,						/* default height				*/
		m_pParentWnd->GetHwnd(),								/* handle of main window		*/
		(HMENU) nullptr,						/* no menu for a scroll bar		*/
		CEditApp::getInstance()->GetAppInstance(),						/* instance owning this window	*/
		(LPVOID) nullptr						/* pointer not needed			*/
	);
	SCROLLINFO	si;
	si.cbSize = sizeof( si );
	si.fMask = SIF_ALL | SIF_DISABLENOSCROLL;
	si.nMin	 = 0;
	si.nMax	 = 29;
	si.nPage = 10;
	si.nPos	 = 0;
	si.nTrackPos = 1;
	::SetScrollInfo( m_hwndVScrollBar, SB_CTL, &si, TRUE );

	/* 横スクロールバーの作成 */
	m_hwndHScrollBar = ::CreateWindowEx(
		0L,									/* no extended styles			*/
		WC_SCROLLBAR,						/* scroll bar control class		*/
		nullptr,								/* text for window title bar	*/
		WS_VISIBLE | WS_CHILD | SBS_HORZ,	/* scroll bar styles			*/
		0,									/* horizontal position			*/
		0,									/* vertical position			*/
		200,								/* width of the scroll bar		*/
		CW_USEDEFAULT,						/* default height				*/
		m_pParentWnd->GetHwnd(),								/* handle of main window		*/
		(HMENU) nullptr,						/* no menu for a scroll bar		*/
		CEditApp::getInstance()->GetAppInstance(),						/* instance owning this window	*/
		(LPVOID) nullptr						/* pointer not needed			*/
	);
	si.cbSize = sizeof( si );
	si.fMask = SIF_ALL | SIF_DISABLENOSCROLL;
	si.nMin	 = 0;
	si.nMax	 = 29;
	si.nPage = 10;
	si.nPos	 = 0;
	si.nTrackPos = 1;
	::SetScrollInfo( m_hwndHScrollBar, SB_CTL, &si, TRUE );

	/* サイズボックスの作成 */
	m_hwndSizeBox = ::CreateWindowEx(
		WS_EX_CONTROLPARENT/*0L*/, 							/* no extended styles			*/
		WC_SCROLLBAR,										/* scroll bar control class		*/
		nullptr,												/* text for window title bar	*/
		WS_VISIBLE | WS_CHILD | SBS_SIZEBOX | SBS_SIZEGRIP, /* scroll bar styles			*/
		0,													/* horizontal position			*/
		0,													/* vertical position			*/
		200,												/* width of the scroll bar		*/
		CW_USEDEFAULT,										/* default height				*/
		m_pParentWnd->GetHwnd(), 											/* handle of main window		*/
		(HMENU) nullptr,										/* no menu for a scroll bar 	*/
		CEditApp::getInstance()->GetAppInstance(),										/* instance owning this window	*/
		(LPVOID) nullptr										/* pointer not needed			*/
	);

	DarkMode::setDarkWndSafe(m_hwndPrintPreviewBar);
	DarkMode::setChildCtrlsTheme(m_pParentWnd->GetHwnd());
	::ShowScrollBar(m_hwndVScrollBar, SB_CTL, TRUE);
	::ShowScrollBar(m_hwndHScrollBar, SB_CTL, TRUE);
	::ShowWindow(m_hwndPrintPreviewBar, SW_SHOW);

	/* WM_SIZE 処理 */
	RECT		rc1;
	::GetClientRect( m_pParentWnd->GetHwnd(), &rc1 );
	OnSize(SIZE_RESTORED, rc1.right - rc1.left, rc1.bottom - rc1.top);
	return;
}

/*!
	印刷プレビューに必要だったコントロールを破棄する
*/
void CPrintPreview::DestroyPrintPreviewControls( void )
{
	/* 印刷プレビュー 操作バー 削除 */
	if ( m_hwndPrintPreviewBar ){
		::DestroyWindow( m_hwndPrintPreviewBar );
		m_hwndPrintPreviewBar = nullptr;
	}

	/* 印刷プレビュー 垂直スクロールバーウィンドウ 削除 */
	if( m_hwndVScrollBar ){
		::DestroyWindow( m_hwndVScrollBar );
		m_hwndVScrollBar = nullptr;
	}
	/* 印刷プレビュー 水平スクロールバーウィンドウ 削除 */
	if( m_hwndHScrollBar ){
		::DestroyWindow( m_hwndHScrollBar );
		m_hwndHScrollBar = nullptr;
	}
	/* 印刷プレビュー サイズボックスウィンドウ 削除 */
	if ( m_hwndSizeBox ){
		::DestroyWindow( m_hwndSizeBox );
		m_hwndSizeBox = nullptr;
	}
}

/* ダイアログプロシージャ */
INT_PTR CALLBACK CPrintPreview::PrintPreviewBar_DlgProc(
	cxx::WindowMessage::Handle hwndDlg,	// handle to dialog box
	UINT uMsg,		// message
	cxx::WindowMessage::Word wParam,	// first message parameter
	cxx::WindowMessage::Long lParam 	// second message parameter
)
{
	CPrintPreview* pCPrintPreview;
	switch( uMsg ){
	case WM_INITDIALOG:
		UpdateDialogFont( hwndDlg );

		// Modified by KEITA for WIN64 2003.9.6
		::SetWindowLongPtr( hwndDlg, DWLP_USER, lParam );
		// 2007.02.11 Moca WM_INITもDispatchEvent_PPBを呼ぶように
		pCPrintPreview = reinterpret_cast<CPrintPreview*>(lParam);
		if( nullptr != pCPrintPreview ){
			return pCPrintPreview->DispatchEvent_PPB(hwndDlg, uMsg, wParam);
		}
		return TRUE;
	default:
		// Modified by KEITA for WIN64 2003.9.6
		pCPrintPreview = ( CPrintPreview* )::GetWindowLongPtr( hwndDlg, DWLP_USER );
		if( nullptr != pCPrintPreview ){
			return pCPrintPreview->DispatchEvent_PPB(hwndDlg, uMsg, wParam);
		}else{
			return FALSE;
		}
	}
}

/* 印刷プレビュー 操作バーにフォーカスを当てる */
void CPrintPreview::SetFocusToPrintPreviewBar( void )
{
	if( nullptr != m_hwndPrintPreviewBar ){
		::SetFocus( m_hwndPrintPreviewBar );
	}
}

/* 印刷プレビュー 操作バー ダイアログのメッセージ処理 */
// IDD_PRINTPREVIEWBAR
INT_PTR CPrintPreview::DispatchEvent_PPB(cxx::WindowMessage::Handle hwndDlg, UINT uMsg, cxx::WindowMessage::Word wParam)
{
	WORD				wNotifyCode;
	WORD				wID;

	switch( uMsg ){

	case WM_INITDIALOG:
		::EnableWindow( ::GetDlgItem(hwndDlg, IDC_CHECK_ANTIALIAS), TRUE );
		return TRUE;
	case WM_COMMAND:
		wNotifyCode = HIWORD(wParam);	/* 通知コード */
		wID			= LOWORD(wParam);	/* 項目ID、コントロールID またはアクセラレータID */
		switch( wNotifyCode ){
		/* ボタン／チェックボックスがクリックされた */
		case BN_CLICKED:
			switch( wID ){
			case IDC_BUTTON_PRINTERSELECT:
				// From Here 2003.05.03 かろと
				// PRINTDLGを初期化
				PRINTDLG	pd;
				memset_raw( &pd, 0, sizeof(pd) );
				pd.Flags = PD_PRINTSETUP | PD_NONETWORKBUTTON;
				pd.hwndOwner = m_pParentWnd->GetHwnd();
				if (m_cPrint.PrintDlg( &pd, &m_pPrintSettingOrg->m_mdmDevMode )) {
					// 用紙サイズと用紙方向を反映させる 2003.05.03 かろと
					m_pPrintSettingOrg->AcceptDriverPaper();
					/* 印刷プレビュー スクロールバー初期化 */
					CAppNodeGroupHandle(0).SendMessageToAllEditors(
						MYWM_CHANGESETTING,
						0,
						PM_PRINTSETTING,
						CEditWnd::getInstance()->GetHwnd()
					);
					// OnChangePrintSetting();
					// ::InvalidateRect( m_pParentWnd->GetHwnd(), NULL, TRUE );
				}
				// To Here 2003.05.03 かろと
				break;
			case IDC_BUTTON_PRINTSETTING:
				m_pParentWnd->OnPrintPageSetting();
				break;
			case IDC_BUTTON_ZOOMUP:
				/* プレビュー拡大縮小 */
				OnPreviewZoom( TRUE );
				break;
			case IDC_BUTTON_ZOOMDOWN:
				/* プレビュー拡大縮小 */
				OnPreviewZoom( FALSE );
				break;
			case IDC_BUTTON_PREVPAGE:
				/* 前ページ */
				OnPreviewGoPreviousPage( );
				break;
			case IDC_BUTTON_NEXTPAGE:
				/* 次ページ */
				OnPreviewGoNextPage( );
				break;
			//From Here 2007.02.11 Moca ダイレクトジャンプおよびアンチエイリアス
			case IDC_BUTTON_DIRECTPAGE:
				OnPreviewGoDirectPage( );
				break;
			case IDC_CHECK_ANTIALIAS:
				OnCheckAntialias();
				break;
			//To Here 2007.02.11 Moca
			case IDC_BUTTON_HELP:
				/* 印刷プレビューのヘルプ */
				//Stonee, 2001/03/12 第四引数を、機能番号からヘルプトピック番号を調べるようにした
				MyWinHelp( hwndDlg, HELP_CONTEXT, ::FuncID_To_HelpContextID(F_PRINT_PREVIEW) );	// 2006.10.10 ryoji MyWinHelpに変更に変更
				break;
			case IDOK:
				/* 印刷実行 */
				OnPrint();
				return TRUE;
			case IDCANCEL:
				/* 印刷プレビューモードのオン/オフ */
				m_pParentWnd->PrintPreviewModeONOFF();
				return TRUE;
			default:
				break;
			}
			break;	/* BN_CLICKED */
		default:
			break;
		}
		break;	/* WM_COMMAND */
	default:
		break;
	}
	return FALSE;
}

// 印刷用フォントを作成する
void CPrintPreview::CreateFonts( HDC hdc )
{
	LOGFONT	lf;
	TEXTMETRIC	tm;

	// 印刷用半角フォントを作成 -> m_hFontHan
	m_lfPreviewHan.lfHeight	= m_pPrintSetting->FontHeight();
	m_lfPreviewHan.lfWidth = 0;
	wcscpy( m_lfPreviewHan.lfFaceName, m_pPrintSetting->HalfWidthFont() );
	m_hFontHan	= CreateFontIndirect( &m_lfPreviewHan );
	if (m_pPrintSetting->UseColor()) {
		lf = m_lfPreviewHan;	lf.lfWeight = FW_BOLD;
		m_hFontHan_b	= CreateFontIndirect( &lf );		// 太字
		lf = m_lfPreviewHan;							lf.lfUnderline = true;
		m_hFontHan_u	= CreateFontIndirect( &lf );		// 下線
		lf = m_lfPreviewHan;	lf.lfWeight = FW_BOLD;	lf.lfUnderline = true;
		m_hFontHan_bu	= CreateFontIndirect( &lf );		// 太字、下線
	}
#ifdef _DEEBUG
	else {
		m_hFontHan_b  = m_hFontHan_u  = m_hFontHan_bu = NULL;
	}
#endif
	// 半角文字のアセント（文字高）を取得
	::SelectObject( hdc, m_hFontHan );
	::GetTextMetrics( hdc, &tm );
	m_nAscentHan = tm.tmAscent;

	// 印刷用全角フォントを作成 -> m_hFontZen
	if (wcscmp(m_pPrintSetting->HalfWidthFont(), m_pPrintSetting->FullWidthFont())) {
		m_lfPreviewZen.lfHeight	= m_pPrintSetting->FontHeight();
		m_lfPreviewZen.lfWidth	= 0;
		wcscpy( m_lfPreviewZen.lfFaceName, m_pPrintSetting->FullWidthFont() );
		m_hFontZen	= CreateFontIndirect( &m_lfPreviewZen );
		if (m_pPrintSetting->UseColor()) {
			lf = m_lfPreviewZen;	lf.lfWeight = FW_BOLD;
			m_hFontZen_b	= CreateFontIndirect( &lf );		// 太字
			lf = m_lfPreviewZen;							lf.lfUnderline = true;
			m_hFontZen_u	= CreateFontIndirect( &lf );		// 下線
			lf = m_lfPreviewZen;	lf.lfWeight = FW_BOLD;	lf.lfUnderline = true;
			m_hFontZen_bu	= CreateFontIndirect( &lf );		// 太字、下線
		}
#ifdef _DEEBUG
		else {
			m_hFontHan_b  = m_hFontHan_u  = m_hFontHan_bu = NULL;
		}
#endif
		// 全角文字のアセント（文字高）を取得
		::SelectObject( hdc, m_hFontZen );
		::GetTextMetrics( hdc, &tm );
		m_nAscentZen = tm.tmAscent;
	}
	else {
		// 半角全角同じフォント
		m_hFontZen		= m_hFontHan;
		m_hFontZen_b	= m_hFontHan_b;		// 太字
		m_hFontZen_u	= m_hFontHan_u;		// 下線
		m_hFontZen_bu	= m_hFontHan_bu;	// 太字、下線
		m_nAscentZen	= m_nAscentHan;		// 全角文字のアセント
	}
}

// 印刷用フォントを破棄する
void CPrintPreview::DestroyFonts()
{
	if (m_hFontZen != m_hFontHan) {
		::DeleteObject( m_hFontZen );
		if (m_hFontZen_b) {
			::DeleteObject( m_hFontZen_b );
			::DeleteObject( m_hFontZen_u );
			::DeleteObject( m_hFontZen_bu );
		}
	}
	::DeleteObject( m_hFontHan );
	if (m_hFontHan_b) {
		::DeleteObject( m_hFontHan_b );
		::DeleteObject( m_hFontHan_u );
		::DeleteObject( m_hFontHan_bu );
	}
#ifdef _DEEBUG
	m_hFontHan = m_hFontHan_b = m_hFontHan_u = m_hFontHan_bu =
	m_hFontZen = m_hFontZen_b = m_hFontZen_u = m_hFontZen_bu = NULL;
#endif
}
