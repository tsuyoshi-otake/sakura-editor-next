/*!	@file
	@brief Dialog Boxの基底クラス

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000, jepro
	Copyright (C) 2001, jepro, Stonee
	Copyright (C) 2002, aroka, YAZAKI
	Copyright (C) 2003, MIK, KEITA
	Copyright (C) 2005, MIK
	Copyright (C) 2006, ryoji
	Copyright (C) 2009, ryoji
	Copyright (C) 2011, nasukoji
	Copyright (C) 2012, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/
#include "StdAfx.h"
#include "dlg/CDialog.h"
#include <algorithm>
#include <bit>
#include <climits>
#include "CEditApp.h"
#include "CSelectLang.h"
#include "cxx/WindowMessage.hpp"
#include "env/DLLSHAREDATA.h"
#include "view/CEditView.h"
#include "parse/CWordParse.h"
#include "recent/CRecent.h"
#include "util/os.h"
#include "util/shell.h"
#include "util/module.h"
#include "util/window.h"
#include "apiwrap/StdApi.h"
#include "apiwrap/StdControl.h"
#include "apiwrap/DarkMode.h"

// Establish the association before a derived hook runs. Defer other messages
// until the controls are ready, as when the base used to set DWLP_USER.
INT_PTR CALLBACK CDialog::DialogProc(cxx::WindowMessage::Handle dialog, UINT message,
	cxx::WindowMessage::Word word, cxx::WindowMessage::Long value)
{
	if (message == WM_INITDIALOG) {
		auto* const owner = std::bit_cast<CDialog*>(value);
		if (!owner) return FALSE;
		::SetLastError(ERROR_SUCCESS);
		if (!::SetWindowLongPtrW(dialog, DWLP_USER, value) && ::GetLastError() != ERROR_SUCCESS) {
			if (owner->m_bModal) ::EndDialog(dialog, -1);
			else ::DestroyWindow(dialog);
			return FALSE;
		}
		owner->m_hWnd = dialog;
		owner->m_receiveNotifications = false;
		return owner->DispatchEvent(dialog, message, word, value);
	}

	auto* const owner = std::bit_cast<CDialog*>(::GetWindowLongPtrW(dialog, DWLP_USER));
	if (!owner) return FALSE;
	if (message == WM_NCDESTROY) {
		// CDlgCancel may release its final owner during this callback.
		::SetWindowLongPtrW(dialog, DWLP_USER, 0);
		if (owner->m_hWnd == dialog) owner->m_hWnd = nullptr;
	} else if (!owner->m_receiveNotifications) {
		return FALSE;
	}
	return owner->DispatchEvent(dialog, message, word, value);
}

/*!	コンストラクタ

	@date 2002.2.17 YAZAKI CShareDataのインスタンスは、CProcessにひとつあるのみ。
*/
CDialog::CDialog(bool bSizable, bool bCheckShareData)
	: ShareDataClient(bCheckShareData ? ShareDataRequirement::Required : ShareDataRequirement::Optional)
	, m_bSizable(bSizable)
{}

CDialog::~CDialog()
{
//	MYTRACE( L"CDialog::~CDialog()\n" );
	CloseDialog( 0 );
	return;
}

void CDialog::PrepareDialog(HINSTANCE instance, cxx::WindowMessage::Handle parent, bool modal) noexcept
{
	m_bModal = modal;
	m_hInstance = instance;
	m_hwndParent = parent;
}

// Resource-backed dialogs use the language module. An indirect template
// belongs to the caller's module.
INT_PTR CDialog::DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent,
	int resource)
{
	PrepareDialog(instance, parent, true);
	return ::DialogBoxParamW(CSelectLang::getLangRsrcInstance(), MAKEINTRESOURCEW(resource),
		parent, DialogProc, cxx::WindowMessage::ToLong(this));
}

cxx::WindowMessage::Handle CDialog::DoModeless(HINSTANCE instance, cxx::WindowMessage::Handle parent,
	int resource, int show)
{
	PrepareDialog(instance, parent, false);
	const auto created = ::CreateDialogParamW(CSelectLang::getLangRsrcInstance(), MAKEINTRESOURCEW(resource),
		parent, DialogProc, cxx::WindowMessage::ToLong(this));
	return ShowModeless(created, show);
}

cxx::WindowMessage::Handle CDialog::DoModeless(HINSTANCE instance, cxx::WindowMessage::Handle parent,
	LPCDLGTEMPLATE layout, int show)
{
	PrepareDialog(instance, parent, false);
	const auto created = ::CreateDialogIndirectParamW(instance, layout, parent,
		DialogProc, cxx::WindowMessage::ToLong(this));
	return ShowModeless(created, show);
}

