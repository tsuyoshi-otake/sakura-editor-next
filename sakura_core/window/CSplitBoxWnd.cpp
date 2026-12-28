/*!	@file
	@brief 分割ボックスウィンドウクラス

	@author Norio Nakatani

	@date 2002/2/3 aroka 未使用コード除去
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2002, aroka
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/
#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include "window/CSplitBoxWnd.h"
#include "view/CEditView.h"
#include "uiparts/CGraphics.h"
#include "apiwrap/StdApi.h"
#include "apiwrap/DarkMode.h"
#include "config/system_constants.h"
#include "theme/CThemeService.h"
#include "workbench/controls/COverlayScrollbar.h"

namespace {

//! エディターのスクロールバーと同じ太さを、親ウィンドウの DPI で求める (#447)。
int ScrollbarThicknessFor( cxx::WindowMessage::Handle hwnd ) noexcept
{
	return workbench::controls::OverlayScrollbarThickness( ::GetDpiForWindow( hwnd ) );
}

} // namespace

CSplitBoxWnd::CSplitBoxWnd(const CEditView& view, Orientation orientation)
	: CWnd(L"::CSplitBoxWnd")
	, m_view(view)
	, m_bVertical(orientation == Orientation::Vertical)
{
}

cxx::WindowMessage::Handle CSplitBoxWnd::Create(HINSTANCE hInstance)
{
	const auto hwndParent = m_view.GetHwnd();
	int			nCyHScroll;
	int			nCxVScroll;
	RECT		rc;
	HCURSOR		hCursor;
	LPCWSTR		pszClassName;

	/* ウィンドウクラス作成 */
	if( m_bVertical ){
		pszClassName = L"VSplitBoxWnd";
		hCursor = ::LoadCursor( nullptr, IDC_SIZENS );
	}
	else{
		pszClassName = L"HSplitBoxWnd";
		hCursor = ::LoadCursor( nullptr, IDC_SIZEWE );
	}
	RegisterWC(
		hInstance,
		nullptr,	// Handle to the class icon.
		nullptr,	// Handle to a small icon
		hCursor,// Handle to the class cursor.
		(HBRUSH)(COLOR_3DFACE + 1),// Handle to the class background brush.
		nullptr/*MAKEINTRESOURCE( MYDOCUMENT )*/,// Pointer to a null-terminated character string that specifies the resource name of the class menu, as the name appears in the resource file.
		pszClassName// Pointer to a null-terminated string or is an atom.
	);

	/* システムマトリックスの取得 */
	nCyHScroll = ScrollbarThicknessFor( hwndParent );	/* 水平スクロールバーの高さ */
	nCxVScroll = nCyHScroll;	/* 垂直スクロールバーの幅 */

	// CWnd has no parent handle until Create succeeds.
	if (!::GetClientRect(hwndParent, &rc)) return nullptr;

	/* 基底クラスメンバ呼び出し */
	return CWnd::Create(
		hwndParent,
		0, // extended window style
		pszClassName,	// Pointer to a null-terminated string or is an atom.
		pszClassName, // pointer to window name
		WS_CHILD | WS_VISIBLE, // window style
		m_bVertical ? ( rc.right - nCxVScroll ):( 0 ), // horizontal position of window
		m_bVertical ? ( 0 ):( rc.bottom - nCyHScroll ), // vertical position of window
		m_bVertical ? ( nCxVScroll ):( 7 ), // window width
		m_bVertical ? ( 7 ):( nCyHScroll ), // window height
		nullptr // handle to menu, or child-window identifier
	);
}

