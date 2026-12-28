/*!	@file
	@brief ウィンドウの基本クラス

	@author Norio Nakatani
	@date 2000/01/11 新規作成
*/
/*
	Copyright (C) 2000-2001, Norio Nakatani
	Copyright (C) 2000, genta
	Copyright (C) 2003, MIK, KEITA
	Copyright (C) 2006, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/
#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include "window/CWnd.h"

LRESULT CALLBACK CWnd::WindowProc(cxx::WindowMessage::Handle window, UINT message,
	cxx::WindowMessage::Word word, cxx::WindowMessage::Long param)
{
	auto* owner = reinterpret_cast<CWnd*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
	if (message == WM_NCCREATE) {
		const auto* creation = reinterpret_cast<const CREATESTRUCTW*>(param);
		owner = static_cast<CWnd*>(creation->lpCreateParams);
		if (!owner || owner->m_hWnd) return FALSE;
		::SetLastError(ERROR_SUCCESS);
		if (!::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(owner))
			&& ::GetLastError() != ERROR_SUCCESS) return FALSE;
		owner->m_hWnd = window;
		owner->m_hwndParent = creation->hwndParent;
	}

	if (!owner) return ::DefWindowProcW(window, message, word, param);
	const auto result = owner->DispatchEvent(window, message, word, param);
	// A callback can synchronously destroy its window. Never detach a replacement.
	if ((message == WM_NCDESTROY || (message == WM_NCCREATE && !result))
		&& ::GetWindowLongPtrW(window, GWLP_USERDATA) == reinterpret_cast<LONG_PTR>(owner)
		&& owner->m_hWnd == window) {
		owner->DetachWindow();
	}
	return result;
}

void CWnd::DetachWindow() noexcept
{
	const auto window = m_hWnd;
	m_hWnd = nullptr;
	m_hwndParent = nullptr;
	if (window && ::GetWindowLongPtrW(window, GWLP_USERDATA) == reinterpret_cast<LONG_PTR>(this)) {
		::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
	}
}

CWnd::CWnd([[maybe_unused]] const WCHAR* pszInheritanceAppend)
{
#ifdef _DEBUG
	wcsncpy_s(m_szClassInheritances, std::size(m_szClassInheritances), L"CWnd", _TRUNCATE );
	wcsncat_s(m_szClassInheritances, std::size(m_szClassInheritances), pszInheritanceAppend, _TRUNCATE );
#endif
}

CWnd::~CWnd()
{
	const auto window = m_hWnd;
	// The derived object has already been destroyed. Do not dispatch into it.
	if (window && ::GetWindowLongPtrW(window, GWLP_USERDATA) == reinterpret_cast<LONG_PTR>(this)) {
		DetachWindow();
		::DestroyWindow(window);
	}
}

/* ウィンドウクラス作成 */
ATOM CWnd::RegisterWC(
	/* WNDCLASS用 */
	HINSTANCE	hInstance,
	HICON		hIcon,			// Handle to the class icon.
	HICON		hIconSm,		// Handle to a small icon
	HCURSOR		hCursor,		// Handle to the class cursor.
	HBRUSH		hbrBackground,	// Handle to the class background brush.
	LPCWSTR		lpszMenuName,	// Pointer to a null-terminated character string that specifies the resource name of the class menu, as the name appears in the resource file.
	LPCWSTR		lpszClassName	// Pointer to a null-terminated string or is an atom.
)
{
	m_hInstance = hInstance;

	/* ウィンドウクラスの登録 */
	WNDCLASSEX wc;
	wc.cbSize = sizeof(wc);
	//	Apr. 27, 2000 genta
	//	サイズ変更時のちらつきを抑えるためCS_HREDRAW | CS_VREDRAW を外した
	wc.style = CS_DBLCLKS;
	wc.lpfnWndProc   = WindowProc;
	wc.cbClsExtra    = 0;
	wc.cbWndExtra    = 0;
	wc.hInstance     = m_hInstance;
	wc.hIcon         = hIcon;
	wc.hCursor       = hCursor;
	wc.hbrBackground = hbrBackground;
	wc.lpszMenuName  = lpszMenuName;
	wc.lpszClassName = lpszClassName;
	wc.hIconSm       = hIconSm;
	return ::RegisterClassEx( &wc );
}