cxx::WindowMessage::Handle CDialog::ShowModeless(cxx::WindowMessage::Handle created, int show)
{
	// An initialization or show callback can already have closed the dialog.
	if (!created || created != m_hWnd) return nullptr;
	::ShowWindow(created, show);
	return m_hWnd == created ? created : nullptr;
}

void CModelessViewDialog::ChangeView(CEditView& source) noexcept
{
	m_sourceDocument = source.GetDocument();
	m_sourceView = &source;
	if (!BoundView()) ClearView();
}

CEditView* CModelessViewDialog::BoundView() const noexcept
{
	return m_sourceDocument ? m_sourceDocument->FindAttachedView(m_sourceView) : nullptr;
}

void CModelessViewDialog::ClearView() noexcept
{
	m_sourceDocument = nullptr;
	m_sourceView = nullptr;
}

cxx::WindowMessage::Handle CModelessViewDialog::ShowForView(HINSTANCE instance,
	cxx::WindowMessage::Handle parent, int resource, int show)
{
	const auto window = BoundView() ? CDialog::DoModeless(instance, parent, resource, show) : nullptr;
	if (!window) ClearView();
	return window;
}

void CModelessViewDialog::RefreshHistoryCombo(int id, const std::wstring& text)
{
	const auto combo = GetItemHwnd(id);
	if (!combo) return;
	// Preserve selection in the edit field when only the drop-down history changes.
	// CB_RESETCONTENT would also clear the edit field.
	for (int remaining = ApiWrap::Combo_GetCount(combo); remaining > 0; --remaining) {
		if (ApiWrap::Combo_DeleteString(combo, 0) == CB_ERR) break;
	}
	std::wstring current;
	if (!ApiWrap::Wnd_GetText(combo, current) || current != text) {
		ApiWrap::Wnd_SetText(combo, text.c_str());
	}
}

BOOL CModelessViewDialog::OnDestroy()
{
	ClearView();
	return CDialog::OnDestroy();
}

void CDialog::CloseDialog(INT_PTR result)
{
	if (!m_hWnd) return;
	// Destruction clears the binding. A synchronous DestroyWindow can also
	// release the final dialog owner, so do not touch the object afterwards.
	if (m_bModal) ::EndDialog(m_hWnd, result);
	else ::DestroyWindow(m_hWnd);
}

BOOL CDialog::OnInitDialog()
{
	EnableDialogNotifications();
	const auto hwndDlg = GetHwnd();
	m_hFontDialog = UpdateDialogFont( hwndDlg );

	// --- Dark Mode ---
	auto hWnd = m_hWnd;
	DarkMode::setColorizeTitleBarConfig(true);
	DarkMode::setDarkWndNotifySafeEx(hWnd, true, true);
	DarkMode::setWindowEraseBgSubclass(hWnd);
	DarkMode::setWindowMenuBarSubclass(hWnd);
	DarkMode::setWindowExStyle(hWnd, false, WS_EX_COMPOSITED);

	/* ダイアログデータの設定 */
	SetData();

	SetDialogPosSize();

	return TRUE;
}

void CDialog::RestoreSavedBounds(RECT bounds) noexcept
{
	// Keep the legacy "not saved" marker. Compute in a wider type because
	// these coordinates come from a settings file, not necessarily a window.
	if (bounds.left == 0 && bounds.bottom == 0) return;
	const auto width = static_cast<long long>(bounds.right) - bounds.left;
	const auto height = static_cast<long long>(bounds.bottom) - bounds.top;
	if (width <= 0 || width > INT_MAX || height <= 0 || height > INT_MAX) return;
	m_xPos = bounds.left;
	m_yPos = bounds.top;
	m_nWidth = static_cast<int>(width);
	m_nHeight = static_cast<int>(height);
}

void CDialog::SaveBounds(RECT& bounds) const noexcept
{
	// OnDestroy captures the normal placement before clearing the window.
	// Leave the last valid settings intact when no size could be recovered.
	if (m_nWidth <= 0 || m_nHeight <= 0) return;
	const auto right = static_cast<long long>(m_xPos) + m_nWidth;
	const auto bottom = static_cast<long long>(m_yPos) + m_nHeight;
	if (right > LONG_MAX || bottom > LONG_MAX) return;
	bounds = { m_xPos, m_yPos, static_cast<LONG>(right), static_cast<LONG>(bottom) };
}