// WM_PAINT
/*!
	分割ボックスは VS Code に対応物が無い Sakura 固有のウィジェットなので、
	レガシーな 3D エッジではなくワークベンチのテーマ色で平坦に描き、
	中央にサッシと同じ 1px のグリップ線だけを置く。
*/
LRESULT CSplitBoxWnd::OnPaint( cxx::WindowMessage::Handle hwnd, [[maybe_unused]] UINT uMsg, [[maybe_unused]] cxx::WindowMessage::Word wParam, [[maybe_unused]] cxx::WindowMessage::Long lParam )
{
	PAINTSTRUCT	ps;
	const auto hdc = ::BeginPaint(hwnd, &ps);

	const auto mode = m_view.ViewSettings().m_sWindow.m_bDarkMode
		? theme::ThemeMode::Dark : theme::ThemeMode::Light;
	const auto palette = theme::CThemeService::EffectivePalette( mode );
	const COLORREF cBack = palette.Color(theme::ColorRole::Canvas).ToColorRef();
	const COLORREF cGrip = palette.Color(theme::ColorRole::Border).ToColorRef();

	RECT rcClient{};
	::GetClientRect(hwnd, &rcClient);
	::MyFillRect(hdc, rcClient, cBack);

	RECT rc{};
	if (m_bVertical) {
		const auto y = rcClient.top + (rcClient.bottom - rcClient.top) / 2;
		::SetRect(&rc, rcClient.left + 2, y, rcClient.right - 2, y + 1);
	}else{
		const auto x = rcClient.left + (rcClient.right - rcClient.left) / 2;
		::SetRect(&rc, x, rcClient.top + 2, x + 1, rcClient.bottom - 2);
	}
	::MyFillRect(hdc, rc, cGrip);

	::EndPaint(hwnd, &ps);
	return 0L;
}

//WM_LBUTTONDOWN
LRESULT CSplitBoxWnd::OnLButtonDown( cxx::WindowMessage::Handle hwnd, [[maybe_unused]] UINT uMsg, [[maybe_unused]] cxx::WindowMessage::Word wParam, [[maybe_unused]] cxx::WindowMessage::Long lParam )
{
	HDC			hdc;
	RECT		rc;
	RECT		rc2;
	HBRUSH		hBrush;
	HBRUSH		hBrushOld;
	::SetCapture( hwnd );
	if( m_bVertical ){
		m_nDragPosY = 1;

		hdc = ::GetDC( ::GetParent( GetParentHwnd() ) );
		::SetBkColor( hdc, RGB(0, 0, 0) );
		hBrush = ::CreateSolidBrush( RGB(255,255,255) );
		hBrushOld = (HBRUSH)::SelectObject( hdc, hBrush );

		::SetROP2( hdc, R2_XORPEN );
		::SetBkMode( hdc, TRANSPARENT );
		::GetClientRect( ::GetParent( GetParentHwnd() ), &rc );
		const int nCyHScroll = ScrollbarThicknessFor( GetParentHwnd() );	/* 水平スクロールバーの高さ */
		rc.bottom -= nCyHScroll;

		rc2.left = -1;
		rc2.top = m_nDragPosY;
		rc2.right = rc.right;
		rc2.bottom = rc2.top + 6;
		::Rectangle( hdc, rc2.left, rc2.top, rc2.right, rc2.bottom );

		::SelectObject( hdc, hBrushOld );
		::DeleteObject( hBrush );
		::ReleaseDC( ::GetParent( GetParentHwnd() ), hdc );
	}else{
		m_nDragPosX = 1;

		hdc = ::GetDC( ::GetParent( GetParentHwnd() ) );
		::SetBkColor( hdc, RGB(0, 0, 0) );
		hBrush = ::CreateSolidBrush( RGB(255,255,255) );
		hBrushOld = (HBRUSH)::SelectObject( hdc, hBrush );

		::SetROP2( hdc, R2_XORPEN );
		::SetBkMode( hdc, TRANSPARENT );
		::GetClientRect( ::GetParent( GetParentHwnd() ), &rc );

		rc2.left = m_nDragPosX;
		rc2.top = 0;
		rc2.right = rc2.left + 6;
		rc2.bottom = rc.bottom;
		::Rectangle( hdc, rc2.left, rc2.top, rc2.right, rc2.bottom );

		::SelectObject( hdc, hBrushOld );
		::DeleteObject( hBrush );
		::ReleaseDC( ::GetParent( GetParentHwnd() ), hdc );
	}
	return 0L;
}

