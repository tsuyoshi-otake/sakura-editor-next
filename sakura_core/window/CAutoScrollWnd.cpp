/*! @file */
/*
	Copyright (C) 2012, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "CAutoScrollWnd.h"
#include "view/CEditView.h"
#include "sakura_rc.h"

CAutoScrollWnd::CAutoScrollWnd()
: CWnd(L"::CAutoScrollWnd")
{
}

CAutoScrollWnd::~CAutoScrollWnd()
{
	Close();
}

cxx::WindowMessage::Handle CAutoScrollWnd::Create(HINSTANCE hInstance, CEditView& view,
	bool bVertical, bool bHorizontal, const CMyPoint& point)
{
	Close();
	m_cView = &view;
	LPCWSTR pszClassName;
	int idb, idc;
	if( bVertical ){
		if( bHorizontal ){
			idb = IDB_SCROLL_CENTER;
			idc = IDC_CURSOR_AUTOSCROLL_CENTER;
			pszClassName = L"SakuraAutoScrollCWnd";
		}else{
			idb = IDB_SCROLL_VERTICAL;
			idc = IDC_CURSOR_AUTOSCROLL_VERTICAL;
			pszClassName = L"SakuraAutoScrollVWnd";
		}
	}else{
		idb = IDB_SCROLL_HORIZONTAL;
		idc = IDC_CURSOR_AUTOSCROLL_HORIZONTAL;
		pszClassName = L"SakuraAutoScrollHWnd";
	}
	m_hCenterImg = (HBITMAP)::LoadImage(hInstance, MAKEINTRESOURCE(idb), IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION);
	HCURSOR hCursor = ::LoadCursor(GetModuleHandle(nullptr), MAKEINTRESOURCE(idc));

	/* ウィンドウクラス作成 */
	RegisterWC(
		hInstance,
		nullptr,
		nullptr,
		hCursor,
		(HBRUSH)(COLOR_3DFACE + 1),
		nullptr,
		pszClassName
	);

	/* 基底クラスメンバ呼び出し */
	const auto window = CWnd::Create(
		/* 初期化 */
		view.GetHwnd(),
		0,
		pszClassName,	// Pointer to a null-terminated string or is an atom.
		pszClassName, // pointer to window name
		WS_CHILD | WS_VISIBLE, // window style
		point.x-16, // horizontal position of window
		point.y-16, // vertical position of window
		32, // window width
		32, // window height
		nullptr // handle to menu, or child-window identifier
	);
	if (!window) Close();
	return window;
}

void CAutoScrollWnd::Close()
{
	m_cView = nullptr;
	DestroyWindow();

	if( m_hCenterImg ){
		::DeleteObject( m_hCenterImg );
		m_hCenterImg = nullptr;
	}
}

LRESULT CAutoScrollWnd::DispatchEvent(cxx::WindowMessage::Handle window, UINT message,
	cxx::WindowMessage::Word word, cxx::WindowMessage::Long param)
{
	switch (message) {
	case WM_LBUTTONDOWN:
	case WM_RBUTTONDOWN:
	case WM_MBUTTONDOWN:
		if (m_cView && m_cView->m_nAutoScrollMode) m_cView->AutoScrollExit();
		return 0;
	case WM_PAINT:
		Paint(window);
		return 0;
	default:
		return CWnd::DispatchEvent(window, message, word, param);
	}
}

void CAutoScrollWnd::Paint(cxx::WindowMessage::Handle window) const
{
	PAINTSTRUCT paint{};
	const auto target = ::BeginPaint(window, &paint);
	if (target && m_hCenterImg) {
		if (const auto source = ::CreateCompatibleDC(target)) {
			if (const auto previous = ::SelectObject(source, m_hCenterImg)) {
				::BitBlt(target, 0, 0, 32, 32, source, 0, 0, SRCCOPY);
				::SelectObject(source, previous);
			}
			::DeleteDC(source);
		}
	}
	::EndPaint(window, &paint);
}