void CDialog::FitToWorkspace(const RECT& monitor, const RECT& work) noexcept
{
	// 左・上のタスクバー分を加算して調整後に引くと、ワークスペースでの
	// 最小座標はモニタの原点になる。上下左右の空きは可動範囲から除く。
	// 収まらない場合も幅と高さを保存し、左端・上端を優先する。
	const auto fit = [](int position, int extent, LONG origin, LONG start, LONG end) {
		const auto range = std::max(0LL, static_cast<long long>(end) - start - 2 - extent);
		const auto fitted = std::clamp<long long>(position, origin, origin + range);
		return static_cast<int>(std::min(fitted, static_cast<long long>(LONG_MAX) - extent));
	};
	m_xPos = fit(m_xPos, m_nWidth, monitor.left, work.left, work.right);
	m_yPos = fit(m_yPos, m_nHeight, monitor.top, work.top, work.bottom);
}

void CDialog::SetDialogPosSize()
{
#if 0
	/* ダイアログのサイズ、位置の再現 */
	if( -1 != m_xPos && -1 != m_yPos ){
		::SetWindowPos( m_hWnd, NULL, m_xPos, m_yPos, 0, 0, SWP_NOSIZE | SWP_NOOWNERZORDER | SWP_NOZORDER );
		DEBUG_TRACE( L"CDialog::OnInitDialog() m_xPos=%d m_yPos=%d\n", m_xPos, m_yPos );
	}
	if( -1 != m_nWidth && -1 != m_nHeight ){
		::SetWindowPos( m_hWnd, NULL, 0, 0, m_nWidth, m_nHeight, SWP_NOMOVE | SWP_NOOWNERZORDER | SWP_NOZORDER );
	}
#endif

	if( -1 != m_xPos && -1 != m_yPos ){
		/* ウィンドウ位置・サイズを再現 */
		// 2014.11.28 フォント変更対応
		if( m_nWidth == -1 && m_nHeight == -1 ){
			RECT	rc;
			::GetWindowRect( m_hWnd, &rc );
			m_nWidth = rc.right - rc.left;
			m_nHeight = rc.bottom - rc.top;
		}

		if( !(::GetWindowLongPtr( m_hWnd, GWL_STYLE ) & WS_CHILD) ){
			// 2006.06.09 ryoji
			// モニタのワーク領域よりも左右上下に１ドット小さい領域内に全体が収まるように位置調整する
			//
			// note: ダイアログをワーク領域境界にぴったり合わせようとすると、
			//       強制的に親の中央に移動させられてしまうときがある
			//      （マルチモニタ環境で親が非プライマリモニタにある場合だけ？）
			//       状況に合わせて処理を変えるのは厄介なので、一律、１ドットの空きを入れる

			RECT rc;
			RECT rcWork;
			RECT rcMonitor;
			rc.left = m_xPos;
			rc.top = m_yPos;
			rc.right = m_xPos + m_nWidth;
			rc.bottom = m_yPos + m_nHeight;

			GetMonitorWorkRect(&rc, &rcWork, &rcMonitor);
			FitToWorkspace(rcMonitor, rcWork);
		}

		WINDOWPLACEMENT cWindowPlacement;
		cWindowPlacement.length = sizeof( cWindowPlacement );
		cWindowPlacement.showCmd = m_nShowCmd;	//	最大化・最小化
		cWindowPlacement.rcNormalPosition.left = m_xPos;
		cWindowPlacement.rcNormalPosition.top = m_yPos;
		cWindowPlacement.rcNormalPosition.right = m_nWidth + m_xPos;
		cWindowPlacement.rcNormalPosition.bottom = m_nHeight + m_yPos;
		::SetWindowPlacement( m_hWnd, &cWindowPlacement );
	}
}

BOOL CDialog::OnDestroy( void )
{
	/* ウィンドウ位置・サイズを記憶 */
	WINDOWPLACEMENT cWindowPlacement;
	cWindowPlacement.length = sizeof( cWindowPlacement );
	if (::GetWindowPlacement( m_hWnd, &cWindowPlacement )){
		m_nShowCmd = cWindowPlacement.showCmd;	//	最大化・最小化
		m_xPos = cWindowPlacement.rcNormalPosition.left;
		m_yPos = cWindowPlacement.rcNormalPosition.top;
		m_nWidth = cWindowPlacement.rcNormalPosition.right - cWindowPlacement.rcNormalPosition.left;
		m_nHeight = cWindowPlacement.rcNormalPosition.bottom - cWindowPlacement.rcNormalPosition.top;
	}
	if( !m_bSizable ){
		m_nWidth = -1;
		m_nHeight = -1;
	}
	/* 破棄 */
	m_sizeBox.reset(nullptr);
	m_hWnd = nullptr;
	return TRUE;
}