//WM_MOUSEMOVE
LRESULT CSplitBoxWnd::OnMouseMove( cxx::WindowMessage::Handle hwnd, [[maybe_unused]] UINT uMsg, [[maybe_unused]] cxx::WindowMessage::Word wParam, [[maybe_unused]] cxx::WindowMessage::Long lParam )
{
	HDC			hdc;
	RECT		rc;
	RECT		rc2;
	POINT		po;
	POINT		po_top;
	HBRUSH		hBrush;
	HBRUSH		hBrushOld;
	if( hwnd != ::GetCapture() ){
		return 0L;
	}
	if( m_bVertical ){
		::GetClientRect( ::GetParent( GetParentHwnd() ), &rc );
		const int nCyHScroll = ScrollbarThicknessFor( GetParentHwnd() );	/* 水平スクロールバーの高さ */
		rc.bottom -= nCyHScroll;

		if (!::GetCursorPos(&po)) return 0L;

		po_top.x = 0;
		po_top.y = 0;
		::ClientToScreen( ::GetParent( GetParentHwnd() ), &po_top );
		if( po.y < po_top.y ){
			po.y = po_top.y;
		}

		po_top.x = 0;
		po_top.y = rc.bottom;
		::ClientToScreen( ::GetParent( GetParentHwnd() ), &po_top );
		if( po.y > po_top.y - 6 ){
			po.y = po_top.y - 6;
		}

		::ScreenToClient( ::GetParent( GetParentHwnd() ), &po );

		if( po.y != m_nDragPosY ){
//			MYTRACE( L"xPos=%d yPos=%d\n", po.x, po.y );

			hdc = ::GetDC( ::GetParent( GetParentHwnd() ) );
			::SetBkColor( hdc, RGB(0, 0, 0) );
			hBrush = ::CreateSolidBrush( RGB(255,255,255) );
			hBrushOld = (HBRUSH)::SelectObject( hdc, hBrush );

			::SetROP2( hdc, R2_XORPEN );
			::SetBkMode( hdc, TRANSPARENT );
			rc2.left = -1;
			rc2.top = m_nDragPosY;
			rc2.right = rc.right;
			rc2.bottom = rc2.top + 6;
			::Rectangle( hdc, rc2.left, rc2.top, rc2.right, rc2.bottom );

			m_nDragPosY =  po.y;

			rc2.left = -1;
			rc2.top = m_nDragPosY;
			rc2.right = rc.right;
			rc2.bottom = rc2.top + 6;
			::Rectangle( hdc, rc2.left, rc2.top, rc2.right, rc2.bottom );

			::SelectObject( hdc, hBrushOld );
			::DeleteObject( hBrush );
			::ReleaseDC( ::GetParent( GetParentHwnd() ), hdc );
		}
	}else{
		::GetClientRect( ::GetParent( GetParentHwnd() ), &rc );
		const int nCxVScroll = ScrollbarThicknessFor( GetParentHwnd() );	/* 垂直スクロールバーの幅 */
		rc.right -= nCxVScroll;

		if (!::GetCursorPos(&po)) return 0L;

		po_top.x = 0;
		po_top.y = 0;
		::ClientToScreen( ::GetParent( GetParentHwnd() ), &po_top );
		if( po.x < po_top.x ){
			po.x = po_top.x;
		}

		po_top.x = rc.right;
		po_top.y = 0;
		::ClientToScreen( ::GetParent( GetParentHwnd() ), &po_top );
		if( po.x > po_top.x - 6 ){
			po.x = po_top.x - 6;
		}

		::ScreenToClient( ::GetParent( GetParentHwnd() ), &po );

		if( po.x != m_nDragPosX ){
//			MYTRACE( L"xPos=%d yPos=%d\n", po.x, po.y );

			hdc = ::GetDC( ::GetParent( GetParentHwnd() ) );
			::SetBkColor( hdc, RGB(0, 0, 0) );
			hBrush = ::CreateSolidBrush( RGB(255,255,255) );
			hBrushOld = (HBRUSH)::SelectObject( hdc, hBrush );

			::SetROP2( hdc, R2_XORPEN );
			::SetBkMode( hdc, TRANSPARENT );

			rc2.left = m_nDragPosX;
			rc2.top = 0;
			rc2.right = rc2.left + 6;
			rc2.bottom = rc.bottom;
			::Rectangle( hdc, rc2.left, rc2.top, rc2.right, rc2.bottom );

			m_nDragPosX =  po.x;

			rc2.left = m_nDragPosX;
			rc2.top = 0;
			rc2.right = rc2.left + 6;
			rc2.bottom = rc.bottom;
			::Rectangle( hdc, rc2.left, rc2.top, rc2.right, rc2.bottom );

			::SelectObject( hdc, hBrushOld );
			::DeleteObject( hBrush );
			::ReleaseDC( ::GetParent( GetParentHwnd() ), hdc );
		}
	}
	return 0L;
}