/* 作成 */
cxx::WindowMessage::Handle CWnd::Create(
	/* CreateWindowEx()用 */
	cxx::WindowMessage::Handle hwndParent,
	DWORD		dwExStyle,		// extended window style
	LPCWSTR		lpszClassName,	// Pointer to a null-terminated string or is an atom.
	LPCWSTR		lpWindowName,	// pointer to window name
	DWORD		dwStyle,		// window style
	int			x,				// horizontal position of window
	int			y,				// vertical position of window
	int			nWidth,			// window width
	int			nHeight,		// window height
	HMENU		hMenu			// handle to menu, or child-window identifier
)
{
	// Each object owns one native lifetime. Reject recursive creation of that
	// same object without affecting nested windows or windows on other threads.
	if (m_hWnd) return nullptr;
	const auto window = ::CreateWindowExW(
		dwExStyle, // extended window style
		lpszClassName, // pointer to registered class name
		lpWindowName, // pointer to window name
		dwStyle, // window style
		x, // horizontal position of window
		y, // vertical position of window
		nWidth, // window width
		nHeight, // window height
		hwndParent, // handle to parent or owner window
		hMenu, // handle to menu, or child-window identifier
		m_hInstance, // handle to application instance
		this	// passed directly to WM_NCCREATE
	);

	if (!window) {
		::MessageBox(hwndParent, L"CWnd::Create()\n\n::CreateWindowEx failed.", L"error", MB_OK);
	}
	return window;
}

/* メッセージ配送 */
LRESULT CWnd::DispatchEvent( cxx::WindowMessage::Handle hwnd, UINT msg, cxx::WindowMessage::Word wp, cxx::WindowMessage::Long lp )
{
	#define CALLH(message, method) case message: return method( hwnd, msg, wp, lp )
	switch( msg ){
	CALLH( WM_DESTROY			, OnDestroy			);
	CALLH( WM_SIZE				, OnSize			);
	CALLH( WM_COMMAND			, OnCommand			);
	CALLH( WM_LBUTTONDOWN		, OnLButtonDown		);
	CALLH( WM_LBUTTONUP			, OnLButtonUp		);
	CALLH( WM_LBUTTONDBLCLK		, OnLButtonDblClk	);
	CALLH( WM_RBUTTONDOWN		, OnRButtonDown		);
	CALLH( WM_MBUTTONDOWN		, OnMButtonDown		);
	CALLH( WM_MOUSEMOVE			, OnMouseMove		);
	CALLH( WM_PAINT				, OnPaint			);
	CALLH( WM_TIMER				, OnTimer			);

	CALLH( WM_MEASUREITEM		, OnMeasureItem		);
	CALLH( WM_NOTIFY			, OnNotify			);	//@@@ 2003.05.31 MIK
	CALLH( WM_DRAWITEM			, OnDrawItem		);	// 2006.02.01 ryoji
	CALLH( WM_CAPTURECHANGED	, OnCaptureChanged	);	// 2006.11.30 ryoji

	default:
		if( WM_APP <= msg && msg <= 0xBFFF ){
			/* アプリケーション定義のメッセージ(WM_APP <= msg <= 0xBFFF) */
			return DispatchEvent_WM_APP( hwnd, msg, wp, lp );
		}
		break;	/* default */
	}
	#undef CALLH
	return CallDefWndProc( hwnd, msg, wp, lp );
}

/* アプリケーション定義のメッセージ(WM_APP <= msg <= 0xBFFF) */
LRESULT CWnd::DispatchEvent_WM_APP( cxx::WindowMessage::Handle hwnd, UINT msg, cxx::WindowMessage::Word wp, cxx::WindowMessage::Long lp )
{
	return CallDefWndProc( hwnd, msg, wp, lp );
}

/* デフォルトメッセージ処理 */
LRESULT CWnd::CallDefWndProc( cxx::WindowMessage::Handle hwnd, UINT msg, cxx::WindowMessage::Word wp, cxx::WindowMessage::Long lp )
{
	return ::DefWindowProc( hwnd, msg, wp, lp );
}

/* ウィンドウを破棄 */
void CWnd::DestroyWindow()
{
	const auto window = m_hWnd;
	if (window && ::DestroyWindow(window) && m_hWnd == window) {
		DetachWindow();
	}
}