BOOL CDialog::OnBnClicked( int wID )
{
	switch( wID ){
	case IDCANCEL:	// Fall through.
	case IDOK:
		CloseDialog( wID );
		return TRUE;
	default:
		break;
	}
	return FALSE;
}

BOOL CDialog::OnSize(bool maximized)
{
	if (!m_sizeBox) return FALSE;
	RECT rc{};
	if (!::GetClientRect(m_hWnd, &rc)) return FALSE;
	const auto width = ::GetSystemMetrics(SM_CXVSCROLL);
	const auto height = ::GetSystemMetrics(SM_CYHSCROLL);
	::SetWindowPos(m_sizeBox.get(), nullptr, rc.right - rc.left - width, rc.bottom - rc.top - height,
		width, height, SWP_NOOWNERZORDER | SWP_NOZORDER);
	// SetWindowPos と ShowWindow の同期通知で破棄され得る。操作ごとに取得し直す。
	const auto withSizeBox = [this](const auto& action) {
		if (const auto box = m_sizeBox.get()) action(box);
	};
	withSizeBox([maximized](auto box) { ::ShowWindow(box, maximized ? SW_HIDE : SW_SHOW); });
	withSizeBox([](auto box) { ::InvalidateRect(box, nullptr, TRUE); });
	return FALSE;
}

BOOL CDialog::LimitResize(MINMAXINFO& limits, POINT initial, POINT maxScale) noexcept
{
	if (initial.x < 0 || initial.y < 0) return FALSE;
	limits.ptMinTrackSize = initial;
	limits.ptMaxTrackSize = { initial.x * maxScale.x, initial.y * maxScale.y };
	return FALSE; // Preserve default WM_GETMINMAXINFO processing.
}

void CDialog::CreateSizeBox()
{
	if (!m_hWnd || m_sizeBox) return;
	m_sizeBox.reset(::CreateWindowExW(WS_EX_CONTROLPARENT, WC_SCROLLBARW, nullptr,
		WS_VISIBLE | WS_CHILD | SBS_SIZEBOX | SBS_SIZEGRIP, 0, 0, 0, 0,
		m_hWnd, nullptr, CSelectLang::getLangRsrcInstance(), nullptr));
	if (m_sizeBox) ::ShowWindow(m_sizeBox.get(), SW_SHOW);
}

// Coordinates in mouse messages are signed, including on secondary monitors.
POINT CDialog::MessagePoint(cxx::WindowMessage::Long packed) noexcept
{
	return { static_cast<short>(LOWORD(packed)), static_cast<short>(HIWORD(packed)) };
}

INT_PTR CDialog::DispatchEvent(cxx::WindowMessage::Handle, UINT message,
	cxx::WindowMessage::Word word, cxx::WindowMessage::Long value)
{
	switch (message) {
	case WM_INITDIALOG: return OnInitDialog();
	case WM_DESTROY: return OnDestroy();
	case WM_PARENTNOTIFY:
		if (LOWORD(word) == WM_DESTROY && m_sizeBox.get() == cxx::WindowMessage::Sender(value)) {
			// The native parent can remove a child before the dialog closes.
			(void)m_sizeBox.release();
		}
		return FALSE;
	case WM_COMMAND: return OnCommand(LOWORD(word), HIWORD(word), cxx::WindowMessage::Sender(value));
	case WM_NOTIFY: return value ? OnNotify(std::bit_cast<NMHDR*>(value)) : FALSE;
	case WM_SIZE: return OnSize(word == SIZE_MAXIMIZED);
	case WM_GETMINMAXINFO: return value ? OnMinMaxInfo(*std::bit_cast<MINMAXINFO*>(value)) : FALSE;
	case WM_DRAWITEM: return value ? OnDrawItem(*std::bit_cast<const DRAWITEMSTRUCT*>(value)) : FALSE;
	case WM_CTLCOLORLISTBOX:
		if (!word || !value) return FALSE;
		return cxx::WindowMessage::ToLong(OnListBoxColor(cxx::WindowMessage::Sender(value), std::bit_cast<HDC>(word)));
	case WM_TIMER: return OnTimer(word);
	case WM_ACTIVATE:
		switch (LOWORD(word)) {
		case WA_ACTIVE:
		case WA_CLICKACTIVE: return OnActivate(true);
		case WA_INACTIVE: return OnActivate(false);
		default: return FALSE;
		}
	case WM_HELP: return value ? OnPopupHelp(*std::bit_cast<const HELPINFO*>(value)) : FALSE;
	case WM_CONTEXTMENU: return OnContextMenu(cxx::WindowMessage::Sender(word), MessagePoint(value));
	// Keep the historical default responses for messages with no derived handlers.
	case WM_MOVE:
	case WM_KEYDOWN: return TRUE;
	case WM_VKEYTOITEM:
	case WM_CHARTOITEM: return -1;
	default: return FALSE;
	}
}