//WM_LBUTTONUP
LRESULT CSplitBoxWnd::OnLButtonUp( cxx::WindowMessage::Handle hwnd, [[maybe_unused]] UINT uMsg, [[maybe_unused]] cxx::WindowMessage::Word wParam, [[maybe_unused]] cxx::WindowMessage::Long lParam )
{
	HDC			hdc;
	RECT		rc;
	RECT		rc2;
	HBRUSH		hBrush;
	HBRUSH		hBrushOld;
	if( hwnd != ::GetCapture() ){
		return 0L;
	}
	if( m_bVertical ){
		::GetClientRect( ::GetParent( GetParentHwnd() ), &rc );
		const int nCyHScroll = ScrollbarThicknessFor( GetParentHwnd() );	/* 水平スクロールバーの高さ */
		rc.bottom -= nCyHScroll;

		hdc = ::GetDC( ::GetParent( GetParentHwnd() ) );
		::SetBkColor( hdc, RGB(0, 0, 0) );
		hBrush = ::CreateSolidBrush( RGB(255,255,255) );
		hBrushOld = (HBRUSH)::SelectObject( hdc, hBrush );

		::SetROP2( hdc, R2_XORPEN );
		::SetBkMode( hdc, TRANSPARENT );
		rc2.left = -1;
		rc2.top = m_nDragPosY;
		rc2.right = rc.right;
		rc2.bottom = rc2.top + 6;
		::Rectangle( hdc, rc2.left, rc2.top, rc2.right, rc2.bottom );

		::SelectObject( hdc, hBrushOld );
		::DeleteObject( hBrush );
		::ReleaseDC( ::GetParent( GetParentHwnd() ), hdc );

		/* 親ウィンドウに、メッセージをポストする */
		::PostMessageAny( GetParentHwnd(), MYWM_DOSPLIT, 0, cxx::WindowMessage::ToLong(m_nDragPosY) );

	}else{
		::GetClientRect( ::GetParent( GetParentHwnd() ), &rc );
		const int nCxVScroll = ScrollbarThicknessFor( GetParentHwnd() );	/* 垂直スクロールバーの幅 */
		rc.right -= nCxVScroll;

		hdc = ::GetDC( ::GetParent( GetParentHwnd() ) );
		::SetBkColor( hdc, RGB(0, 0, 0) );
		hBrush = ::CreateSolidBrush( RGB(255,255,255) );
		hBrushOld = (HBRUSH)::SelectObject( hdc, hBrush );

		::SetROP2( hdc, R2_XORPEN );
		::SetBkMode( hdc, TRANSPARENT );

		rc2.left = m_nDragPosX;
		rc2.top = 0;
		rc2.right = rc2.left + 6;
		rc2.bottom = rc.bottom;
		::Rectangle( hdc, rc2.left, rc2.top, rc2.right, rc2.bottom );

		::SelectObject( hdc, hBrushOld );
		::DeleteObject( hBrush );
		::ReleaseDC( GetParentHwnd(), hdc );

		/* 親ウィンドウに、メッセージをポストする */
		::PostMessageAny( GetParentHwnd(), MYWM_DOSPLIT, cxx::WindowMessage::ToWord(m_nDragPosX), 0 );
	}
	::ReleaseCapture();
	return 0L;
}

//WM_LBUTTONDBLCLK
LRESULT CSplitBoxWnd::OnLButtonDblClk( [[maybe_unused]] cxx::WindowMessage::Handle hwnd, [[maybe_unused]] UINT uMsg, [[maybe_unused]] cxx::WindowMessage::Word wParam, [[maybe_unused]] cxx::WindowMessage::Long lParam )
{
	RECT		rc;
	int			nCyHScroll;
	if( m_bVertical ){
		::GetClientRect( GetParentHwnd(), &rc );
		nCyHScroll = ScrollbarThicknessFor( GetParentHwnd() );	/* 水平スクロールバーの高さ */
		rc.bottom -= nCyHScroll;

		/* 親ウィンドウに、メッセージをポストする */
		::PostMessageAny( GetParentHwnd(), MYWM_DOSPLIT, 0, cxx::WindowMessage::ToLong(rc.bottom / 2) );
	}
	else{
		::GetClientRect( GetParentHwnd(), &rc );
		nCyHScroll = ScrollbarThicknessFor( GetParentHwnd() );	/* 水平スクロールバーの高さ */
		rc.bottom -= nCyHScroll;

		/* 親ウィンドウに、メッセージをポストする */
		::PostMessageAny( GetParentHwnd(), MYWM_DOSPLIT, cxx::WindowMessage::ToWord(rc.right / 2), 0 );
	}
	return 0L;
}