BOOL CDialog::OnCommand(int wID, int wNotifyCode, cxx::WindowMessage::Handle hwndCtl)
{
	// IDOK と IDCANCEL はボタンからでなくても同じ扱い
	// MSDN [Windows Management] "Dialog Box Programming Considerations"
	if( wID == IDOK || wID == IDCANCEL ){
		return OnBnClicked( wID );
	}

	// 通知元がコントロールだった場合の処理
	if (hwndCtl) {
		// A delayed notification from a destroyed or unrelated control cannot
		// mutate another dialog which happens to use the same resource ID.
		if (!m_hWnd || !::IsChild(m_hWnd, hwndCtl) || LOWORD(::GetDlgCtrlID(hwndCtl)) != wID) return FALSE;
		const ControlSource control{ hwndCtl, wID };
		WCHAR szClass[32];
		if (!::GetClassNameW(hwndCtl, szClass, int(std::size(szClass)))) return FALSE;
		if( ::lstrcmpi(szClass, L"Button") == 0 ){
			switch( wNotifyCode ){
			/* ボタン／チェックボックスがクリックされた */
			case BN_CLICKED:	return OnBnClicked( wID );
			default:
				break;
			}
		}else if( ::lstrcmpi(szClass, L"Static") == 0 ){
			switch( wNotifyCode ){
			case STN_CLICKED:	return OnStnClicked( wID );
			default:
				break;
			}
		}else if( ::lstrcmpi(szClass, L"Edit") == 0 ){
			switch( wNotifyCode ){
			case EN_CHANGE:		return OnEnChange(control);
			case EN_SETFOCUS:	return OnEnSetFocus(control);
			case EN_KILLFOCUS:	return OnEnKillFocus(control);
			default:
				break;
			}
		}else if( ::lstrcmpi(szClass, L"ListBox") == 0 ){
			switch( wNotifyCode ){
			case LBN_SELCHANGE:	return OnLbnSelChange(control);
			case LBN_DBLCLK:	return OnLbnDblclk( wID );
			default:
				break;
			}
		}else if( ::lstrcmpi(szClass, L"ComboBox") == 0 ){
			switch( wNotifyCode ){
			/* コンボボックス用メッセージ */
			case CBN_SELCHANGE:	return OnCbnSelChange(control);
			// @@2005.03.31 MIK タグジャンプDialogで使うので追加
			case CBN_EDITCHANGE:	return OnCbnEditChange(control);
			case CBN_DROPDOWN:	return OnCbnDropDown(control);
		//	case CBN_CLOSEUP:	return OnCbnCloseUp(control);
			case CBN_SELENDOK:	return OnCbnSelEndOk(control);
			default:
				break;
			}
		}
	}

	return FALSE;
}

//@@@ 2002.01.18 add start
BOOL CDialog::OnPopupHelp(const HELPINFO& help)
{
	MyWinHelp(static_cast<cxx::WindowMessage::Handle>(help.hItemHandle), HELP_WM_HELP,
		cxx::WindowMessage::ToWord(GetHelpIdTable()));
	return TRUE;
}

BOOL CDialog::OnContextMenu(cxx::WindowMessage::Handle, POINT)
{
	MyWinHelp(m_hWnd, HELP_CONTEXTMENU, cxx::WindowMessage::ToWord(GetHelpIdTable()));
	return TRUE;
}

const DWORD p_helpids[] = {
	0, 0
};

LPVOID CDialog::GetHelpIdTable(void)
{
	return (LPVOID)p_helpids;
}
//@@@ 2002.01.18 add end

BOOL CDialog::OnCbnSelEndOk(ControlSource control)
{
	const auto hwndCtl = control.sender;
	//コンボボックスのリストを表示したまま文字列を編集し、Enterキーを
	//押すと文字列が消える現象の対策。
	//Enterキーを押してこの関数に入ったら、リストを非表示にしてしまう。

	//リストを非表示にすると前方一致する文字列を選んでしまうので、
	//事前に文字列を退避し、リスト非表示後に復元する。

	//文字列を退避
	int nLength = ::GetWindowTextLength( hwndCtl );
	auto sBuf = std::make_unique<WCHAR[]>(static_cast<size_t>(nLength) + 1);
	::GetWindowText( hwndCtl, sBuf.get(), nLength+1 );
	sBuf[nLength] = L'\0';

	//リストを非表示にする
	ApiWrap::Combo_ShowDropdown( hwndCtl, FALSE );

	//文字列を復元・全選択
	::SetWindowText( hwndCtl, sBuf.get() );
	ApiWrap::Combo_SetEditSel( hwndCtl, 0, -1 );

	return TRUE;
}

BOOL CDialog::OnCbnDropDown(ControlSource control)
{
	return OnCbnDropDown(control.sender, false);
}
/** コンボボックスのドロップダウン時処理

	コンボボックスがドロップダウンされる時に
	ドロップダウンリストの幅をアイテム文字列の最大表示幅に合わせる

	@param hwndCtl [in]		コンボボックスのウィンドウハンドル
	@param scrollBar [in] スクロールバー幅を加える

	@author ryoji
	@date 2009.03.29 新規作成
*/
BOOL CDialog::OnCbnDropDown(cxx::WindowMessage::Handle hwndCtl, bool scrollBar)
{
	LONG nWidth;
	RECT rc;
	SIZE sizeText;
	const int nMargin = 8;
	int nScrollWidth = scrollBar ? ::GetSystemMetrics( SM_CXVSCROLL ) + 2 : 2;

	if (!hwndCtl || !::GetWindowRect(hwndCtl, &rc)) return FALSE;
	cxx::ResourceHolder<&::ReleaseDC> dc(hwndCtl);
	dc.reset(::GetDC(hwndCtl));
	if (!dc) return FALSE;
	cxx::ResourceHolder<&::SelectObject> restore(dc.get());
	const auto font = std::bit_cast<HFONT>(::SendMessageAny(hwndCtl, WM_GETFONT, 0, 0));
	if (font) restore.reset(::SelectObject(dc.get(), font));
	const auto nItem = ApiWrap::Combo_GetCount(hwndCtl);
	nWidth = rc.right - rc.left - nMargin + nScrollWidth;
	std::wstring item;
	for (int iItem = 0; iItem < nItem; ++iItem) {
		if (!ApiWrap::Combo_GetLBText(hwndCtl, iItem, item) || item.empty()) continue;
		if (::GetTextExtentPoint32(dc.get(), item.data(), static_cast<int>(item.size()), &sizeText)) {
			nWidth = std::max(nWidth, sizeText.cx + nScrollWidth);
		}
	}
	ApiWrap::Combo_SetDroppedWidth( hwndCtl, nWidth + nMargin );
	return TRUE;
}

// static
bool CDialog::DirectoryUp( WCHAR* szDir )
{
	size_t nLen = wcslen( szDir );
	if( 3 < nLen ){
		// X:\ や\\. より長い
		CutLastYenFromDirectoryPath( szDir );
		const WCHAR *p = GetFileTitlePointer(szDir);
		if( 0 < p - szDir){
			if( 3 < p - szDir ){
				szDir[p - szDir - 1] = '\0'; // \を削るので-1
			}else{
				// 「C:\」の\を残す
				szDir[p - szDir] = '\0';
			}
		}
		return true;
	}
	return false;
}

// コントロールに画面のフォントを設定	2012/11/27 Uchi
void CDialog::SetMainFont(int id, CFontAutoDeleter& owner)
{
	const auto hTarget = GetItemHwnd(id);
	if (!hTarget) return;

	LOGFONT lf{};
	const auto previous = std::bit_cast<HFONT>(::SendMessageW(hTarget, WM_GETFONT, 0, 0));
	if (!previous || !::GetObjectW(previous, sizeof(lf), &lf)) return;
	const LONG nfHeight = lf.lfHeight;

	// LOGFONTの作成
	lf = m_pShareData->CommonSettings().m_sView.m_lf;
	lf.lfHeight			= nfHeight;
	lf.lfWidth			= 0;
	lf.lfEscapement		= 0;
	lf.lfOrientation	= 0;
	lf.lfWeight			= FW_NORMAL;
	lf.lfItalic			= FALSE;
	lf.lfUnderline		= FALSE;
	lf.lfStrikeOut		= FALSE;
	//lf.lfCharSet		= lf.lfCharSet;
	lf.lfOutPrecision	= OUT_TT_ONLY_PRECIS;		// Raster Font を使わないように
	//lf.lfClipPrecision	= lf.lfClipPrecision;
	//lf.lfQuality		= lf.lfQuality;
	//lf.lfPitchAndFamily	= lf.lfPitchAndFamily;
	//wcsncpy( lf.lfFaceName, lf.lfFaceName, int(std::size(lf.lfFaceName)));	// 画面のフォントに設定	2012/11/27 Uchi

	// フォントを作成
	if (const auto font = ::CreateFontIndirectW(&lf)) {
		owner.Adopt(font);
		::SendMessageW(hTarget, WM_SETFONT, cxx::WindowMessage::ToWord(font), FALSE);
	}
}

void CDialog::ResizeItem(const SAnchorList& control, const POINT& ptDlgDefault, const POINT& ptDlgNew,
	const RECT& rcItemDefault, bool bUpdate)
{
	const auto hTarget = GetItemHwnd(control.id);
	if (!hTarget) return;
	const auto anchor = control.anchor;
	POINT pt;
	int height, width;
	pt.x = rcItemDefault.left;
	pt.y = rcItemDefault.top;
	width = rcItemDefault.right - rcItemDefault.left;
	height = rcItemDefault.bottom - rcItemDefault.top;
	if( (anchor & (ANCHOR_LEFT | ANCHOR_RIGHT)) == ANCHOR_LEFT ){
		// なし
	}
	else if( (anchor & (ANCHOR_LEFT | ANCHOR_RIGHT)) == ANCHOR_RIGHT ){
		/*
			[<- rcItemDefault.left ->[   ]      ]
			[<- rcItemDefault.right  [ ->]      ]
			[<-    ptDlgDefault.x             ->]
			[<-    ptDlgNew.x             [   ]    ->]
			[<-    pt.x                 ->[   ]      ]
		*/
		pt.x = rcItemDefault.left + (ptDlgNew.x - ptDlgDefault.x);
	}
	else if( (anchor & (ANCHOR_LEFT | ANCHOR_RIGHT)) == (ANCHOR_LEFT | ANCHOR_RIGHT) ){
		/*
			[<-    ptDlgNew.x        [   ]         ->]
			[                        [<-width->]     ]
		*/
		width = ptDlgNew.x - rcItemDefault.left - (ptDlgDefault.x - rcItemDefault.right);
	}
	
	if( (anchor & (ANCHOR_TOP | ANCHOR_BOTTOM) ) == ANCHOR_TOP ){
		// なし
	}
	else if( (anchor & (ANCHOR_TOP | ANCHOR_BOTTOM) ) == ANCHOR_BOTTOM ){
		pt.y = rcItemDefault.top + (ptDlgNew.y - ptDlgDefault.y);
	}
	else if( (anchor & (ANCHOR_TOP | ANCHOR_BOTTOM) ) == (ANCHOR_TOP | ANCHOR_BOTTOM) ){
		height = ptDlgNew.y - rcItemDefault.top - (ptDlgDefault.y - rcItemDefault.bottom);
	}
//	::MoveWindow( hTarget, pt.x, pt.y, width, height, FALSE );
	::SetWindowPos( hTarget, nullptr, pt.x, pt.y, width, height,
				SWP_NOOWNERZORDER | SWP_NOZORDER );
	if( bUpdate ){
		::InvalidateRect( hTarget, nullptr, TRUE );
	}
}

void CDialog::GetItemClientRect( int wID, RECT& rc )
{
	POINT po;
	::GetWindowRect( GetItemHwnd(wID), &rc );
	po.x = rc.left;
	po.y = rc.top;
	::ScreenToClient( GetHwnd(), &po );
	rc.left = po.x;
	rc.top  = po.y;
	po.x = rc.right;
	po.y = rc.bottom;
	::ScreenToClient( GetHwnd(), &po );
	rc.right  = po.x;
	rc.bottom = po.y;
}

/*! コンボボックスのリストアイテムを関連付けられた履歴と共に削除する
 */
static void DeleteRecentItem(
	cxx::WindowMessage::Handle hwndCombo,	//!< コンボボックスのハンドル
	int			nIndex,		//!< 選択中のリストアイテムのインデックス
	CRecent&	recent		//!< コンボに関連付けられた履歴
)
{
	// アイテムインデックスは0以上の整数である必要がある
	if( nIndex < 0 ){
		return;
	}

	// ドロップダウンリスト内の選択されたテキストを取得
	CNativeW cItemText;
	if( ApiWrap::Combo_GetLBText( hwndCombo, nIndex, cItemText ) ){
		// エディットテキストを取得(失敗しても構わないのでエラー処理なし)
		CNativeW cEditText;
		ApiWrap::Wnd_GetText( hwndCombo, cEditText );

		// コンボボックスのキャレット位置を取得
		DWORD dwSelStart = 0;
		DWORD dwSelEnd = 0;
		ApiWrap::Combo_GetEditSel( hwndCombo, dwSelStart, dwSelEnd );

		// アイテムテキストとエディットテキストが異なる、またはエディットが全選択でなかった場合
		if ( cItemText != cEditText
			|| 0 < dwSelStart
			|| dwSelEnd < (DWORD)cEditText.GetStringLength()
			)
		{
			// 履歴削除をスキップする
			return;
		}

		// コンボボックスのリストアイテム削除
		ApiWrap::Combo_DeleteString( hwndCombo, nIndex );

		// 履歴項目を削除
		int nRecentIndex = recent.FindItemByText( cItemText.GetStringPtr() );
		if( 0 <= nRecentIndex ){
			recent.DeleteItem(nRecentIndex);
		}
	}
}

//! コンボボックスのエディットの単語削除処理を行う
static int DeletePreviousWord(wchar_t* text, int length, int curPos, bool stopAtBothEnds)
{
	if (curPos == 0) {
		// カーソル位置が既に先頭なので何もしない
		return 0;
	}
	CLogicInt prevWordStartPos;
	CWordParse::SearchPrevWordPosition(text, CLogicInt(length), CLogicInt(curPos), &prevWordStartPos, stopAtBothEnds);
	assert(prevWordStartPos < curPos);
	// null文字ごと前方へ移動する
	std::copy(text + curPos, text + length + 1, text + prevWordStartPos);
	return prevWordStartPos;
}

LRESULT CALLBACK CDialog::SubEditProc(cxx::WindowMessage::Handle hwnd, UINT uMsg,
	cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam, UINT_PTR uIdSubclass, DWORD_PTR dwRefData)
{
	// SetComboBoxDeleter borrows this list until the edit control is destroyed.
	auto* const recent = std::bit_cast<CRecent*>(dwRefData);
	if (!recent) return ::DefSubclassProc(hwnd, uMsg, wParam, lParam);
	const auto hwndCombo = GetParent(hwnd);
	switch( uMsg ){
	case WM_KEYDOWN:
		if( wParam == VK_DELETE ){
			BOOL bShow = ApiWrap::Combo_GetDroppedState(hwndCombo);
			int nIndex = ApiWrap::Combo_GetCurSel(hwndCombo);
			if( bShow && 0 <= nIndex ){
				DeleteRecentItem(hwndCombo, nIndex, *recent);
			}
		}
		break;
	case WM_CHAR:
		// ASCII 削除文字。Ctrl + Backspace が入力された。
		if (wParam == 0x7f) {
			DWORD selStart = 0, selEnd = 0;
			ApiWrap::Combo_GetEditSel(hwndCombo, selStart, selEnd);
			if (selStart != selEnd) {
				// テキストが選択されているため、通常の削除動作を行う。
				// Edit に Backspace を流して処理してもらう。
				wParam = VK_BACK;
				break;
			}

			// 単語削除する
			const bool stopAtBothEnds = recent->GetShareData()->CommonSettings().m_sGeneral.m_bStopsBothEndsWhenSearchWord != FALSE;
			const int length = ::GetWindowTextLength(hwndCombo);
			if (length == INT_MAX || selStart > static_cast<DWORD>(length)) return 0;
			auto text = std::make_unique<wchar_t[]>(length + 1);
			if (::GetWindowText(hwndCombo, text.get(), length + 1) != length) return 0;

			const int pos = DeletePreviousWord(text.get(), length, static_cast<int>(selStart), stopAtBothEnds);

			::SetWindowText(hwndCombo, text.get());
			ApiWrap::Combo_SetEditSel(hwndCombo, pos, pos);
			return 0;
		}
		break;
	case WM_DESTROY:
		::RemoveWindowSubclass(hwnd, &SubEditProc, uIdSubclass);
		return 0;
	default:
		break;
	}
	return ::DefSubclassProc(hwnd, uMsg, wParam, lParam);
}

void CDialog::SetComboBoxDeleter(cxx::WindowMessage::Handle hwndCtl, CRecent& recent)
{
	if (!hwndCtl || (::GetWindowLongPtr(hwndCtl, GWL_STYLE) & 0b11) == CBS_DROPDOWNLIST)
		return;
	COMBOBOXINFO info = { sizeof(COMBOBOXINFO) };
	if (!::GetComboBoxInfo(hwndCtl, &info))
		return;
	::SetWindowSubclass(info.hwndItem, &SubEditProc, 0, std::bit_cast<DWORD_PTR>(&recent));
}
