/*!	@file
	@brief タブウィンドウ

	@author MIK
	@date 2003.5.30
	@date 2004.01.27 break漏れ対応。TCHAR化。タブ表示が崩れる(?)の対応。
*/
/*
	Copyright (C) 2003, MIK, KEITA
	Copyright (C) 2004, Moca, MIK, genta, Kazika
	Copyright (C) 2005, ryoji
	Copyright (C) 2006, ryoji, fon
	Copyright (C) 2007, ryoji
	Copyright (C) 2009, ryoji
	Copyright (C) 2012, Moca, syat, novice, uchi
	Copyright (C) 2013, Moca, Uchi, aroka, novice, syat, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "CTabWnd.h"
#include "cxx/ResourceHolder.hpp"
#include <sakura/foundation/CallbackBoundary.h>
#include "window/CEditWnd.h"
#include "window/DocumentTabActionLayout.h"
#include "_main/global.h"
#include "charset/charcode.h"
#include "env/CShareData.h"
#include "env/CSakuraEnvironment.h"
#include "uiparts/CGraphics.h"
#include "util/os.h" //WM_THEMECHANGED
#include "util/window.h"
#include "util/module.h"
#include "util/string_ex2.h"
#include "apiwrap/StdApi.h"
#include "apiwrap/CommonControl.h"
#include "apiwrap/DarkMode.h"
#include "theme/CThemeService.h"
#include "workbench/IconMetrics.h"
#include "workbench/icons/CodiconsActivityIcons.h"
#include "sakura_rc.h"
#include "config/system_constants.h"

// 2006.01.30 ryoji タブのサイズ／位置に関する定義
// 2009.10.01 ryoji 高DPI対応スケーリング
#define TAB_MARGIN_TOP		DpiScaleY(0)
#define TAB_MARGIN_LEFT		DpiScaleX(tabbar::CalculateDocumentTabControlLeftInset())

//#define TAB_FONT_HEIGHT		DpiPointsToPixels(9)
#define TAB_ITEM_HEIGHT		DpiScaleY(32)
#define TAB_WINDOW_HEIGHT	DpiScaleY(32)
#define BREADCRUMB_HEIGHT	DpiScaleY(22)


#define CX_SMICON			DpiScaleX(16)
#define CY_SMICON			DpiScaleY(16)


/*! ダークモード対応のボタン前景色を取得する
	@param[in] bHilighted	ハイライト状態か
*/
static COLORREF GetBtnTextColor( BOOL bHilighted )
{
	if( IsDarkModeActive() ){
		return DarkMode::getTextColor();
	}
	return ::GetSysColor( bHilighted ? COLOR_MENUTEXT : COLOR_BTNTEXT );
}

// 2006.02.01 ryoji タブ一覧メニュー用データ
namespace {
class TabMenuEntry final {
public:
	TabMenuEntry(cxx::WindowMessage::Handle window, int index, int image, const wchar_t* label)
		: m_window(window), m_index(index), m_image(image), m_label(label) {}

	[[nodiscard]] cxx::WindowMessage::Handle Window() const noexcept { return m_window; }
	[[nodiscard]] int Image() const noexcept { return m_image; }
	[[nodiscard]] const wchar_t* Label() const noexcept { return m_label.c_str(); }

	// Menu callbacks borrow the completed entry until TrackPopupMenu returns.
	// Owner-drawn items use dwItemData, never a string pointer to a structure.
	[[nodiscard]] bool Insert(HMENU menu, UINT position, bool ownerDraw)
	{
		MENUITEMINFOW info{};
		info.cbSize = sizeof(info);
		info.fMask = MIIM_ID | MIIM_FTYPE;
		info.wID = IDM_SELWINDOW + position;
		if (ownerDraw) {
			info.fMask |= MIIM_DATA;
			info.fType = MFT_OWNERDRAW;
			info.dwItemData = reinterpret_cast<ULONG_PTR>(this);
		} else {
			info.fMask |= MIIM_STRING;
			info.fType = MFT_STRING;
			info.dwTypeData = m_label.data();
		}
		return ::InsertMenuItemW(menu, position, TRUE, &info) != FALSE;
	}

	/*!	タブ一覧メニュー用データの std::sort コールバック処理
		@date 2006.02.01 ryoji 新規作成
	*/
	[[nodiscard]] bool operator<(const TabMenuEntry& other) const noexcept
	{
		// ここは文字列ソート（tcscmp）ではなく単語ソート（lstrcmp）を使用する
		// 文字列ソート: "XYZ" が "ABC" と "abc" との間に割って入る
		// 単語ソート: "ABC" と "abc" とは隣接し "XYZ" はそれらの後ろに入る（実際の辞書と同様な順序）
		const int order = ::lstrcmpW(Label(), other.Label());
		return order == 0 ? m_index < other.m_index : order < 0;
	}

private:
	cxx::WindowMessage::Handle m_window;
	int m_index;
	int m_image;
	std::wstring m_label;
};

[[nodiscard]] POINTS TabPoint(cxx::WindowMessage::Long data) noexcept
{
	return { static_cast<SHORT>(LOWORD(data)), static_cast<SHORT>(HIWORD(data)) };
}

constexpr UINT_PTR TabControlSubclassId = 1;
}

// Each control owns its position in the native subclass chain. Another frame
// can open or close tabs while we are handling a synchronous notification.
LRESULT CALLBACK CTabWnd::TabWndProc(cxx::WindowMessage::Handle control, UINT message, cxx::WindowMessage::Word word, cxx::WindowMessage::Long data,
	UINT_PTR subclassId, DWORD_PTR reference) noexcept
{
	auto* self = reinterpret_cast<CTabWnd*>(reference);
	if (message == WM_NCDESTROY) {
		::RemoveWindowSubclass(control, TabWndProc, subclassId);
		if (self && self->m_hwndTab == control) {
			self->m_tabHoverTimer.Stop();
			self->m_hwndTab = nullptr;
			self->ResetGesture();
		}
		return ::DefSubclassProc(control, message, word, data);
	}
	if (self && self->m_hwndTab == control) {
		if (message == WM_ERASEBKGND && IsDarkModeActive()) return 1L;
		if (message == WM_PAINT && IsDarkModeActive()) return self->PaintNativeTabFrame();
		const auto result = platform::foundation::CallbackBoundary::Invoke([&] {
			return self->TabWndDispatchEvent(message, word, data);
		}, [self]() noexcept -> LRESULT {
			self->BreakDrag();
			return 0L; // Never replay a partially handled gesture on the native control.
		});
		if (result == 0L) return result;
	}
	return ::DefSubclassProc(control, message, word, data);
}

LRESULT CTabWnd::TabWndDispatchEvent(UINT message, cxx::WindowMessage::Word word, cxx::WindowMessage::Long data)
{
	switch (message)
	{
	case WM_LBUTTONDOWN:
		return OnTabLButtonDown(TabPoint(data));
	case WM_LBUTTONUP:
		return OnTabLButtonUp(TabPoint(data));
	case WM_MOUSEMOVE:
		return OnTabMouseMove(word, TabPoint(data));
	case WM_TIMER:
		return OnTabTimer(word);
	case WM_CAPTURECHANGED:
		ResetGesture();
		return 0L;
	case WM_RBUTTONDOWN:
	case WM_MBUTTONDOWN:
		BreakDrag();
		return 0L;
	case WM_RBUTTONUP:
		return ExecTabCommand(F_CUSTMENU_BASE + CUSTMENU_INDEX_FOR_TABWND, TabPoint(data));
	case WM_MBUTTONUP:
		return ExecTabCommand(F_WINCLOSE, TabPoint(data));

	case WM_HSCROLL:
		::InvalidateRect( GetHwnd(), nullptr, FALSE );	// アクティブタブの位置が変わるのでトップバンドを更新する	// 2006.03.27 ryoji
		break;

	case WM_THEMECHANGED:
		m_bVisualStyle = ::IsVisualStyle();
		break;

	default:
		break;
	}

	return 1L;	//デフォルトのディスパッチにまわす
}

/*! タブ部 WM_LBUTTONDOWN 処理 */
LRESULT CTabWnd::OnTabLButtonDown( POINTS point )
{
	// ボタンが押された位置を確認する
	TCHITTESTINFO hitinfo;
	hitinfo.pt = { point.x, point.y };
	int nSrcTab = TabCtrl_HitTest( m_hwndTab, &hitinfo );
	if( 0 > nSrcTab )
		return 1L;

	// タブの閉じるボタン押下処理
	if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabClose ){
		// 閉じるボタンのチェック
		RECT rcItem;
		RECT rcClose;
		TabCtrl_GetItemRect(m_hwndTab, nSrcTab, &rcItem);
		GetTabCloseBtnRect(&rcItem, &rcClose, nSrcTab == TabCtrl_GetCurSel(m_hwndTab));
		if( ::PtInRect(&rcClose, hitinfo.pt) ){
			// 閉じるボタン上ならキャプチャ開始
			m_nTabCloseCapture = nSrcTab;
			::SetCapture( m_hwndTab );
			return 0L;
		}
	}
	if (HasEditorProjection()) {
		m_eDragState = DRAG_CHECK;
		m_nSrcTab = nSrcTab;
		::SetCapture(m_hwndTab);
		return 0L;
	}

	// マウスドラッグ開始処理
	m_eDragState = DRAG_CHECK;	// ドラッグのチェックを開始

	// ドラッグ元タブを記憶する
	m_nSrcTab = nSrcTab;
	::GetCursorPos( &m_ptSrcCursor );

	::SetCapture( m_hwndTab );

	return 0L;
}

/*! タブ部 WM_LBUTTONUP 処理 */
LRESULT CTabWnd::OnTabLButtonUp( POINTS point )
{
	TCHITTESTINFO	hitinfo;
	hitinfo.pt = { point.x, point.y };
	int nDstTab = TabCtrl_HitTest( m_hwndTab, &hitinfo );
	if (HasEditorProjection()) {
		const int capturedClose = m_nTabCloseCapture;
		if (capturedClose >= 0 && capturedClose == nDstTab) {
			RECT item{};
			RECT close{};
			if (TabCtrl_GetItemRect(m_hwndTab, capturedClose, &item)) {
				GetTabCloseBtnRect(&item, &close, capturedClose == TabCtrl_GetCurSel(m_hwndTab));
				if (::PtInRect(&close, hitinfo.pt)) {
					CompleteProjectedGesture(capturedClose, ProjectedAction::Close);
					return 0L;
				}
			}
		} else if (m_eDragState == DRAG_CHECK && m_nSrcTab == nDstTab) {
			CompleteProjectedGesture(nDstTab, ProjectedAction::Select);
			return 0L;
		}
		BreakDrag();
		return 0L;
	}
	int nSelfTab = FindTabIndexByHWND( GetParentHwnd() );

	// タブの閉じるボタン押下処理
	if( m_nTabCloseCapture >= 0 ){	// タブ内の閉じるボタンが押し下げられていた?
		// 元の閉じるボタンと同一の閉じるボタン上ならタブを閉じる
		RECT rcItem;
		RECT rcClose;
		TabCtrl_GetItemRect(m_hwndTab, m_nTabCloseCapture, &rcItem);
		GetTabCloseBtnRect(&rcItem, &rcClose, m_nTabCloseCapture == TabCtrl_GetCurSel(m_hwndTab));
		if( ::PtInRect(&rcClose, hitinfo.pt) ){
			ExecTabCommand( F_WINCLOSE, point );
		}
		// キャプチャ解除
		BreakDrag();
		return 0L;
	}

	// マウスドロップ処理
	switch( m_eDragState )
	{
	case DRAG_CHECK:
		if ( m_nSrcTab == nDstTab && m_nSrcTab != nSelfTab )
		{
			//指定のウインドウをアクティブに
			TCITEM	tcitem;
			tcitem.mask   = TCIF_PARAM;
			tcitem.lParam = 0;
			TabCtrl_GetItem( m_hwndTab, nDstTab, &tcitem );

			ShowHideWindow( cxx::WindowMessage::Sender(tcitem.lParam), TRUE );
		}
		break;

	case DRAG_DRAG:
		if ( 0 > nDstTab )	// タブの外でドロップ
		{
			// タブの分離処理
			if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWnd && !m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWndMultiWin ){
				cxx::WindowMessage::Handle hwndAncestor;
				POINT ptCursor;

				::GetCursorPos( &ptCursor );
				hwndAncestor = MyGetAncestor( ::WindowFromPoint( ptCursor ), GA_ROOT );
				if( hwndAncestor != GetParentHwnd() )	// 自画面の外でドロップ
				{
					// タブ移動
					TCITEM	tcitem;
					tcitem.mask   = TCIF_PARAM;
					tcitem.lParam = 0;
					TabCtrl_GetItem( m_hwndTab, m_nSrcTab, &tcitem );
					cxx::WindowMessage::Handle hwndSrc = cxx::WindowMessage::Sender(tcitem.lParam);
					cxx::WindowMessage::Handle hwndDst = IsSakuraMainWindow( hwndAncestor )? hwndAncestor: nullptr;

					SeparateGroup( hwndSrc, hwndDst, m_ptSrcCursor, ptCursor );
				}
			}
		}
		if ( m_bTabSwapped ) {
			// タブは移動済み。ほかのウィンドウのみ更新
			BroadcastRefreshToGroup();
		}
		break;

	default:
		break;
	}

	BreakDrag();	// 2006.01.28 ryoji ドラッグ状態を解除する(関数化)

	return 0L;
}

/*! タブ部 WM_MOUSEMOVE 処理 */
LRESULT CTabWnd::OnTabMouseMove(cxx::WindowMessage::Word modifiers, POINTS point)
{
	if (HasEditorProjection() && m_eDragState != DRAG_NONE) return 0L;
	TCHITTESTINFO	hitinfo;
	int i;
	int nTabCount = TabCtrl_GetItemCount(m_hwndTab);
	hitinfo.pt = { point.x, point.y };
	int nDstTab = TabCtrl_HitTest( m_hwndTab, &hitinfo );

	// 最後のタブより右の位置にドラッグした場合に最後のタブの位置にする
	if (nDstTab == -1 && nTabCount > 0 && static_cast<size_t>(nTabCount) < m_tabBorders.size()) {
		if (hitinfo.pt.x >= m_tabBorders[nTabCount - 1]) {
			RECT rc;
			GetClientRect(m_hwndTab, &rc);
			if (hitinfo.pt.y >= rc.top && hitinfo.pt.y < rc.bottom) {
				nDstTab = nTabCount - 1;
			}
		}
	}

	// 各タブの閉じるボタン描画用処理
	EDispTabClose bDispTabClose = m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabClose;
	if( bDispTabClose && ::GetCapture() != m_hwndTab ){
		int nTabHoverPrev = m_nTabHover;
		int nTabHoverCur = nDstTab;
		RECT rcPrev;
		RECT rcCur;
		RECT rcCurClose;
		TabCtrl_GetItemRect( m_hwndTab, nTabHoverPrev, &rcPrev );
		TabCtrl_GetItemRect( m_hwndTab, nTabHoverCur, &rcCur );
		GetTabCloseBtnRect(&rcCur, &rcCurClose, nTabHoverCur == TabCtrl_GetCurSel(m_hwndTab));

		m_nTabHover = nTabHoverCur;
		if( nTabHoverCur >= 0 ){	// カーソルがどれかタブ内にある
			if( nTabHoverPrev < 0 ){	// タブ外から入った
				if( !m_tabHoverTimer.Arm(m_hwndTab, 1, 200) ) m_nTabHover = -1;	// タイマー起動
			}

			// 閉じるボタンの自動表示
			if( bDispTabClose == DISPTABCLOSE_AUTO ){
				if( nTabHoverCur != nTabHoverPrev ){	// タブ外または別のタブから入った
					if( nTabHoverPrev >= 0 ){	// 別のタブから入った
						// 前回のタブを再描画する
						::InvalidateRect( m_hwndTab, &rcPrev, FALSE );
					}
					// このタブを再描画する
					::InvalidateRect( m_hwndTab, &rcCur, FALSE );
				}
			}

			// 閉じるボタン上のホバー状態を変える
			if( ::PtInRect(&rcCurClose, hitinfo.pt) ){	// 閉じるボタン上
				if( !m_bTabCloseHover || nTabHoverCur != nTabHoverPrev ){	// 以前はマウス下の閉じるボタンをハイライトしていなかった
					m_bTabCloseHover = true;
					if( nTabHoverCur != nTabHoverPrev ){
						// 前回のタブを再描画する
						::InvalidateRect( m_hwndTab, &rcPrev, FALSE );
					}
					// このタブを再描画する
					::InvalidateRect( m_hwndTab, &rcCur, FALSE );
				}
			}else{
				if( m_bTabCloseHover ){	// 閉じるボタンから出た
					// 前回、閉じるボタンをハイライトしていたタブを再描画する
					m_bTabCloseHover = false;
					::InvalidateRect( m_hwndTab, &rcPrev, FALSE );
				}
			}
		}else{	// カーソルがタブ外に出た
			m_tabHoverTimer.Stop();	// タイマー削除
			if( bDispTabClose == DISPTABCLOSE_AUTO || m_bTabCloseHover ){
				if( nTabHoverPrev >= 0 ){
					// 前回のタブを再描画する
					::InvalidateRect( m_hwndTab, &rcPrev, FALSE );
				}
			}
			m_bTabCloseHover = false;
		}
	}

	// マウスドラッグ中の処理
	switch( m_eDragState )
	{
	case DRAG_CHECK:
		// 元のタブから離れたらドラッグ開始
		if( m_nSrcTab == nDstTab )
			break;
		m_eDragState = DRAG_DRAG;
		m_hDefaultCursor = ::GetCursor();
		m_bTabSwapped = FALSE;

		// 現在のタブ境界位置を記憶する
		nTabCount = TabCtrl_GetItemCount(m_hwndTab);
		m_tabBorders.resize(static_cast<size_t>(nTabCount) + 1);
		for (i = 0 ; i < nTabCount; i++) {
			RECT rc;
			TabCtrl_GetItemRect(m_hwndTab, i, &rc);
			m_tabBorders[ i ] = rc.right;
		}
		m_tabBorders[ i ] = 0;		// 最後の要素は番兵
		ApiWrap::Tooltip_Activate( TabCtrl_GetToolTips( m_hwndTab ), FALSE );	// ツールチップ無効化
		// ここに来たらドラッグ開始なので break しないでそのまま DRAG_DRAG 処理に入る

	case DRAG_DRAG:
		// ドラッグ中のマウスカーソルを表示する
		LPCWSTR lpCursorName;
		lpCursorName = IDC_NO;	// 禁止カーソル
		if ( 0 <= nDstTab )	// タブの上にカーソルがある
		{
			lpCursorName = nullptr;	// 開始時カーソル指定

			// ドラッグ開始時のタブ位置で移動先タブを再計算
			for( nDstTab = 0; m_tabBorders[ nDstTab ] != 0; nDstTab++ ){
				if( hitinfo.pt.x < m_tabBorders[ nDstTab ] ){
					break;
				}
			}
			if (nDstTab >= nTabCount)
				nDstTab = nTabCount - 1;

			// ドラッグ中に即時移動
			if( m_nSrcTab != nDstTab )
			{
				// 微調整：移動先タブの左端が負座標なら移動しない
				// ※ タブが多数あって左スクロール可能になっているときには、タブバー左端のほうの僅かな隙間に１個手前のタブが密かに存在する。
				RECT rc;
				TabCtrl_GetItemRect( m_hwndTab, nDstTab, &rc );
				if ( rc.left > 0 )
				{
					// TABまとめる => 自分だけ更新して後でRefresh通知
					// TABまとめない場合は、Refresh通知をした方がいいがマウスキャプチャが終了するので、まとめると同じ動きにする
					ReorderTab( m_nSrcTab, nDstTab );
					Refresh( FALSE );
					if( m_nTabHover == m_nSrcTab ){
						m_nTabHover = nDstTab;	// 自動表示の閉じるボタンも一緒に移動する
					}
					m_nSrcTab = nDstTab;
					m_bTabSwapped = TRUE;
					::InvalidateRect( GetHwnd(), nullptr, FALSE );

					// 今回の WM_MOUSEMOVE が移動後のタブ上で発生したかのように偽装してマウスオーバーハイライトも移動する
					TabCtrl_GetItemRect(m_hwndTab, nDstTab, &rc);
					::DefSubclassProc(m_hwndTab, WM_MOUSEMOVE, modifiers, MAKELPARAM((rc.left + rc.right) / 2, point.y));
				}
			}
		}
		else
		{
			if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWnd && !m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWndMultiWin )
			{
				cxx::WindowMessage::Handle hwndAncestor;
				POINT ptCursor;

				::GetCursorPos( &ptCursor );
				hwndAncestor = MyGetAncestor( ::WindowFromPoint( ptCursor ), GA_ROOT );
				if( hwndAncestor != GetParentHwnd() )	// 自画面の外にカーソルがある
				{
					if( IsSakuraMainWindow( hwndAncestor ) )
						lpCursorName = MAKEINTRESOURCE(IDC_CURSOR_TAB_JOIN);	// 結合カーソル
					else
						lpCursorName = MAKEINTRESOURCE(IDC_CURSOR_TAB_SEPARATE);	// 分離カーソル
				}
			}
		}
		if( lpCursorName )
		{
			const auto hInstance = (lpCursorName == IDC_NO)? nullptr: ::GetModuleHandle( nullptr );
			::SetCursor( ::LoadCursor( hInstance, lpCursorName ) );
		}
		else
		{
			::SetCursor( m_hDefaultCursor );
		}
		break;

	default:
		return 1L;
	}

	return 0L;
}

/*! タブ部 WM_TIMER 処理 */
LRESULT CTabWnd::OnTabTimer(UINT_PTR timerId)
{
	if( m_tabHoverTimer.Matches(timerId) )
	{
		// カーソルがタブ外にある場合にも WM_MOUSEMOVE を送る
		TCHITTESTINFO	hitinfo;
		::GetCursorPos( &hitinfo.pt );
		::ScreenToClient( m_hwndTab, &hitinfo.pt );
		int nDstTab = TabCtrl_HitTest( m_hwndTab, &hitinfo );
		if( nDstTab < 0 )
			::SendMessageAny( m_hwndTab, WM_MOUSEMOVE, 0, MAKELONG( hitinfo.pt.x, hitinfo.pt.y ) );
	}

	return 0L;
}

void CTabWnd::ResetGesture() noexcept
{
	const bool wasDragging = m_eDragState == DRAG_DRAG;
	m_eDragState = DRAG_NONE;
	m_nSrcTab = -1;
	m_nTabCloseCapture = -1;
	m_tabBorders.clear();
	if (wasDragging && m_hwndTab)
		ApiWrap::Tooltip_Activate(TabCtrl_GetToolTips(m_hwndTab), TRUE);
}

void CTabWnd::BreakDrag() noexcept
{
	// WM_CAPTURECHANGED is synchronous. Publish the terminal state first.
	ResetGesture();
	if (m_hwndTab && ::GetCapture() == m_hwndTab) ::ReleaseCapture();
}

void CTabWnd::CompleteProjectedGesture(int index, ProjectedAction action) noexcept
{
	// ReleaseCapture and the action can each replace the entire projection.
	// Pair the identity with its handler before either reentrant call.
	const auto control = m_hwndTab;
	std::string input;
	std::function<void(std::string_view)> deliver;
	const bool ready = index >= 0 && static_cast<std::size_t>(index) < m_editorProjection.size()
		&& platform::foundation::CallbackBoundary::Try([&] {
			input = m_editorProjection[index].inputId;
			deliver = action == ProjectedAction::Select ? m_selectProjectedEditor : m_closeProjectedEditor;
		});
	BreakDrag();
	if (ready && deliver && platform::foundation::CallbackBoundary::Try([&] { deliver(input); })) return;

	// Failure is terminal, including a throwing callback copy. Repaint the last
	// committed projection without falling through to the native close command.
	if (control && ::IsWindow(control)) ::InvalidateRect(control, nullptr, FALSE);
}

/*! @brief タブ順序変更処理

	@param[in] nSrcTab 移動するタブのインデックス
	@param[in] nDstTab 移動先タブのインデックス

	@date 2005.09.01 ryoji 新規作成
	@date 2007.07.07 genta ウィンドウリスト操作部をCShareData::ReorderTab()へ
	@date 2010.07.11 Moca ブロードキャスト部分を分離
*/
BOOL CTabWnd::ReorderTab( int nSrcTab, int nDstTab )
{
	TCITEM		tcitem;
	cxx::WindowMessage::Handle		hwndSrc;	// 移動元ウィンドウ
	cxx::WindowMessage::Handle		hwndDst;	// 移動先ウィンドウ

	if( 0 > nSrcTab || 0 > nDstTab || nSrcTab == nDstTab )
		return FALSE;

	// 移動元タブ、移動先タブのウィンドウを取得する
	tcitem.mask   = TCIF_PARAM;
	tcitem.lParam = 0;
	TabCtrl_GetItem( m_hwndTab, nSrcTab, &tcitem );
	hwndSrc = cxx::WindowMessage::Sender(tcitem.lParam);

	tcitem.mask   = TCIF_PARAM;
	tcitem.lParam = 0;
	TabCtrl_GetItem( m_hwndTab, nDstTab, &tcitem );
	hwndDst = cxx::WindowMessage::Sender(tcitem.lParam);

	//	2007.07.07 genta CShareData::ReorderTabとして独立
	if( ! CAppNodeManager::getInstance()->ReorderTab( hwndSrc, hwndDst ) ){
		return FALSE;
	}
	return TRUE;
}

void CTabWnd::BroadcastRefreshToGroup()
{
	// 再表示メッセージをブロードキャストする。
	int nGroup = CAppNodeGroupHandle( GetParentHwnd() );
	CAppNodeGroupHandle(nGroup).PostMessageToAllEditors(
		MYWM_TAB_WINDOW_NOTIFY,
		cxx::WindowMessage::ToWord(TWNT_REFRESH),
		FALSE,
		GetParentHwnd()
	);
}

/** タブ分離処理

	アクティブなウィンドウ（先頭ウィンドウ）がアクティブを維持するように分離する
	※なるべく非アクティブにならないように分離し、非アクティブになってしまったら強制的に戻す

	@date 2007.06.20 ryoji 新規作成
	@date 2007.11.30 ryoji 強制的なアクティブ化戻しを追加して最大化時のタブ分離の封印を解除
*/
BOOL CTabWnd::SeparateGroup( cxx::WindowMessage::Handle hwndSrc, cxx::WindowMessage::Handle hwndDst, POINT ptDrag, POINT ptDrop )
{
	cxx::WindowMessage::Handle hWnd = GetParentHwnd();
	EditNode* pTopEditNode = CAppNodeGroupHandle(0).GetEditNodeAt(0);
	if( pTopEditNode == nullptr )
		return FALSE;
	if( hWnd != pTopEditNode->GetHwnd() || hWnd != ::GetForegroundWindow() )
		return FALSE;
	if(	hWnd != EditNode::GetSafeHwnd(CAppNodeGroupHandle(hwndSrc).GetTopEditNode()) )
		return FALSE;
	if( hwndDst != nullptr && hwndDst != EditNode::GetSafeHwnd(CAppNodeGroupHandle(hwndDst).GetTopEditNode()) )
		return FALSE;
	if( hwndSrc == hwndDst )
		return TRUE;

	EditNode* pSrcEditNode = CAppNodeManager::getInstance()->GetEditNode( hwndSrc );
	if (!pSrcEditNode) return FALSE;
	EditNode* pDstEditNode = CAppNodeManager::getInstance()->GetEditNode( hwndDst );
	int showCmdRestore = pDstEditNode? pDstEditNode->RestoreCommand(): SW_SHOWNA;

	// グループ変更するウィンドウが先頭ウィンドウなら次のウィンドウを可視にする（手前には出さない）
	// そうでなければ新規グループになる場合に別ウィンドウよりは手前に表示されるよう不可視のまま先頭ウィンドウのすぐ後ろにもってきておく
	cxx::WindowMessage::Handle hwndTop = EditNode::GetSafeHwnd(CAppNodeGroupHandle(hwndSrc).GetTopEditNode());
	bool bSrcIsTop = ( hwndSrc == hwndTop );
	if( bSrcIsTop )
	{
		EditNode* pNextEditNode = CAppNodeGroupHandle(pSrcEditNode->GroupId()).GetEditNodeAt( 1 );
		if( pNextEditNode != nullptr )
		{
			DWORD_PTR dwResult;
			::SendMessageTimeout( pNextEditNode->GetHwnd(), MYWM_TAB_WINDOW_NOTIFY, TWNT_WNDPL_ADJUST, 0,
									SMTO_ABORTIFHUNG | SMTO_BLOCK, 10000, &dwResult );
		}
	}
	else if( pDstEditNode == nullptr )
	{
		::SetWindowPos( hwndSrc, hwndTop, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE );
	}

	//	2007.07.07 genta 内部的なグループ移動の操作をCShareDataへ移動
	int notifygroups[2];
	hwndDst = CAppNodeManager::getInstance()->SeparateGroup( hwndSrc, hwndDst, bSrcIsTop, notifygroups );

	WINDOWPLACEMENT wp;
	RECT rcDstWork;
	GetMonitorWorkRect( ptDrop, &rcDstWork );
	wp.length = sizeof(wp);
	if( hwndDst == nullptr )
	{	// 新規グループのウィンドウ処理
		// ウィンドウを移動先に表示する
		::GetWindowPlacement( hwndTop, &wp );
		if( wp.showCmd != SW_SHOWMAXIMIZED )
		{
			// 移動元の先頭ウィンドウのサイズで画面内を相対移動する
			wp.rcNormalPosition.left += (ptDrop.x - ptDrag.x);
			wp.rcNormalPosition.right += (ptDrop.x - ptDrag.x);
			wp.rcNormalPosition.top += (ptDrop.y - ptDrag.y);
			wp.rcNormalPosition.bottom += (ptDrop.y - ptDrag.y);

			// 上端がモニタ画面から出てしまわないように位置調整
			if( wp.rcNormalPosition.top < rcDstWork.top )
			{
				wp.rcNormalPosition.bottom += ( rcDstWork.top - wp.rcNormalPosition.top );
				wp.rcNormalPosition.top = rcDstWork.top;
			}
		}
		else
		{
			// 移動先モニタに最大表示する
			// （元に戻すサイズはモニタが異なる場合もモニタ内相対位置を維持するように移動しておく）
			RECT rcSrcWork;
			GetMonitorWorkRect( ptDrag, &rcSrcWork );
			wp.rcNormalPosition.left += (rcDstWork.left - rcSrcWork.left);
			wp.rcNormalPosition.right += (rcDstWork.left - rcSrcWork.left);
			wp.rcNormalPosition.top += (rcDstWork.top - rcSrcWork.top);
			wp.rcNormalPosition.bottom += (rcDstWork.top - rcSrcWork.top);

			// 元に戻すサイズがモニタ画面から出てしまわないように位置調整
			if( wp.rcNormalPosition.right > rcDstWork.right )
			{
				wp.rcNormalPosition.left -= (wp.rcNormalPosition.right - rcDstWork.right);
				wp.rcNormalPosition.right -= (wp.rcNormalPosition.right - rcDstWork.right);
			}
			if( wp.rcNormalPosition.bottom > rcDstWork.bottom )
			{
				wp.rcNormalPosition.top -= (wp.rcNormalPosition.bottom - rcDstWork.bottom);
				wp.rcNormalPosition.bottom -= (wp.rcNormalPosition.bottom - rcDstWork.bottom);
			}
			if( wp.rcNormalPosition.left < rcDstWork.left )
			{
				wp.rcNormalPosition.right += (rcDstWork.left - wp.rcNormalPosition.left);
				wp.rcNormalPosition.left += (rcDstWork.left - wp.rcNormalPosition.left);
			}
			if( wp.rcNormalPosition.top < rcDstWork.top )
			{
				wp.rcNormalPosition.bottom += (rcDstWork.top - wp.rcNormalPosition.top);
				wp.rcNormalPosition.top += (rcDstWork.top - wp.rcNormalPosition.top);
			}
		}

		SetCarmWindowPlacement( hwndSrc, &wp );
	}
	else
	{	// 既存グループのウィンドウ処理
		// 移動先の WS_EX_TOPMOST 状態を引き継ぐ
		if( bSrcIsTop )
		{	// 先頭ウィンドウの既存グループへの移動
			// 移動先の WS_EX_TOPMOST 状態を引き継ぐ
			cxx::WindowMessage::Handle hWndInsertAfter = (::GetWindowLongPtr( hwndDst, GWL_EXSTYLE ) & WS_EX_TOPMOST)? HWND_TOPMOST: HWND_NOTOPMOST;
			::SetWindowPos( hwndSrc, hWndInsertAfter, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE );

			// ウィンドウを移動先に表示する
			::GetWindowPlacement( hwndDst, &wp );
			if( wp.showCmd == SW_SHOWMINIMIZED )
				wp.showCmd = showCmdRestore;
			SetCarmWindowPlacement( hwndSrc, &wp );
			::ShowWindow( hwndDst, SW_HIDE );	// 移動先の以前の先頭ウィンドウを消す
		}
	}

	// 再表示メッセージをブロードキャストする。
	//	2007.07.07 genta 2回ループに
	for( int group = 0; group < int(std::size(notifygroups)); group++ ){
		CAppNodeGroupHandle(notifygroups[group]).PostMessageToAllEditors(
			MYWM_TAB_WINDOW_NOTIFY,
			cxx::WindowMessage::ToWord(TWNT_REFRESH),
			cxx::WindowMessage::ToLong(bSrcIsTop),
			nullptr
		);
	}

	// 内部的な先頭ウィンドウが変化していたら元の先頭ウィンドウを先頭に戻す。
	// Note. 非アクティブウィンドウに対して次の操作を行った場合、画面が手前には出ない場合でも
	// アクティブ化は発生して内部管理のウィンドウ順序が変化してしまっている。
	// （内部管理のウィンドウ順序は各操作に同期して変化する）
	//   ・SW_SHOWMAXIMIZED操作
	//   ・元に戻すサイズが最大化のウィンドウに対するSW_SHOWNOACTIVATE操作
	// Windowsのアクティブウィンドウはスレッド単位に管理されるので複数のウィンドウがアクティブになっている場合がある。
	pTopEditNode = CAppNodeGroupHandle(0).GetEditNodeAt(0);	// 全体の先頭ウィンドウ情報を取得
	cxx::WindowMessage::Handle hwndLastTop = pTopEditNode? pTopEditNode->GetHwnd(): nullptr;
	if( hwndLastTop != hwndTop )
	{
		cxx::WindowMessage::Handle hwndFore = ::GetForegroundWindow();
		if( hwndFore == hwndTop )
		{	// 元の先頭ウィンドウが手前なのに最後にアクティブ化されたのが別ウィンドウになっている
			// 内部的な先頭ウィンドウを手前に出して状態整合（元の先頭ウィンドウは一旦非アクティブにする）
			SetForegroundWindow( hwndLastTop );
			hwndFore = ::GetForegroundWindow();
		}

		// 元の先頭ウィンドウ（自分）を手前に出す
		DWORD dwTidFore = ::GetWindowThreadProcessId( hwndFore, nullptr );
		DWORD dwTidTop = ::GetWindowThreadProcessId( hwndTop, nullptr );
		::AttachThreadInput( dwTidTop, dwTidFore, TRUE );
		SetForegroundWindow( hwndTop );
		::AttachThreadInput( dwTidTop, dwTidFore, FALSE );

		// WinXP Visual Styleでは上の操作で hwndLastTop が非アクティブ化しても
		// タイトルバー色だけアクティブのままということがあるかもしれない
	}

	return TRUE;
}

/*! タブ部 コマンド実行処理
	@date 2006.01.28 ryoji 新規作成
*/
LRESULT CTabWnd::ExecTabCommand( int nId, POINTS pts )
{
	// マウス位置(pt)のタブを取得する
	TCHITTESTINFO	hitinfo;
	hitinfo.pt.x = pts.x;
	hitinfo.pt.y = pts.y;
	int nTab = TabCtrl_HitTest( m_hwndTab, &hitinfo );
	if( nTab < 0 )
		return 1L;
	if (HasEditorProjection()) {
		if (nId != F_WINCLOSE || nTab >= static_cast<int>(m_editorProjection.size())) return 1L;
		CompleteProjectedGesture(nTab, ProjectedAction::Close);
		return 0L;
	}

	// 対象ウィンドウを取得する
	TCITEM	tcitem;
	tcitem.mask   = TCIF_PARAM;
	tcitem.lParam = 0;
	if( !TabCtrl_GetItem( m_hwndTab, nTab, &tcitem ) )
		return 1L;
	cxx::WindowMessage::Handle hWnd = cxx::WindowMessage::Sender(tcitem.lParam);

	// 対象ウインドウをアクティブにする。
	ShowHideWindow( hWnd, TRUE );

	// コマンドを対象ウインドウに送る。
	::PostMessageCmd( hWnd, WM_COMMAND, MAKEWPARAM( nId, 0 ), 0 );

	return 0L;
}

CTabWnd::CTabWnd(CEditWnd& owner)
	: CWnd(L"::CTabWnd")
	, m_owner(owner)
{
	// The parent is still being constructed. Access it only after Open.
}

CTabWnd::~CTabWnd()
{
	Close();
}

/* ウィンドウ オープン */
cxx::WindowMessage::Handle CTabWnd::Open( HINSTANCE hInstance, cxx::WindowMessage::Handle hwndParent )
{
	if (GetHwnd()) return GetHwnd();
	LPCWSTR pszClassName = L"CTabWnd";

	/* 初期化 */
	m_hwndTab    = nullptr;
	m_hFont      = nullptr;
	m_hwndToolTip = nullptr;
	m_bVisualStyle = ::IsVisualStyle();	// 2007.04.01 ryoji
	m_eDragState = DRAG_NONE;	//	2005.09.29 ryoji
	m_bHovering = FALSE;			// 2006.02.01 ryoji
	m_bMarkdownPreviewBtnHilighted = FALSE;
	m_bListBtnHilighted = FALSE;	// 2006.02.01 ryoji
	m_bCloseBtnHilighted = FALSE;	// 2006.10.21 ryoji
	m_eCaptureSrc = CAPT_NONE;	// 2006.11.30 ryoji
	m_eTabPosition = TabPosition_None;

	/* ウィンドウクラス作成 */
	RegisterWC(
		hInstance,
		nullptr,								// Handle to the class icon.
		nullptr,								//Handle to a small icon
		::LoadCursor( nullptr, IDC_ARROW ),	// Handle to the class cursor.
		// 2006.01.30 ryoji 背景は WM_PAINT で描画するほうがちらつかない（と思う）
		//(HBRUSH)(COLOR_3DFACE + 1),			// Handle to the class background brush.
		nullptr,								// Handle to the class background brush.
		nullptr,								// Pointer to a null-terminated character string that specifies the resource name of the class menu, as the name appears in the resource file.
		pszClassName						// Pointer to a null-terminated string or is an atom.
	);

	RECT rcParent;
	::GetWindowRect( hwndParent, &rcParent );
	const auto initialActions = tabbar::CalculateDocumentTabActionLayout(
		0, 0, rcParent.right - rcParent.left, TAB_WINDOW_HEIGHT, ::GetDpiForWindow(hwndParent),
		IsMarkdownPreviewActionAvailable(), IsCloseAllActionAvailable());
	const int initialActionMargin = initialActions.reservedRight;
	const int initialTabWidth = (std::max)(0,
		static_cast<int>(rcParent.right - rcParent.left - TAB_MARGIN_LEFT) - initialActionMargin);

	/* 基底クラスメンバ呼び出し */
	CWnd::Create(
		hwndParent,
		0,									// extended window style
		pszClassName,						// Pointer to a null-terminated string or is an atom.
		pszClassName,						// pointer to window name
		WS_CHILD | WS_CLIPCHILDREN/* | WS_VISIBLE*/,	// window style	// 2007.03.08 ryoji WS_VISIBLE 除去
		// 2006.01.30 ryoji 初期配置見直し
		// ※タブ非表示 -> 表示切替で編集ウィンドウにゴミが表示されることがあるので初期幅はゼロに
		CW_USEDEFAULT,						// horizontal position of window
		0,									// vertical position of window
		rcParent.right - rcParent.left,		// window width
		TAB_WINDOW_HEIGHT,					// window height
		nullptr								// handle to menu, or child-window identifier
	);

	if (!GetHwnd()) return nullptr;

	//タブウインドウを作成する。
	m_hwndTab = ::CreateWindow(
		WC_TABCONTROL,
		L"",
		//	2004.05.22 MIK 消えるTAB対策でWS_CLIPSIBLINGS追加
		// 2007.12.06 ryoji TCS_TOOLTIPS追加（タブ用のツールチップはタブに作らせる）
		WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | TCS_TOOLTIPS,
		// 2006.01.30 ryoji 初期配置見直し
		TAB_MARGIN_LEFT,
		TAB_MARGIN_TOP,
		initialTabWidth,
		TAB_WINDOW_HEIGHT,
		GetHwnd(),
		(HMENU)nullptr,
		GetAppInstance(),
		(LPVOID)nullptr
		);
	if (!m_hwndTab || !::SetWindowSubclass(m_hwndTab, TabWndProc, TabControlSubclassId,
		reinterpret_cast<DWORD_PTR>(this))) {
		Close();
		return nullptr;
	}
	{
		//スタイルを変更する。
		UINT lngStyle;
		lngStyle = (UINT)::GetWindowLongPtr( m_hwndTab, GWL_STYLE );
		//	Feb. 14, 2004 MIK マルチライン化の変更混入戻し
		lngStyle &= ~(TCS_BUTTONS | TCS_MULTILINE);
		if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bTabMultiLine ){
			lngStyle |= TCS_MULTILINE;
		}else{
			lngStyle |= TCS_SINGLELINE;
		}
		m_bMultiLine = m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bTabMultiLine;
		lngStyle |= TCS_TABS | TCS_FOCUSNEVER | TCS_FIXEDWIDTH | TCS_FORCELABELLEFT;	// 2006.01.28 ryoji
		//lngStyle &= ~(TCS_BUTTONS | TCS_SINGLELINE);	//2004.01.31
		//lngStyle |= TCS_TABS | TCS_MULTILINE;
		::SetWindowLongPtr( m_hwndTab, GWL_STYLE, lngStyle );
		TabCtrl_SetItemSize( m_hwndTab, DpiScaleX(m_owner.GetShareData()->CommonSettings().m_sTabBar.m_nTabMaxWidth), TAB_ITEM_HEIGHT );	// 2006.01.28 ryoji

		// タブのツールチップスタイルを変更する	// 2007.12.06 ryoji
		cxx::WindowMessage::Handle hwndToolTips;
		hwndToolTips = TabCtrl_GetToolTips( m_hwndTab );
		lngStyle = (UINT)::GetWindowLongPtr( hwndToolTips, GWL_STYLE );
		lngStyle |= TTS_ALWAYSTIP | TTS_NOPREFIX;	// 従来通りTTS_ALWAYSTIPにしておく
		::SetWindowLongPtr( hwndToolTips, GWL_STYLE, lngStyle );

		/* 表示用フォント */
		/* LOGFONTの初期化 */
		m_lf = m_owner.GetShareData()->CommonSettings().m_sTabBar.m_lf;
		m_hFont = ::CreateFontIndirect( &m_lf );
		/* フォント変更 */
		::SendMessageAny( m_hwndTab, WM_SETFONT, cxx::WindowMessage::ToWord(m_hFont), MAKELPARAM(TRUE, 0) );

		//ツールチップを作成する。（タブではなく「閉じる」などのボタン用）
		//	2005.08.11 ryoji 「重ねて表示」のZ-orderがおかしくなるのでTOPMOST指定を解除
		m_hwndToolTip = ::CreateWindowEx(
			0,
			TOOLTIPS_CLASS,
			nullptr,
			WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
			CW_USEDEFAULT,
			CW_USEDEFAULT,
			CW_USEDEFAULT,
			CW_USEDEFAULT,
			GetHwnd(), //m_hwndTab,
			nullptr,
			GetAppInstance(),
			nullptr
			);

		// ツールチップをマルチライン可能にする（SHRT_MAX: Win95でINT_MAXだと表示されない）	// 2007.03.03 ryoji
		ApiWrap::Tooltip_SetMaxTipWidth( m_hwndToolTip, SHRT_MAX );

		// ボタン用ツールチップにダークモードを適用する
		DarkMode::setDarkTooltips( m_hwndToolTip, static_cast<int>(DarkMode::ToolTipsType::tooltip) );

		// タブバーにツールチップを追加する
		TOOLINFO	ti;
		ti.cbSize      = CCSIZEOF_STRUCT(TOOLINFO, lpszText);
		ti.uFlags      = TTF_SUBCLASS | TTF_IDISHWND;	// TTF_IDISHWND: uId は HWND で rect は無視（HWND 全体）
		ti.hwnd        = GetHwnd();
		ti.hinst       = GetAppInstance();
		ti.uId         = (UINT_PTR)GetHwnd();
		ti.lpszText    = nullptr;
		ti.rect.left   = 0;
		ti.rect.top    = 0;
		ti.rect.right  = 0;
		ti.rect.bottom = 0;
		ApiWrap::Tooltip_AddTool( m_hwndToolTip, &ti );

		// 2006.02.22 ryoji イメージリストを初期化する
		InitImageList();

		Refresh();	// タブ非表示から表示に切り替わったときに各ウィンドウの情報をタブ登録する必要がある

		LayoutTab();
	}

	return GetHwnd();
}

void CTabWnd::UpdateStyle()
{
	if( m_bMultiLine != m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bTabMultiLine ){
		m_bMultiLine = m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bTabMultiLine;
		UINT lngStyle = (UINT)::GetWindowLongPtr( m_hwndTab, GWL_STYLE );
		if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bTabMultiLine ){
			lngStyle |= TCS_MULTILINE;
		}else{
			lngStyle &= ~TCS_MULTILINE;
		}
		::SetWindowLongPtr( m_hwndTab, GWL_STYLE, lngStyle );
	}
}

/*! ダークモード切替時のテーマ更新 */
void CTabWnd::UpdateTheme()
{
	// ボタン用ツールチップのテーマを更新する
	if( m_hwndToolTip ){
		DarkMode::setDarkTooltips( m_hwndToolTip, static_cast<int>(DarkMode::ToolTipsType::tooltip) );
	}
	// 再描画（背景・ボタン等の色を更新する）
	::InvalidateRect( GetHwnd(), nullptr, FALSE );
	if (m_hwndTab) {
		::InvalidateRect(m_hwndTab, nullptr, FALSE);
	}
}

void CTabWnd::RefreshDocumentActionState()
{
	if (GetHwnd() == nullptr || m_hwndTab == nullptr) return;
	LayoutTab();
	::InvalidateRect(GetHwnd(), nullptr, FALSE);
	::InvalidateRect(m_hwndTab, nullptr, FALSE);
}

/* ウィンドウ クローズ */
void CTabWnd::Close( void )
{
	BreakDrag();
	m_editorProjection.clear();
	m_editorProjectionActive.reset();
	m_projectedDirtyInput.clear();
	m_selectProjectedEditor = {};
	m_closeProjectedEditor = {};
	if( GetHwnd() )
	{
		if( m_hwndToolTip )
		{
			::DestroyWindow( m_hwndToolTip );
			m_hwndToolTip = nullptr;
		}

		this->DestroyWindow();
	}
}

//WM_SIZE処理
LRESULT CTabWnd::OnSize( [[maybe_unused]] cxx::WindowMessage::Handle hwnd, [[maybe_unused]] UINT uMsg, [[maybe_unused]] cxx::WindowMessage::Word wParam, [[maybe_unused]] cxx::WindowMessage::Long lParam )
{
	if( nullptr == GetHwnd() || nullptr == m_hwndTab ) return 0L;

	LayoutTab();	// 2006.01.28 ryoji タブのレイアウト調整処理

	::InvalidateRect( GetHwnd(), nullptr, FALSE );	//	2006.02.01 ryoji
	if( m_hwndSizeBox ) ::InvalidateRect( m_hwndSizeBox, nullptr, FALSE );
	::InvalidateRect( m_hwndTab, nullptr, FALSE );

	return 0L;
}

//WM_DSESTROY処理
LRESULT CTabWnd::OnDestroy( cxx::WindowMessage::Handle hwnd, [[maybe_unused]] UINT uMsg, [[maybe_unused]] cxx::WindowMessage::Word wParam, [[maybe_unused]] cxx::WindowMessage::Long lParam )
{
	(void)hwnd; // The timers retain the handles used at registration.
	m_tabHoverTimer.Stop();
	BreakDrag();
	m_tabBackBuffer.Reset();
	//タブコントロールを削除
	if( m_hwndTab )
	{
		::RemoveWindowSubclass(m_hwndTab, TabWndProc, TabControlSubclassId);
		::DestroyWindow( m_hwndTab );
		m_hwndTab = nullptr;
	}

	//表示用フォント
	if( m_hFont )
	{
		::DeleteObject( m_hFont );
		m_hFont = nullptr;
	}

	// 2006.01.28 ryoji イメージリストを削除
	if( nullptr != m_hIml )
	{
		ImageList_Destroy( m_hIml );
		m_hIml = nullptr;
	}

	m_barHoverTimer.Stop();	//	2006.02.01 ryoji

	DetachWindow();

	return 0L;
}
 
/*! WM_LBUTTONDBLCLK処理
	@date 2006.03.26 ryoji 新規作成
*/
LRESULT CTabWnd::OnLButtonDblClk( [[maybe_unused]] cxx::WindowMessage::Handle hwnd, [[maybe_unused]] UINT uMsg, [[maybe_unused]] cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam )
{
	RECT client{};
	RECT preview{};
	RECT list{};
	RECT close{};
	::GetClientRect(GetHwnd(), &client);
	GetDocumentActionRects(client, &preview, &list, &close, nullptr);
	const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
	if (m_nBreadcrumbHeight > 0 && point.y >= client.bottom - m_nBreadcrumbHeight) return 0L;
	if (::PtInRect(&preview, point) || ::PtInRect(&list, point) || ::PtInRect(&close, point)) {
		return 0L;
	}
	// 新規作成コマンドを実行する
	::SendMessageCmd( GetParentHwnd(), WM_COMMAND, MAKEWPARAM( F_FILENEW, 0 ), 0 );
	return 0L;
}

/*!	WM_CAPTURECHANGED処理
	@date 2006.11.30 ryoji 新規作成
*/
LRESULT CTabWnd::OnCaptureChanged( [[maybe_unused]] cxx::WindowMessage::Handle hwnd, [[maybe_unused]] UINT uMsg, [[maybe_unused]] cxx::WindowMessage::Word wParam, [[maybe_unused]] cxx::WindowMessage::Long lParam )
{
	if( m_eCaptureSrc != CAPT_NONE ) {
		if (m_eCaptureSrc == CAPT_MARKDOWN_PREVIEW && GetHwnd() != nullptr) {
			RECT client{};
			RECT button{};
			POINT cursor{};
			::GetClientRect(GetHwnd(), &client);
			GetMarkdownPreviewBtnRect(&client, &button);
			::GetCursorPos(&cursor);
			::ScreenToClient(GetHwnd(), &cursor);
			m_bMarkdownPreviewBtnHilighted = ::PtInRect(&button, cursor);
			::InvalidateRect(GetHwnd(), &button, FALSE);
		}
		m_eCaptureSrc = CAPT_NONE;
	}

	return 0L;
}

/*!	WM_LBUTTONDOWN処理
	@date 2006.02.01 ryoji 新規作成
	@date 2006.11.30 ryoji タブ一覧ボタンクリック関数を廃止して処理取り込み
	                       閉じるボタン上ならキャプチャ開始
*/
LRESULT CTabWnd::OnLButtonDown( [[maybe_unused]] cxx::WindowMessage::Handle hwnd, [[maybe_unused]] UINT uMsg, [[maybe_unused]] cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam )
{
	POINT pt;
	RECT rc;
	RECT rcBtn;

	pt.x = LOWORD(lParam);
	pt.y = HIWORD(lParam);
	::GetClientRect( GetHwnd(), &rc );

	// Markdownプレビューボタンは押下から解放までをキャプチャして誤操作を防ぐ。
	GetMarkdownPreviewBtnRect(&rc, &rcBtn);
	if( ::PtInRect( &rcBtn, pt ) )
	{
		m_eCaptureSrc = CAPT_MARKDOWN_PREVIEW;
		m_bMarkdownPreviewBtnHilighted = TRUE;
		::SetCapture(GetHwnd());
		::InvalidateRect(GetHwnd(), &rcBtn, FALSE);
	}
	else
	{
		// タブ一覧ボタン上ならタブ一覧メニュー（タブ名）を表示する
		GetListBtnRect( &rc, &rcBtn );
		if( ::PtInRect( &rcBtn, pt ) )
		{
			pt.x = rcBtn.left;
			pt.y = rcBtn.bottom;
			::ClientToScreen( GetHwnd(), &pt );
			TabListMenu( pt, FALSE, FALSE, FALSE );	// タブ一覧メニュー（タブ名）
		}
		else
		{
			// 閉じるボタン上ならキャプチャ開始
			GetCloseBtnRect( &rc, &rcBtn );
			if( ::PtInRect( &rcBtn, pt ) )
			{
				m_eCaptureSrc = CAPT_CLOSE;	// キャプチャ元は閉じるボタン
				::SetCapture( GetHwnd() );
			}
		}
	}

	return 0L;
}

/*!	WM_LBUTTONUP処理
	@date 2006.11.30 ryoji 新規作成
*/
LRESULT CTabWnd::OnLButtonUp( [[maybe_unused]] cxx::WindowMessage::Handle hwnd, [[maybe_unused]] UINT uMsg, [[maybe_unused]] cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam )
{
	POINT pt;
	RECT rc;
	RECT rcBtn;

	pt.x = LOWORD(lParam);
	pt.y = HIWORD(lParam);
	::GetClientRect( GetHwnd(), &rc );

	if( ::GetCapture() == GetHwnd() )	// 自ウィンドウがマウスキャプチャしている?
	{
		if (m_eCaptureSrc == CAPT_MARKDOWN_PREVIEW)
		{
			GetMarkdownPreviewBtnRect(&rc, &rcBtn);
			if (::PtInRect(&rcBtn, pt))
			{
				::PostMessageAny(GetParentHwnd(), WM_COMMAND,
					MAKEWPARAM(F_TOGGLE_MARKDOWN_PREVIEW, 0), 0);
			}
			::InvalidateRect(GetHwnd(), &rcBtn, FALSE);
		}
		else if( m_eCaptureSrc == CAPT_CLOSE )	// キャプチャ元は閉じるボタン?
		{
			// 閉じるボタン上ならタブを閉じる
			GetCloseBtnRect( &rc, &rcBtn );
			if( ::PtInRect( &rcBtn, pt ) )
			{
				int nId;
				if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWnd && !m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWndMultiWin )
				{
					if( !m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bTab_CloseOneWin )
					{
						nId = F_WINCLOSE;	// 閉じる（タイトルバーの閉じるボタンは編集の全終了）
					}
					else
					{
						nId = F_GROUPCLOSE;	// グループを閉じる
					}
				}
				else
				{
					nId = F_EXITALLEDITORS;	// 編集の全終了（タイトルバーの閉じるボタンは１個だけ閉じる）
				}
				::PostMessageAny( GetParentHwnd(), WM_COMMAND, MAKEWPARAM( nId, 0 ), 0 );
			}
		}

		// キャプチャ解除
		m_eCaptureSrc = CAPT_NONE;
		::ReleaseCapture();
	}

	return 0L;
}

/*!	WM_RBUTTONDOWN処理
	@date 2006.02.01 ryoji 新規作成
	@date 2006.11.30 ryoji タブ一覧ボタンクリック関数を廃止して処理取り込み
*/
LRESULT CTabWnd::OnRButtonDown( [[maybe_unused]] cxx::WindowMessage::Handle hwnd, [[maybe_unused]] UINT uMsg, [[maybe_unused]] cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam )
{
	POINT pt;
	RECT rc;
	RECT rcBtn;

	pt.x = LOWORD(lParam);
	pt.y = HIWORD(lParam);
	::GetClientRect( GetHwnd(), &rc );

	// タブ一覧ボタン上ならタブ一覧メニュー（フルパス）を表示する	// 2006.11.30 ryoji
	GetListBtnRect( &rc, &rcBtn );
	if( ::PtInRect( &rcBtn, pt ) )
	{
		pt.x = rcBtn.left;
		pt.y = rcBtn.bottom;
		::ClientToScreen( GetHwnd(), &pt );
		TabListMenu( pt, FALSE, TRUE, FALSE );	// タブ一覧メニュー（フルパス）
	}

	return 0L;
}

/*!	WM_MEASUREITEM処理
	@date 2006.02.01 ryoji 新規作成
*/
LRESULT CTabWnd::OnMeasureItem( cxx::WindowMessage::Handle hwnd, [[maybe_unused]] UINT uMsg, [[maybe_unused]] cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam )
{
	auto* const lpmis = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
	if (!lpmis) return 0L;
	if( lpmis->CtlType == ODT_MENU )
	{
		const auto* const pData = reinterpret_cast<const TabMenuEntry*>(lpmis->itemData);
		if (!pData) return 0L;

		cxx::ResourceHolder<&::ReleaseDC> hdc(hwnd);
		hdc = ::GetDC(hwnd);
		if (!hdc) return 0L;
		cxx::ResourceHolder<&::DeleteObject, HFONT> hFont(CreateMenuFont());
		cxx::ResourceHolder<&::SelectObject> previous(hdc.get());
		if (hFont) previous = ::SelectObject(hdc, hFont.get());

		SIZE size{};
		::GetTextExtentPoint32W(hdc, PSZ_ARGS(pData->Label()), &size);

		int cxIcon = CX_SMICON;
		int cyIcon = CY_SMICON;
		if( nullptr != m_hIml )
		{
			ImageList_GetIconSize( m_hIml, &cxIcon, &cyIcon );
		}

		lpmis->itemHeight = ::GetSystemMetrics( SM_CYMENU );
		lpmis->itemWidth = (cxIcon + DpiScaleX(8)) + size.cx;

	}

	return 0L;
}

/*!	WM_DRAWITEM処理
	@date 2006.02.01 ryoji 新規作成
	@date 2012.04.14 syat タブのオーナードロー追加
*/
LRESULT CTabWnd::OnDrawItem( [[maybe_unused]] cxx::WindowMessage::Handle hwnd, [[maybe_unused]] UINT uMsg, [[maybe_unused]] cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam )
{
	const auto* const lpdis = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
	if (!lpdis) return 0L;
	if( lpdis->CtlType == ODT_MENU )
	{
		// タブ一覧メニューを描画する
		const auto* const pData = reinterpret_cast<const TabMenuEntry*>(lpdis->itemData);
		if (!pData) return 0L;

		//描画対象
		HDC hdc = lpdis->hDC;
		CGraphics gr(hdc);
		RECT rcItem = lpdis->rcItem;

		// 状態に従ってテキストと背景色を決める
		COLORREF clrText;
		int nSysClrBk;
		if (lpdis->itemState & ODS_SELECTED)
		{
			clrText = ::GetSysColor( COLOR_HIGHLIGHTTEXT );
			nSysClrBk = COLOR_HIGHLIGHT;
		}
		else
		{
			clrText = ::GetSysColor( COLOR_MENUTEXT );
			nSysClrBk = COLOR_MENU;
		}

		// 背景描画
		::MyFillRect( gr, rcItem, nSysClrBk );

		// アイコン描画
		int cxIcon = CX_SMICON;
		int cyIcon = CY_SMICON;
		if( nullptr != m_hIml )
		{
			ImageList_GetIconSize( m_hIml, &cxIcon, &cyIcon );
			if( 0 <= pData->Image() )
			{
				int top = rcItem.top + ( rcItem.bottom - rcItem.top - cyIcon ) / 2;
				ImageList_Draw( m_hIml, pData->Image(), lpdis->hDC, rcItem.left + DpiScaleX(2), top, ILD_TRANSPARENT );
			}
		}

		// テキスト描画
		gr.PushTextForeColor( clrText );
		gr.SetTextBackTransparent(true);
		cxx::ResourceHolder<&::DeleteObject, HFONT> hFont(CreateMenuFont());
		if (hFont) gr.PushMyFont(hFont.get());
		RECT rcText = rcItem;
		rcText.left += (cxIcon + DpiScaleX(8));

		::DrawText( gr, pData->Label(), -1, &rcText, DT_SINGLELINE | DT_LEFT | DT_VCENTER );

		gr.PopTextForeColor();
		if (hFont) gr.PopMyFont();

		// チェック状態なら外枠描画
		if( lpdis->itemState & ODS_CHECKED )
		{
			gr.SetPen( ::GetSysColor(COLOR_HIGHLIGHT) );
			gr.SetBrushColor(COLORREF(-1)); //NULL_BRUSH
			::Rectangle( gr, rcItem.left, rcItem.top, rcItem.right, rcItem.bottom );
		}
	}
	else if( lpdis->CtlType == ODT_TAB ) {
		// タブを描画する
		int nTabIndex = lpdis->itemID;
		cxx::WindowMessage::Handle hwndItem = lpdis->hwndItem;
		TCITEM item;
		WCHAR szBuf[256];
		int nSelIndex = TabCtrl_GetCurSel(m_hwndTab);
		bool bSelected = ( nSelIndex == nTabIndex );
		int nTabCount = TabCtrl_GetItemCount(m_hwndTab);

		item.mask = TCIF_TEXT | TCIF_PARAM | TCIF_IMAGE;
		item.pszText = szBuf;
		item.cchTextMax = int(std::size(szBuf));
		TabCtrl_GetItem(hwndItem, nTabIndex, &item);

		//描画対象
		HDC hdc = lpdis->hDC;
		CGraphics gr(hdc);
		RECT rcItem = lpdis->rcItem;
		RECT rcFullItem(rcItem);
		const bool bHotTracked = ::GetTextColor(hdc) == GetSysColor(COLOR_HOTLIGHT);

		// 状態に従ってテキストと背景色を決める

		// 背景描画
		if( IsDarkModeActive() ) {
			const auto palette = theme::CThemeService::EffectivePalette(theme::ThemeMode::Dark);
			const COLORREF background = bSelected
				? palette.Color(theme::ColorRole::Canvas).ToColorRef()
				: (bHotTracked ? palette.Color(theme::ColorRole::Raised).ToColorRef() : palette.Color(theme::ColorRole::Panel).ToColorRef());
			::MyFillRect(gr, rcItem, background);
			if (bSelected) {
				RECT accentBand = rcItem;
				accentBand.bottom = accentBand.top + DpiScaleY(2);
				::MyFillRect(gr, accentBand, palette.Color(theme::ColorRole::Accent).ToColorRef());
			}
			if (!bSelected && nTabIndex + 1 < nTabCount) {
				RECT separator = rcItem;
				separator.left = separator.right - DpiScaleX(1);
				separator.top += DpiScaleY(6);
				separator.bottom -= DpiScaleY(6);
				::MyFillRect(gr, separator, palette.Color(theme::ColorRole::Border).ToColorRef());
			}
		} else if( !IsVisualStyle() ) {
			::MyFillRect( gr, rcItem, COLOR_BTNFACE );
		}else{
			cxx::ResourceHolder<&::CloseThemeData> hTheme(::OpenThemeData(m_hwndTab, L"TAB"));
			if( hTheme ) {
				if( !bSelected ){
					::InflateRect( &rcFullItem, DpiScaleX(2), DpiScaleY(2) );
					if( nTabIndex == nSelIndex - 1 ){
						rcFullItem.right -= DpiScaleX(1);
					}else if( nTabIndex == nSelIndex + 1 ){
						rcFullItem.left += DpiScaleX(1);
					}
				}
				RECT rcBk(rcFullItem);
				const int iStateId = bSelected ? TIS_SELECTED : (bHotTracked ? TIS_HOT : TIS_NORMAL);
				int iPartId;
				if( bSelected ){
					if( nTabIndex == 0 ){
						if( nTabIndex == nTabCount - 1 ){
							iPartId = TABP_TOPTABITEMBOTHEDGE;
						}else{
							iPartId = TABP_TOPTABITEMLEFTEDGE;
						}
					}else if( nTabIndex == nTabCount - 1 ){
						iPartId = TABP_TOPTABITEMRIGHTEDGE;
					}else{
						iPartId = TABP_TOPTABITEM;
					}
				}else{
					rcFullItem.top += DpiScaleY(2);
					rcBk.top += DpiScaleY(2);
					if( nTabIndex == 0 ){
						if( nTabIndex == nTabCount - 1 ){
							iPartId = TABP_TABITEMBOTHEDGE;
						}else{
							iPartId = TABP_TABITEMLEFTEDGE;
						}
					}else if( nTabIndex == nTabCount - 1 ){
						iPartId = TABP_TABITEMRIGHTEDGE;
					}else{
						iPartId = TABP_TABITEM;
					}
				}

				if( ::IsThemeBackgroundPartiallyTransparent(hTheme, iPartId, iStateId) ) {
					::DrawThemeParentBackground(m_hwndTab, hdc, &rcFullItem);
				}
				::DrawThemeBackground(hTheme, hdc, iPartId, iStateId, &rcBk, nullptr);
			}
		}

		const UINT dpi = GetHwnd() == nullptr ? 96U : ::GetDpiForWindow(GetHwnd());
		EDispTabClose bDispTabClose = m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabClose;
		const bool bDrawTabCloseBtn = bDispTabClose != DISPTABCLOSE_NO
			&& (bSelected || bDispTabClose == DISPTABCLOSE_ALLWAYS
				|| (bDispTabClose == DISPTABCLOSE_AUTO && nTabIndex == m_nTabHover));
		const bool showDirty = static_cast<std::size_t>(nTabIndex) < m_editorProjection.size()
			&& m_editorProjection[nTabIndex].inputId == m_projectedDirtyInput
			&& !(bDrawTabCloseBtn && nTabIndex == m_nTabHover);
		RECT rcGetItemRect{};
		TabCtrl_GetItemRect(m_hwndTab, nTabIndex, &rcGetItemRect);
		const auto content = tabbar::CalculateDocumentTabContentLayout(
			{ rcGetItemRect.left, rcGetItemRect.top, rcGetItemRect.right, rcGetItemRect.bottom },
			dpi, m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabIcon != FALSE, bDrawTabCloseBtn || showDirty);

		// VS Code と同じ汎用ファイル Codicon を、設定が有効で収まる場合だけ描画する。
		const COLORREF glyphColor = IsDarkModeActive()
			? theme::CThemeService::EffectivePalette(theme::ThemeMode::Dark).Color(theme::ColorRole::SecondaryText).ToColorRef()
			: ::GetSysColor(COLOR_BTNTEXT);
		if (!content.icon.IsEmpty()) {
			const workbench::icons::IconRect fileBox{
				content.icon.left, content.icon.top, content.icon.right, content.icon.bottom };
			if (!workbench::icons::PaintCodiconByName(hdc, fileBox, L"file", glyphColor, m_cCodiconGlyphFont)) {
				workbench::icons::codicons::Draw(hdc, fileBox,
					workbench::icons::codicons::Icon::File, glyphColor);
			}
		}

		// テキスト描画
		COLORREF clrText;
		if (IsDarkModeActive()) {
			const auto palette = theme::CThemeService::EffectivePalette(theme::ThemeMode::Dark);
			clrText = bSelected ? palette.Color(theme::ColorRole::PrimaryText).ToColorRef() : palette.Color(theme::ColorRole::SecondaryText).ToColorRef();
		} else {
			clrText = ::GetSysColor(COLOR_MENUTEXT);
		}
		gr.PushTextForeColor( clrText );
		gr.SetTextBackTransparent(true);
		RECT rcText{ content.text.left, content.text.top, content.text.right, content.text.bottom };

		::DrawText( gr, szBuf, -1, &rcText,
			DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX );

		gr.PopTextForeColor();

		// タブを閉じるボタンを描画
		if (showDirty && !content.close.IsEmpty()) {
			const int inset = tabbar::ScaleDocumentTabDip(4, dpi);
			const workbench::icons::IconRect box{
				content.close.left + inset, content.close.top + inset,
				content.close.right - inset, content.close.bottom - inset };
			if (!workbench::icons::PaintCodiconByName(hdc, box, L"circle-filled", clrText, m_cCodiconGlyphFont)) {
				const int x = (content.close.left + content.close.right) / 2;
				const int y = (content.close.top + content.close.bottom) / 2;
				gr.PushPen(clrText, 1);
				gr.PushBrushColor(clrText);
				::Ellipse(hdc, x - inset, y - inset, x + inset, y + inset);
				gr.PopBrushColor();
				gr.PopPen();
			}
		}
		else if( bDrawTabCloseBtn ){
			DrawTabCloseBtn( gr, &rcGetItemRect, bSelected, (nTabIndex == m_nTabHover) && m_bTabCloseHover );
		}

		// Vista以降ではオーナードロータブに自動で3D枠が描画されてしまうため、
		// 描画範囲を無効化する
		if ( IsVisualStyle() ){
			ExcludeClipRect(hdc, rcFullItem.left, rcFullItem.top, rcFullItem.right, rcFullItem.bottom);
		}
	}

	return 0L;
}

/*!	WM_MOUSEMOVE処理
	@date 2006.02.01 ryoji 新規作成
	@date 2007.03.05 ryoji ボタンの出入りでツールチップを更新する
*/
LRESULT CTabWnd::PaintNativeTabFrame() noexcept
{
	const auto control = m_hwndTab;
	if (!control) return 0L;

	PAINTSTRUCT paint{};
	const HDC target = ::BeginPaint(control, &paint);
	if( target == nullptr ) return 0L;

	RECT client{};
	::GetClientRect(m_hwndTab, &client);
	const int width = client.right - client.left;
	const int height = client.bottom - client.top;
	const bool buffered = width > 0 && height > 0
		&& m_tabBackBuffer.Ensure(target, width, height);
	const HDC dc = buffered ? m_tabBackBuffer.Dc() : target;

	const int saved = dc ? ::SaveDC(dc) : 0;
	if (saved) {
		const bool complete = platform::foundation::CallbackBoundary::Try([&] { DrawNativeTabs(dc, client); });
		::RestoreDC(dc, saved);
		if (complete && buffered) (void)m_tabBackBuffer.Present(target, client);
	}
	::EndPaint(control, &paint);
	return 0L;
}

void CTabWnd::DrawNativeTabs(HDC dc, const RECT& client)
{
	(void)::SelectClipRgn(dc, nullptr);
	const auto palette = theme::CThemeService::EffectivePalette(theme::ThemeMode::Dark);
	const HBRUSH background = ::CreateSolidBrush(palette.Color(theme::ColorRole::Panel).ToColorRef());
	if( background != nullptr ) {
		::FillRect(dc, &client, background);
		::DeleteObject(background);
	}

	if (m_hFont) (void)::SelectObject(dc, m_hFont);
	const int selected = TabCtrl_GetCurSel(m_hwndTab);
	const int count = TabCtrl_GetItemCount(m_hwndTab);
	for( int index = 0; index < count; ++index ) {
		RECT item{};
		RECT visible{};
		if( !TabCtrl_GetItemRect(m_hwndTab, index, &item)
			|| !::IntersectRect(&visible, &client, &item) ) {
			continue;
		}

		(void)::SelectClipRgn(dc, nullptr);
		const COLORREF previousText = ::SetTextColor(dc,
			index == m_nTabHover ? ::GetSysColor(COLOR_HOTLIGHT) : palette.Color(theme::ColorRole::PrimaryText).ToColorRef());
		DRAWITEMSTRUCT draw{};
		draw.CtlType = ODT_TAB;
		draw.CtlID = static_cast<UINT>(::GetDlgCtrlID(m_hwndTab));
		draw.itemID = static_cast<UINT>(index);
		draw.itemAction = ODA_DRAWENTIRE;
		draw.itemState = index == selected ? ODS_SELECTED : 0U;
		draw.hwndItem = m_hwndTab;
		draw.hDC = dc;
		draw.rcItem = item;
		(void)OnDrawItem(GetHwnd(), WM_DRAWITEM, draw.CtlID,
			cxx::WindowMessage::ToLong(&draw));
		(void)::SetTextColor(dc, previousText);
	}
	(void)::SelectClipRgn(dc, nullptr);
}

LRESULT CTabWnd::OnMouseMove( cxx::WindowMessage::Handle hwnd, [[maybe_unused]] UINT uMsg, [[maybe_unused]] cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam )
{
	// カーソルがウィンドウ内に入ったらタイマー起動
	// ウィンドウ外に出たらタイマー削除
	POINT pt;
	RECT rc;
	BOOL bHovering;

	pt.x = LOWORD( lParam );
	pt.y = HIWORD( lParam );
	::GetClientRect( hwnd, &rc );
	bHovering = ::PtInRect( &rc, pt );
	if( bHovering != m_bHovering )
	{
		m_bHovering = bHovering;
		if( m_bHovering )
			m_bHovering = m_barHoverTimer.Arm(hwnd, 1, 200);
		else
			m_barHoverTimer.Stop();
	}

	// カーソルがボタン上を出入りするときに再描画
	RECT rcBtn;
	BOOL actionHoverChanged = FALSE;
	WCHAR szText[256]{};

	GetMarkdownPreviewBtnRect(&rc, &rcBtn);
	bHovering = ::PtInRect(&rcBtn, pt);
	if (bHovering != m_bMarkdownPreviewBtnHilighted)
	{
		m_bMarkdownPreviewBtnHilighted = bHovering;
		::InvalidateRect(hwnd, &rcBtn, FALSE);
		actionHoverChanged = TRUE;
	}

	GetListBtnRect( &rc, &rcBtn );
	bHovering = ::PtInRect( &rcBtn, pt );
	if( bHovering != m_bListBtnHilighted )
	{
		m_bListBtnHilighted = bHovering;
		::InvalidateRect( hwnd, &rcBtn, FALSE );
		actionHoverChanged = TRUE;
	}

	GetCloseBtnRect( &rc, &rcBtn );
	bHovering = ::PtInRect( &rcBtn, pt );
	if( bHovering != m_bCloseBtnHilighted )
	{
		m_bCloseBtnHilighted = bHovering;
		::InvalidateRect( hwnd, &rcBtn, FALSE );
		actionHoverChanged = TRUE;
	}

	// ツールチップ更新	// 2007.03.05 ryoji
	if( actionHoverChanged )
	{
		LPWSTR pszTip = nullptr;
		if (m_bMarkdownPreviewBtnHilighted) {
			m_owner.GetTooltipText(szText, std::size(szText), F_TOGGLE_MARKDOWN_PREVIEW);
			pszTip = szText;
		} else if (m_bListBtnHilighted) {
			wcscpy_s(szText, LS(STR_TABWND_LR_INFO));
			pszTip = szText;
		} else if (m_bCloseBtnHilighted) {
			if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWnd && !m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWndMultiWin )
			{
				if( !m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bTab_CloseOneWin )
					wcscpy_s( szText, LS(STR_TABWND_CLOSETAB) );
				else
					wcsncpy_s(szText, LS(F_GROUPCLOSE), _TRUNCATE);
			}
			else
				wcsncpy_s(szText, LS(F_EXITALLEDITORS), _TRUNCATE);
			pszTip = szText;
		}
		TOOLINFO ti;
		::ZeroMemory( &ti, sizeof(ti) );
		ti.cbSize       = CCSIZEOF_STRUCT(TOOLINFO, lpszText);
		ti.hwnd         = GetHwnd();
		ti.hinst        = GetAppInstance();
		ti.uId          = (UINT_PTR)GetHwnd();
		ti.lpszText     = pszTip;
		ApiWrap::Tooltip_UpdateTipText( m_hwndToolTip, &ti );
	}

	return 0L;
}

/*!	WM_TIMER処理
	@date 2006.02.01 ryoji 新規作成
*/
LRESULT CTabWnd::OnTimer( cxx::WindowMessage::Handle hwnd, [[maybe_unused]] UINT uMsg, cxx::WindowMessage::Word wParam, [[maybe_unused]] cxx::WindowMessage::Long lParam )
{
	if( m_barHoverTimer.Matches(wParam) )
	{
		// カーソルがウィンドウ外にある場合にも WM_MOUSEMOVE を送る
		POINT pt;
		RECT rc;

		::GetCursorPos( &pt );
		::ScreenToClient( hwnd, &pt );
		::GetClientRect( hwnd, &rc );
		if( !::PtInRect( &rc, pt ) )
			::SendMessageAny( hwnd, WM_MOUSEMOVE, 0, MAKELONG( pt.x, pt.y ) );
	}

	return 0L;
}

/*!	WM_PAINT処理

	@date 2005.09.01 ryoji タブの上に境界線を追加
	@date 2006.01.30 ryoji 背景描画処理を追加（背景ブラシは NULL に変更）
	@date 2006.02.01 ryoji 一覧ボタンの描画処理を追加
	@date 2006.10.21 ryoji 閉じるボタンの描画処理を追加
	@date 2007.03.27 ryoji Windowsクラシックスタイルの場合はアクティブタブの上部にトップバンドを描画する
*/
LRESULT CTabWnd::OnPaint( cxx::WindowMessage::Handle hwnd, [[maybe_unused]] UINT uMsg, [[maybe_unused]] cxx::WindowMessage::Word wParam, [[maybe_unused]] cxx::WindowMessage::Long lParam )
{
	HDC hdc;
	PAINTSTRUCT ps;
	RECT rc;

	//描画対象
	hdc = ::BeginPaint( hwnd, &ps );
	CGraphics gr(hdc);

	// 背景を描画する
	::GetClientRect( hwnd, &rc );
	if( IsDarkModeActive() ){
		const auto palette = theme::CThemeService::EffectivePalette(theme::ThemeMode::Dark);
		::MyFillRect(gr, rc, palette.Color(theme::ColorRole::Panel).ToColorRef());
	}else{
		::MyFillRect( gr, rc, COLOR_3DFACE );
	}

	// ボタンを描画する
	DrawMarkdownPreviewBtn( gr, &rc );
	DrawListBtn( gr, &rc );
	DrawCloseBtn( gr, &rc );	// 2006.10.21 ryoji 追加
	DrawBreadcrumbs( gr, rc, GetBreadcrumbSegments() );

	// 上側に境界線を描画する
	if( IsDarkModeActive() ){
		const auto palette = theme::CThemeService::EffectivePalette(theme::ThemeMode::Dark);
		gr.SetPen(palette.Color(theme::ColorRole::Border).ToColorRef());
		::MoveToEx( gr, rc.left, rc.top, nullptr );
		::LineTo( gr, rc.right, rc.top );
	}else{
		::DrawEdge(gr, &rc, EDGE_ETCHED, BF_TOP);
	}

	// トップバンドを描画する
	if( auto nCurSel = TabCtrl_GetCurSel( m_hwndTab ); 0 <= nCurSel ){
		DrawTopBand( gr, rc, nCurSel );
	}

	// サイズボックスを描画する
	if (!m_owner.GetShareData()->CommonSettings().m_sWindow.m_bDispSTATUSBAR
		&& !m_owner.GetShareData()->CommonSettings().m_sWindow.m_bDispFUNCKEYWND
		&& m_owner.GetShareData()->CommonSettings().m_sTabBar.m_eTabPosition == TabPosition_Bottom) {
		SizeBox_ONOFF(true);
	}

	::EndPaint( hwnd, &ps );

	return 0L;
}

/*! WM_NOTIFY処理

	@date 2005.09.01 ryoji ウィンドウ切り替えは OnTabLButtonUp() に移動
	@date 2007.12.06 ryoji タブのツールチップ処理をOnTabNotify()から移動（タブをTCS_TOOLTIPSスタイル化）
*/
LRESULT CTabWnd::OnNotify( [[maybe_unused]] cxx::WindowMessage::Handle hwnd, [[maybe_unused]] UINT uMsg, [[maybe_unused]] cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam )
{
	// 2005.09.01 ryoji ウィンドウ切り替えは OnTabLButtonUp() に移動
	const auto* const pnmh = reinterpret_cast<const NMHDR*>(lParam);
	if (!pnmh || !m_hwndTab) return 0L;
	if( pnmh->hwndFrom == TabCtrl_GetToolTips( m_hwndTab ) )
	{
		switch( pnmh->code )
		{
		//case TTN_NEEDTEXT:
		case TTN_GETDISPINFO: {
			auto* const tip = reinterpret_cast<NMTTDISPINFOW*>(lParam);
			if (HasEditorProjection()) {
				const auto index = static_cast<std::size_t>(pnmh->idFrom);
				if (index < m_editorProjection.size()) {
					const auto& item = m_editorProjection[index];
					const auto& text = item.tooltip.empty() ? item.title : item.tooltip;
					wcsncpy_s(m_szTextTip, text.c_str(), _TRUNCATE);
					tip->lpszText = m_szTextTip;
					tip->hinst = nullptr;
				}
				return 0L;
			}
			// ツールチップ表示情報を設定する
			TCITEM	tcitem;
			tcitem.mask   = TCIF_PARAM;
			tcitem.lParam = 0;
			if( TabCtrl_GetItem( m_hwndTab, pnmh->idFrom, &tcitem ) )
			{
				EditNode* pEditNode;
				pEditNode = CAppNodeManager::getInstance()->GetEditNode( cxx::WindowMessage::Sender(tcitem.lParam) );
				GetTabName( pEditNode, TRUE, FALSE, m_szTextTip, int(std::size(m_szTextTip)) );
				tip->lpszText = m_szTextTip;	// NMTTDISPINFO::szText[80]では短い
				tip->hinst = nullptr;
			}
			return 0L;
		}
		default:
			break;
		}
	}
	return 0L;
}

ETabWindowNotifyImpact CTabWnd::TabWindowNotify( cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam )
{
	if( nullptr == m_hwndTab ) return ETabWindowNotifyImpact::TabStripOnly;
	if (HasEditorProjection()) {
		if (wParam == TWNT_WNDPL_ADJUST) {
			AdjustWindowPlacement();
			return ETabWindowNotifyImpact::WorkbenchLayout;
		}
		RebuildEditorProjection(FALSE);
		return wParam == TWNT_MODE_ENABLE || wParam == TWNT_MODE_DISABLE
			? ETabWindowNotifyImpact::WorkbenchLayout : ETabWindowNotifyImpact::TabStripOnly;
	}

	// Only document notifications carry a frame. Refresh carries a BOOL.
	const auto notifiedWindow =
		(wParam == TWNT_ADD || wParam == TWNT_DEL || wParam == TWNT_ORDER || wParam == TWNT_FILE)
		? cxx::WindowMessage::Sender(lParam) : nullptr;
	bool	bFlag = false;	//前回何もタブがなかったか？
	int		nCount;
	int		nIndex;
	cxx::WindowMessage::Handle	hwndUpDown;
	DWORD nScrollPos;
	const int nCountBefore = TabCtrl_GetItemCount( m_hwndTab );
	const bool tabControlVisibleBefore =
		(static_cast<LONG_PTR>(::GetWindowLongPtr( m_hwndTab, GWL_STYLE )) & WS_VISIBLE) != 0;
	const int breadcrumbHeightBefore = m_nBreadcrumbHeight;

	BreakDrag();	// 2006.01.28 ryoji ドラッグ状態を解除する(関数化)

	nCount = TabCtrl_GetItemCount( m_hwndTab );
	if( nCount <= 0 )
	{
		bFlag = true;
		//最初のときはすでに存在するウインドウの情報も登録する必要がある。
		// 起動時、CTabWnd::Open()内のRefresh()ではまだグループ入り前のため既に別ウィンドウがあってもタブは空
		if( wParam == TWNT_ADD )
			Refresh();	// 続けてTWNT_ADD処理で自分以外のウィンドウを隠す
	}

	switch( wParam )
	{
	case TWNT_ADD:	//ウインドウ登録
		nIndex = FindTabIndexByHWND( notifiedWindow );
		if( -1 == nIndex )
		{
			TCITEM	tcitem;
			WCHAR	szName[1024];

			wcscpy( szName, LS(STR_NO_TITLE1) );

			tcitem.mask    = TCIF_TEXT | TCIF_PARAM;
			tcitem.pszText = szName;
			tcitem.lParam  = cxx::WindowMessage::ToLong(notifiedWindow);

			// 2006.01.28 ryoji タブにアイコンイメージを追加する
			tcitem.mask |= TCIF_IMAGE;
			tcitem.iImage = GetImageIndex( nullptr );

			TabCtrl_InsertItem( m_hwndTab, nCount, &tcitem );
			nIndex = nCount;
		}

		if( EditNode::IsTopInGroup_Safe(CAppNodeManager::getInstance()->GetEditNode( GetParentHwnd() )) )
		{
			//自分ならアクティブに
			if( !::IsWindowVisible( GetParentHwnd() ) )
			{
				ShowHideWindow( GetParentHwnd(), TRUE );
				//ここに来たということはすでにアクティブ
				//コマンド実行時のアウトプットで問題があるのでアクティブにする
			}

			TabCtrl_SetCurSel( m_hwndTab, nIndex );

			// 自分以外を隠す
			HideOtherWindows( GetParentHwnd() );
		}
		break;

	case TWNT_DEL:	//ウインドウ削除
		nIndex = FindTabIndexByHWND( notifiedWindow );
		if( -1 != nIndex )
		{
			if( EditNode::IsTopInGroup_Safe(CAppNodeManager::getInstance()->GetEditNode( GetParentHwnd() )) )
			{
				if( !::IsWindowVisible( GetParentHwnd() ) )
				{
					ShowHideWindow( GetParentHwnd(), TRUE );
					ForceActiveWindow( GetParentHwnd() );
				}
			}
			TabCtrl_DeleteItem( m_hwndTab, nIndex );

			// 2005.09.01 ryoji スクロール位置調整
			// （右端のほうのタブアイテムを削除したとき、スクロール可能なのに右に余白ができることへの対策）
			hwndUpDown = ::FindWindowEx( m_hwndTab, nullptr, UPDOWN_CLASS, nullptr );	// タブ内の Up-Down コントロール
			if( hwndUpDown != nullptr && ::IsWindowVisible( hwndUpDown ) )	// 2007.09.24 ryoji hwndUpDown可視の条件追加
			{
				nScrollPos = LOWORD( ::SendMessage(hwndUpDown, UDM_GETPOS, 0, 0) );

				// 現在位置 nScrollPos と画面表示とを一致させる
				::SendMessageAny( m_hwndTab, WM_HSCROLL, MAKEWPARAM(SB_THUMBPOSITION, LOWORD( nScrollPos ) ), 0 );	// 設定位置にタブをスクロール
			}
		}
		break;

	case TWNT_ORDER:	//ウインドウ順序変更
		nIndex = FindTabIndexByHWND( notifiedWindow );
		if( -1 != nIndex )
		{
			if( EditNode::IsTopInGroup_Safe(CAppNodeManager::getInstance()->GetEditNode(GetParentHwnd())) )
			{
				//自分ならアクティブに
				if( !::IsWindowVisible( GetParentHwnd() ) )
				{
					ShowHideWindow( GetParentHwnd(), TRUE );
				}
				//ここに来たということはすでにアクティブ

				// 自タブアイテムを強制的に可視位置にするために、
				// 自タブアイテム選択前に一時的に画面左端のタブアイテムを選択する
				hwndUpDown = ::FindWindowEx( m_hwndTab, nullptr, UPDOWN_CLASS, nullptr );	// タブ内の Up-Down コントロール
				nScrollPos = ( hwndUpDown != nullptr && ::IsWindowVisible( hwndUpDown ) )? LOWORD( ::SendMessage(hwndUpDown, UDM_GETPOS, 0, 0) ): 0;	// 2007.09.24 ryoji hwndUpDown可視の条件追加
				TabCtrl_SetCurSel( m_hwndTab, nScrollPos );
				TabCtrl_SetCurSel( m_hwndTab, nIndex );

				// 自分以外を隠す
				// （連続切替時に TWNT_ORDER が大量発生・交錯して？画面がすべて消えてしまったりするのを防ぐ）
				HideOtherWindows( GetParentHwnd() );
			}
		}
		else
		{
			//指定のウインドウがないので再表示
			if( !CAppNodeManager::IsSameGroup( GetParentHwnd(), notifiedWindow ) )
				Refresh();
		}
		break;

	case TWNT_FILE:	//ファイル名変更
		nIndex = FindTabIndexByHWND( notifiedWindow );
		if( -1 != nIndex )
		{
			TCITEM	tcitem;
			WCHAR	szName[1024];
			//	Jun. 19, 2004 genta
			EditNode	*p;
			p = CAppNodeManager::getInstance()->GetEditNode( notifiedWindow );
			GetTabName( p, FALSE, TRUE, szName, int(std::size(szName)) );

			tcitem.mask    = TCIF_TEXT | TCIF_IMAGE;
			WCHAR	szNameOld[1024];
			tcitem.pszText = szNameOld;
			tcitem.cchTextMax = int(std::size(szNameOld));
			TabCtrl_GetItem( m_hwndTab, nIndex, &tcitem );
			if( 0 != wcscmp( szNameOld, szName )
				|| tcitem.iImage != GetImageIndex( p ) ){

				tcitem.mask    = TCIF_TEXT | TCIF_PARAM;
				tcitem.pszText = szName;
				tcitem.lParam  = cxx::WindowMessage::ToLong(notifiedWindow);

				// 2006.01.28 ryoji タブのアイコンイメージを変更する
				tcitem.mask |= TCIF_IMAGE;
				tcitem.iImage = GetImageIndex( p );

				TabCtrl_SetItem( m_hwndTab, nIndex, &tcitem );
			}
		}
		else
		{
			//指定のウインドウがないので再表示
			if( !CAppNodeManager::IsSameGroup( GetParentHwnd(), notifiedWindow ) )
				Refresh();
		}
		break;

	case TWNT_REFRESH:	//再表示
		Refresh(lParam != 0);
		break;

	//Start 2004.07.14 Kazika 追加
	//タブモード有効になった場合、まとめられる側のウィンドウは隠れる
	case TWNT_MODE_ENABLE:
		Refresh();
		if( EditNode::IsTopInGroup_Safe(CAppNodeManager::getInstance()->GetEditNode( GetParentHwnd() )) )
		{
			if( !::IsWindowVisible( GetParentHwnd() ) )
			{
				//表示状態とする(フォアグラウンドにはしない)
				TabWnd_ActivateFrameWindow( GetParentHwnd(), false );
			}
			// 自分以外を隠す
			HideOtherWindows( GetParentHwnd() );
		}
		break;
	//End 2004.07.14 Kazika

	//Start 2004.08.27 Kazika 追加
	//タブモード無効になった場合、隠れていたウィンドウは表示状態となる
	case TWNT_MODE_DISABLE:
		Refresh();
		if( !::IsWindowVisible( GetParentHwnd() ) )
		{
			//表示状態とする(フォアグラウンドにはしない)
			TabWnd_ActivateFrameWindow( GetParentHwnd(), false );
		}
		break;
	//End 2004.08.27 Kazika

	case TWNT_WNDPL_ADJUST:	// ウィンドウ位置合わせ	// 2007.04.03 ryoji
		AdjustWindowPlacement();
		return ETabWindowNotifyImpact::WorkbenchLayout;

	default:
		break;
	}

	//タブの表示・非表示を切りかえる。
	nCount = TabCtrl_GetItemCount( m_hwndTab );
	if( nCount <= 0 )
	{
		::ShowWindow( m_hwndTab, SW_HIDE );
	}
	else
	{
		if( bFlag ) ::ShowWindow( m_hwndTab, SW_SHOW );
	}

//	LayoutTab();	// 2006.01.28 ryoji タブのレイアウト調整処理

	if (wParam == TWNT_FILE) LayoutTab();
	const int nCountAfter = TabCtrl_GetItemCount( m_hwndTab );
	const bool tabControlVisibleAfter =
		(static_cast<LONG_PTR>(::GetWindowLongPtr( m_hwndTab, GWL_STYLE )) & WS_VISIBLE) != 0;
	const bool itemCountChanged = nCountBefore != nCountAfter;
	const bool modeChanged = wParam == TWNT_MODE_ENABLE || wParam == TWNT_MODE_DISABLE;
	const bool tabStripHeightMayChange = m_bMultiLine && itemCountChanged;
	const bool workbenchLayoutChanged = modeChanged
		|| tabControlVisibleBefore != tabControlVisibleAfter
		|| tabStripHeightMayChange
		|| breadcrumbHeightBefore != m_nBreadcrumbHeight;

	// TabCtrl_* already invalidates the control for item changes. Invalidate
	// only the tab host here so its action buttons are refreshed without
	// invalidating the editor, sidebars, or status bar.
	::InvalidateRect( m_hwndTab, nullptr, FALSE );
	::InvalidateRect( GetHwnd(), nullptr, FALSE );

	return workbenchLayoutChanged
		? ETabWindowNotifyImpact::WorkbenchLayout
		: ETabWindowNotifyImpact::TabStripOnly;
}

/*! 指定のウインドウハンドル情報を持つタブ位置を探す */
int CTabWnd::FindTabIndexByHWND( cxx::WindowMessage::Handle hWnd )
{
	int		i;
	int		nCount;
	TCITEM	tcitem;

	if( nullptr == m_hwndTab ) return -1;

	nCount = TabCtrl_GetItemCount( m_hwndTab );
	for( i = 0; i < nCount; i++ )
	{
		tcitem.mask   = TCIF_PARAM;
		tcitem.lParam = 0;
		TabCtrl_GetItem( m_hwndTab, i, &tcitem );
		
		if( cxx::WindowMessage::Sender(tcitem.lParam) == hWnd ) return i;
	}

	return -1;
}

/*! タブリストを再表示する

	@date 2004.06.19 genta &が含まれているファイル名が正しく表示されない
	@date 2006.02.06 ryoji 選択タブを指定するHWND引数およびその処理は不要なので削除（自ウィンドウを常時選択）
	@date 2006.06.24 ryoji スクロールしないで更新する方法を変更
*/
void CTabWnd::Refresh( BOOL bEnsureVisible/* = TRUE*/, BOOL bRebuild/* = FALSE*/ )
{
	TCITEM		tcitem;
	int			nCount;
	int			nGroup = 0;
	int			i;

	if( nullptr == m_hwndTab ) return;
	if (HasEditorProjection()) {
		RebuildEditorProjection(bEnsureVisible);
		return;
	}

	auto pEditNode = CAppNodeManager::getInstance()->GetOpenedWindowArr(true);
	nCount = static_cast<int>(pEditNode.size());

	// 自ウィンドウのグループ番号を調べる
	for( i = 0; i < nCount; i++ )
	{
		if( pEditNode[i].GetHwnd() == GetParentHwnd() ){
			nGroup = pEditNode[i].GroupId();
			break;
		}
	}

	if( i >= nCount )
	{
		// 見つからなかったので全タブを削除
		TabCtrl_DeleteAllItems( m_hwndTab );
	}
	else
	{
		::SendMessageAny( m_hwndTab, WM_SETREDRAW, FALSE, 0 );	// 2005.09.01 ryoji 再描画禁止

		if( bRebuild )
			TabCtrl_DeleteAllItems( m_hwndTab );	// 作成しなおす

		// 作成するタブ数と選択状態にするタブ位置（自ウィンドウの位置）を調べる
		int nSel = 0;
		int nTab = 0;
		for( i = 0; i < nCount; i++ )
		{
			if( pEditNode[i].GroupId() != nGroup )
				continue;
			if( pEditNode[i].IsClosing() )	// このあとすぐに閉じるウィンドウなのでタブ表示しない
				continue;
			if( pEditNode[i].GetHwnd() == GetParentHwnd() )
				nSel = nTab;	// 選択状態にするタブ位置
			++nTab;	// 作成するタブ数
		}

		// タブが無ければ１つ作成して選択状態にする（自ウィンドウのタブ用）
		WCHAR		szName[2048];
		szName[0] = L'\0';
		tcitem.mask    = TCIF_TEXT | TCIF_PARAM;
		tcitem.pszText = szName;
		tcitem.lParam  = cxx::WindowMessage::ToLong(GetParentHwnd());
		if( TabCtrl_GetItemCount( m_hwndTab ) == 0 )
		{
			TabCtrl_InsertItem( m_hwndTab, 0, &tcitem );
			TabCtrl_SetCurSel( m_hwndTab, 0 );
		}

		// 選択タブよりも前の過不足を調整する
		// （選択タブの直前位置への追加／削除を繰り返すことでスクロール発生を低減）
		const int nCurSel = TabCtrl_GetCurSel( m_hwndTab );	// 現在の選択タブ位置
		if( nCurSel > nSel )
		{
			for( i = 0; i < nCurSel - nSel; i++ )
				TabCtrl_DeleteItem( m_hwndTab, nCurSel - 1 - i );	// 余分を削除
		}
		else
		{
			for( i = 0; i < nSel - nCurSel; i++ )
				TabCtrl_InsertItem( m_hwndTab, nCurSel + i, &tcitem );	// 不足を追加
		}

		// 選択タブよりも後の過不足を調整する
		const int nCurTab = TabCtrl_GetItemCount( m_hwndTab );	// 現在のタブ数
		if( nCurTab > nTab )
		{
			for( i = 0; i < nCurTab - nTab; i++ )
				TabCtrl_DeleteItem( m_hwndTab, nSel + 1 );	// 余分を削除
		}
		else
		{
			for( i = 0; i < nTab - nCurTab; i++ )
				TabCtrl_InsertItem( m_hwndTab, nSel + 1, &tcitem );	// 不足を追加
		}

		// 作成したタブに各ウィンドウ情報を設定する
		int j = 0;
		for( i = 0; i < nCount; i++ )
		{
			if( pEditNode[i].GroupId() != nGroup )
				continue;
			if( pEditNode[i].IsClosing() )	// このあとすぐに閉じるウィンドウなのでタブ表示しない
				continue;

			GetTabName( &pEditNode[i], FALSE, TRUE, szName, int(std::size(szName)) );

			tcitem.mask    = TCIF_TEXT | TCIF_PARAM;
			tcitem.pszText = szName;
			tcitem.lParam  = cxx::WindowMessage::ToLong(pEditNode[i].GetHwnd());

			// 2006.01.28 ryoji タブにアイコンを追加する
			tcitem.mask |= TCIF_IMAGE;
			tcitem.iImage = GetImageIndex( &pEditNode[i] );

			TabCtrl_SetItem( m_hwndTab, j, &tcitem );
			j++;
		}

		::SendMessageAny( m_hwndTab, WM_SETREDRAW, TRUE, 0 );	// 2005.09.01 ryoji 再描画許可

		// 選択タブを可視位置にする
		if( bEnsureVisible )
		{
			// TabCtrl_SetCurSel() を使うと等幅タブのときに選択タブが左端のほうに寄ってしまう
//			TabCtrl_SetCurSel( m_hwndTab, 0 );
//			TabCtrl_SetCurSel( m_hwndTab, nSel );
			::PostMessageAny( m_hwndTab, TCM_SETCURSEL, 0, 0 );
			::PostMessageAny( m_hwndTab, TCM_SETCURSEL, nSel, 0 );
		}
	}


	return;
}

bool CTabWnd::SetEditorProjection(std::vector<EditorTabProjectionItem> items,
	std::optional<std::string> activeInputId,
	std::function<void(std::string_view)> select,
	std::function<void(std::string_view)> close)
{
	if (items.empty() || items.size() > 17 || !select || !close) return false;
	for (std::size_t index = 0; index < items.size(); ++index) {
		const auto& item = items[index];
		if (item.inputId.empty() || item.inputId.size() > 256 || item.title.empty() || item.title.size() > 256)
			return false;
		if (std::any_of(items.begin(), items.begin() + static_cast<std::ptrdiff_t>(index),
			[&item](const auto& previous) { return previous.inputId == item.inputId; })) return false;
	}
	if (activeInputId && std::none_of(items.begin(), items.end(), [&activeInputId](const auto& item) {
		return item.inputId == *activeInputId;
	})) return false;
	const bool sameItems = items.size() == m_editorProjection.size()
		&& std::equal(items.begin(), items.end(), m_editorProjection.begin(), [](const auto& left, const auto& right) {
			return left.inputId == right.inputId && left.title == right.title && left.tooltip == right.tooltip;
		});
	// A reused slot must not receive an earlier document's mouse-up.
	const int pressed = m_nTabCloseCapture >= 0 ? m_nTabCloseCapture : m_nSrcTab;
	if (pressed >= 0 && (static_cast<std::size_t>(pressed) >= items.size()
		|| static_cast<std::size_t>(pressed) >= m_editorProjection.size()
		|| items[pressed].inputId != m_editorProjection[pressed].inputId)) {
		BreakDrag();
	}
	m_editorProjection = std::move(items);
	m_editorProjectionActive = std::move(activeInputId);
	m_selectProjectedEditor = std::move(select);
	m_closeProjectedEditor = std::move(close);
	if (!sameItems) {
		RebuildEditorProjection(TRUE);
	} else if (m_hwndTab && m_editorProjectionActive) {
		const auto selected = std::find_if(m_editorProjection.begin(), m_editorProjection.end(), [this](const auto& item) {
			return item.inputId == *m_editorProjectionActive;
		});
		if (selected != m_editorProjection.end()) {
			TabCtrl_SetCurSel(m_hwndTab, static_cast<int>(std::distance(m_editorProjection.begin(), selected)));
			::InvalidateRect(m_hwndTab, nullptr, FALSE);
		}
	}
	return true;
}

void CTabWnd::SetProjectedDirtyInput(std::string_view inputId)
{
	if (!HasEditorProjection() || m_projectedDirtyInput == inputId) return;
	m_projectedDirtyInput = inputId;
	if (m_hwndTab) ::InvalidateRect(m_hwndTab, nullptr, FALSE);
}

void CTabWnd::ClearEditorProjection()
{
	if (!HasEditorProjection()) return;
	BreakDrag();
	m_editorProjection.clear();
	m_editorProjectionActive.reset();
	m_projectedDirtyInput.clear();
	m_selectProjectedEditor = {};
	m_closeProjectedEditor = {};
	Refresh(TRUE, TRUE);
}

void CTabWnd::RebuildEditorProjection(const BOOL bEnsureVisible)
{
	if (!m_hwndTab || !HasEditorProjection()) return;
	::SendMessageAny(m_hwndTab, WM_SETREDRAW, FALSE, 0);
	TabCtrl_DeleteAllItems(m_hwndTab);
	int selected = 0;
	for (std::size_t index = 0; index < m_editorProjection.size(); ++index) {
		auto& item = m_editorProjection[index];
		TCITEM native{};
		native.mask = TCIF_TEXT | TCIF_PARAM | TCIF_IMAGE;
		native.pszText = item.title.data();
		native.lParam = cxx::WindowMessage::ToLong(index + 1);
		native.iImage = m_iIconApp;
		TabCtrl_InsertItem(m_hwndTab, static_cast<int>(index), &native);
		if (m_editorProjectionActive && item.inputId == *m_editorProjectionActive)
			selected = static_cast<int>(index);
	}
	TabCtrl_SetCurSel(m_hwndTab, selected);
	::SendMessageAny(m_hwndTab, WM_SETREDRAW, TRUE, 0);
	if (bEnsureVisible) {
		::PostMessageAny(m_hwndTab, TCM_SETCURSEL, 0, 0);
		::PostMessageAny(m_hwndTab, TCM_SETCURSEL, selected, 0);
	}
	::InvalidateRect(m_hwndTab, nullptr, FALSE);
	::InvalidateRect(GetHwnd(), nullptr, FALSE);
}

std::wstring CTabWnd::GetCurrentProcessTabTitle(const bool full)
{
	const auto node = CAppNodeManager::getInstance()->GetEditNode(GetParentHwnd());
	if (!node) return LS(STR_NO_TITLE1);
	wchar_t title[2048]{};
	GetTabName(node, full ? TRUE : FALSE, FALSE, title, static_cast<int>(std::size(title)));
	return title[0] == L'\0' ? std::wstring(LS(STR_NO_TITLE1)) : std::wstring(title);
}

/*!	編集ウィンドウの位置合わせ

	@author ryoji
	@date 2007.04.03 新規作成
*/
void CTabWnd::AdjustWindowPlacement( void )
{
	// タブまとめ表示の場合は編集ウィンドウの表示位置を復元する
	if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWnd && !m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWndMultiWin )
	{
		cxx::WindowMessage::Handle hwnd = GetParentHwnd();	// 自身の編集ウィンドウ
		WINDOWPLACEMENT wp;
		if( !::IsWindowVisible( hwnd ) )	// 可視化するときだけ引き継ぐ
		{
			// なるべく画面を手前に出さずに可視化する
			// Note. 非アクティブスレッドから実行するのであればアクティブ化指定でも手前には出ない
			// Note. SW_xxxxx の中には「アクティブ化無しの最大化」指定は存在しない
			// Note. 不可視の状態からいきなり手前に出てしまうと次のような現象が起きる
			//  ・画面描画される際、クライアント領域全体が一時的に真っ白になる（Vista Aero）
			//  ・最大化切替（SW_SHOWMAXIMIZED）の際、以前に通常表示だった画面のステータスバーやファンクションキーが一時的に通常サイズで表示される

			// ウィンドウを背後に配置する
			// Note. WS_EX_TOPMOST については hwndInsertAfter ウィンドウの状態が引き継がれる
			EditNode* pEditNode;
			pEditNode = CAppNodeGroupHandle(hwnd).GetTopEditNode();
			if( pEditNode == nullptr )
			{
				::ShowWindow( hwnd, SW_SHOWNA );
				return;
			}
			cxx::WindowMessage::Handle hwndInsertAfter = pEditNode->GetHwnd();
			wp.length = sizeof( wp );
			::GetWindowPlacement( hwndInsertAfter, &wp );
			if( wp.showCmd == SW_SHOWMINIMIZED )
				wp.showCmd = pEditNode->RestoreCommand();
			::SetWindowPos( hwnd, hwndInsertAfter, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE );
			SetCarmWindowPlacement( hwnd, &wp );	// 位置を復元する
			// Queue the newly visible frame as one no-erase transaction.  A
			// synchronous UpdateWindow here blocks tab activation on the entire
			// editor subtree and exposes a blank intermediate background.
			::RedrawWindow(hwnd, nullptr, nullptr,
				RDW_INVALIDATE | RDW_NOERASE | RDW_ALLCHILDREN);
		}
	}
}

/*!	アクティブ化の少ない SetWindowPlacement() を実行する

	@author ryoji
	@date 2007.11.30 新規作成
*/
int CTabWnd::SetCarmWindowPlacement( cxx::WindowMessage::Handle hwnd, const WINDOWPLACEMENT* pWndpl )
{
	WINDOWPLACEMENT wp = *pWndpl;
	if( wp.showCmd == SW_SHOWMAXIMIZED && ::IsZoomed( hwnd ) )
	{
		WINDOWPLACEMENT wpCur;
		wpCur.length = sizeof( WINDOWPLACEMENT );
		::GetWindowPlacement( hwnd, &wpCur );
		if( !::EqualRect( &wp.rcNormalPosition, &wpCur.rcNormalPosition ) )
		{
			// ウィンドウの通常サイズが目的のサイズと違っているときは一旦通常サイズで表示してから最大化する
			// Note. マルチモニタで以前に別モニタで最大化されていた画面は一旦通常サイズに戻しておかないと元の別モニタ側に表示されてしまう
			// （本当はここは表示モニタが変わるときだけやればOKだけど、GetMonitorWorkRect()とSetWindowPlacementでは座標系がちょっと違うので）
			wp.showCmd = SW_SHOWNOACTIVATE;
			::SetWindowPlacement( hwnd, &wp );
			wp.showCmd = SW_SHOWMAXIMIZED;
		}
		else
		{
			wp.showCmd = SW_SHOWNA;	// そのまま最大表示
		}
	}
	else if( wp.showCmd != SW_SHOWMAXIMIZED )
	{
		wp.showCmd = SW_SHOWNOACTIVATE;
	}
	::SetWindowPlacement( hwnd, &wp );
	return wp.showCmd;
}

void CTabWnd::ShowHideWindow( cxx::WindowMessage::Handle hwnd, BOOL bDisp )
{
	if( nullptr == hwnd ) return;

	if( bDisp )
	{
		if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWnd && !m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWndMultiWin )
		{
			if( m_owner.GetShareData()->MacroState().IsEditWindowChanging() )
				return;	// 切替の最中(busy)は要求を無視する
			m_owner.GetShareData()->MacroState().SetEditWindowChanging(true);	// 編集ウィンドウ切替中ON	2007.04.03 ryoji

			// 対象ウィンドウのスレッドに位置合わせを依頼する	// 2007.04.03 ryoji
			DWORD_PTR dwResult;
			::SendMessageTimeout( hwnd, MYWM_TAB_WINDOW_NOTIFY, TWNT_WNDPL_ADJUST, 0,
				SMTO_ABORTIFHUNG | SMTO_BLOCK, 10000, &dwResult );
		}

		TabWnd_ActivateFrameWindow( hwnd );

		m_owner.GetShareData()->MacroState().SetEditWindowChanging(false);	// 編集ウィンドウ切替中OFF	2007.04.03 ryoji
	}
	else
	{
		if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWnd && !m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWndMultiWin )
		{
			::ShowWindow( hwnd, SW_HIDE );
		}
	}

	return;
}

/*!	他の編集ウィンドウを隠す

	@param hwndExclude [in] 非表示化から除外するウィンドウ

	@author ryoji
	@date 2007.05.17 新規作成
*/
void CTabWnd::HideOtherWindows( cxx::WindowMessage::Handle hwndExclude )
{
	if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWnd && !m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWndMultiWin )
	{
		for (int i = 0; const auto* node = m_owner.GetShareData()->WindowNodes().At(i); ++i) {
			const auto hwnd = node->GetHwnd();
			if( IsSakuraMainWindow( hwnd ) )
			{
				if( !CAppNodeManager::IsSameGroup( hwndExclude, hwnd ) )
					continue;
				if( hwnd != hwndExclude && ::IsWindowVisible( hwnd ) )
				{
					::ShowWindow( hwnd, SW_HIDE );
				}
			}
		}
	}
}

/*! ウインドウを強制的に前面に持ってくる */
void CTabWnd::ForceActiveWindow( cxx::WindowMessage::Handle hwnd )
{
	int		nId1;
	int		nId2;
	DWORD	dwTime{};

	nId2 = ::GetWindowThreadProcessId( ::GetForegroundWindow(), nullptr );
	nId1 = ::GetWindowThreadProcessId( hwnd, nullptr );

	::AttachThreadInput( nId1, nId2, TRUE );

	const bool changed = ::SystemParametersInfo(SPI_GETFOREGROUNDLOCKTIMEOUT, 0, &dwTime, 0)
		&& ::SystemParametersInfo(SPI_SETFOREGROUNDLOCKTIMEOUT, 0, nullptr, 0);

	//ウィンドウをフォアグラウンドにする
	::SetForegroundWindow( hwnd );
	::BringWindowToTop( hwnd );

	if (changed) {
		::SystemParametersInfo(SPI_SETFOREGROUNDLOCKTIMEOUT, 0,
			reinterpret_cast<void*>(static_cast<UINT_PTR>(dwTime)), 0);
	}

	::AttachThreadInput( nId1, nId2, FALSE );
}

/*!	アクティブにする

	@param hwnd [in] 対象ウィンドウのウィンドウハンドル
	@param bForeground [in] true: active and forground / false: active

	@date 2004.08.27 Kazika 引数bForeground追加。bForegroundがfalseの場合はウィンドウをフォアグラウンドにしない。
	@date 2005.11.05 ryoji Grepダイアログがフォーカスを失わないようにするため，
		対象ウィンドウのプロセスが既にフォアグラウンドなら何もしないようにする．
	@date 2007.11.07 ryoji 対象がdisableのときは最近のポップアップをフォアグラウンド化する．
		（モーダルダイアログやメッセージボックスを表示しているようなとき）
*/
void CTabWnd::TabWnd_ActivateFrameWindow( cxx::WindowMessage::Handle hwnd, bool bForeground )
{
	if ( bForeground )
	{
		// 2005.11.05 ryoji 対象ウィンドウのプロセスが既にフォアグラウンドなら切替え済みなので何もしないでおく
		DWORD dwPid1, dwPid2;
		::GetWindowThreadProcessId( hwnd, &dwPid1 );
		::GetWindowThreadProcessId( ::GetForegroundWindow(), &dwPid2 );
		if( dwPid1 == dwPid2 ){
			return;
		}

		// 対象がdisableのときは最近のポップアップをフォアグラウンド化する
		cxx::WindowMessage::Handle hwndActivate;
		hwndActivate = ::IsWindowEnabled( hwnd )? hwnd: ::GetLastActivePopup( hwnd );

		if( ::IsIconic( hwnd ) )
		{
			::ShowWindow( hwnd, SW_RESTORE );	// Nov. 7. 2003 MIK アイコン時は元のサイズに戻す
		}
		else if( ::IsZoomed( hwnd ) )
		{
			::ShowWindow( hwnd, SW_MAXIMIZE );
		}
		else
		{
			::ShowWindow( hwnd, SW_SHOW );
		}

		::SetForegroundWindow( hwndActivate );
		::BringWindowToTop( hwndActivate );
	}
	else
	{
		// 2005.09.01 ryoji ::ShowWindow( hwnd, SW_SHOWNA ) だと非表示から表示に切り替わるときに Z-order がおかしくなることがあるので ::SetWindowPos に変更
		::SetWindowPos( hwnd, nullptr,0,0,0,0,
						SWP_SHOWWINDOW | SWP_NOACTIVATE
						| SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER );
	}

	return;
}

/*! タブのレイアウト調整処理
	@date 2006.01.28 ryoji 新規作成
*/
void CTabWnd::LayoutTab( void )
{
	RECT rcWnd{};
	::GetWindowRect(GetHwnd(), &rcWnd);
	RECT rcActions{ 0, 0, rcWnd.right - rcWnd.left,
		(std::max)(TAB_WINDOW_HEIGHT, rcWnd.bottom - rcWnd.top) };
	int tabControlRight = 0;
	GetDocumentActionRects(rcActions, nullptr, nullptr, nullptr, &tabControlRight);
	const int tabMarginLeft = static_cast<int>(TAB_MARGIN_LEFT);
	const int targetTabWidth = (std::max)(0, tabControlRight - tabMarginLeft);

	// Size the native tab control to the current parent width before deriving item
	// widths or multiline height.  During live side-bar resize the parent changes
	// on every mouse sample; measuring the previous child width made tab widths lag
	// one frame behind and become visibly compressed.
	RECT rcTab{};
	::GetWindowRect(m_hwndTab, &rcTab);
	const int currentTabHeight = (std::max)(1, static_cast<int>(rcTab.bottom - rcTab.top));
	if (targetTabWidth != rcTab.right - rcTab.left) {
		::SetWindowPos(m_hwndTab, nullptr, TAB_MARGIN_LEFT, TAB_MARGIN_TOP,
			targetTabWidth, currentTabHeight,
			SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS);
	}

	// フォントを切り替える 2011.12.01 Moca
	bool bChgFont = (0 != memcmp( &m_lf, &m_owner.GetShareData()->EditCommonSettings().m_sTabBar.m_lf, sizeof(m_lf) ));
	if( bChgFont ){
		HFONT hFontOld = m_hFont;
		m_lf = m_owner.GetShareData()->CommonSettings().m_sTabBar.m_lf;
		m_hFont = ::CreateFontIndirect( &m_lf );
		::SendMessageAny( m_hwndTab, WM_SETFONT, cxx::WindowMessage::ToWord(m_hFont), MAKELPARAM(TRUE, 0) );
		::DeleteObject( hFontOld );
		// ウィンドウの高さを修正
	}

	// アイコンの表示を切り替える
	BOOL bDispTabIcon = m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabIcon;
	HIMAGELIST hImg = TabCtrl_GetImageList( m_hwndTab );
	if( nullptr == hImg && bDispTabIcon )
	{
		if( nullptr != InitImageList() )
			Refresh( TRUE, TRUE );
	}
	else if( nullptr != hImg && !bDispTabIcon )
	{
		InitImageList();
	}

	// 現在のウィンドウスタイルを取得する
	UINT lStyle = (UINT)::GetWindowLongPtr( m_hwndTab, GWL_STYLE );
	UINT lStyleOld = lStyle;

	// タブのアイテム幅の等幅を切り替える
	BOOL bSameTabWidth = m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bSameTabWidth;
	if( bSameTabWidth && !(lStyle & TCS_FIXEDWIDTH) ){
		lStyle |= (TCS_FIXEDWIDTH | TCS_FORCELABELLEFT);
	}else if( !bSameTabWidth && (lStyle & TCS_FIXEDWIDTH) ){
		lStyle &= ~(TCS_FIXEDWIDTH | TCS_FORCELABELLEFT);
	}

	// オーナードロー状態を共通設定に追随させる
	BOOL bDispTabClose = m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabClose;
	BOOL bOwnerDraw = bDispTabClose;
	if( bOwnerDraw && !(lStyle & TCS_OWNERDRAWFIXED) ){
		lStyle |= TCS_OWNERDRAWFIXED;
	}else if( !bOwnerDraw && (lStyle & TCS_OWNERDRAWFIXED) ){
		lStyle &= ~TCS_OWNERDRAWFIXED;
	}

	// タブのアイテムサイズを調整する（等幅のときのサイズやフォント切替時の高さ調整）
	// ※ 画面のちらつきや体感性能にさほど影響は無さそうなので条件を絞らず毎回 TabCtrl_SetItemSize() を実行する
	::GetClientRect( m_hwndTab, &rcTab );
	const int nCount = TabCtrl_GetItemCount( m_hwndTab );
	if( 0 < nCount )
	{
		int min = DpiScaleX(m_owner.GetShareData()->CommonSettings().m_sTabBar.m_nTabMinWidth);
		if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bTabMultiLine ){
			min = DpiScaleX(m_owner.GetShareData()->CommonSettings().m_sTabBar.m_nTabMinWidthOnMulti);
		}
		const int cx = tabbar::CalculateDocumentTabItemWidth(
			rcTab.right - rcTab.left, nCount, min, DpiScaleX(m_owner.GetShareData()->CommonSettings().m_sTabBar.m_nTabMaxWidth) );
		TabCtrl_SetItemSize( m_hwndTab, cx, TAB_ITEM_HEIGHT );
	}

	// タブ余白設定（「閉じるボタン」や「アイコン」の設定切替時の余白切替）
	// ※ 画面のちらつきや体感性能にさほど影響は無さそうなので条件を絞らず毎回 TabCtrl_SetPadding() を実行する
	const int padding = tabbar::CalculateDocumentTabNativeHorizontalPaddingDip(
		bDispTabIcon != FALSE, bDispTabClose != DISPTABCLOSE_NO);
	TabCtrl_SetPadding( m_hwndTab, DpiScaleX(padding), DpiScaleY(3) );

	// 新しいウィンドウスタイルを適用する
	// ※ TabCtrl_SetPadding() の後でやらないと設定変更の直後にアイコンやテキストの描画位置がずれる場合がある
	// （例）Ver 2.1.0 では下記の設定変更をすると直後に描画位置がずれていた
	//           変更前：[等幅]OFF、[閉じるボタン]ON
	//           変更後：[等幅]ON、[閉じるボタン]OFF
	if( lStyle != lStyleOld ){
		::SetWindowLongPtr( m_hwndTab, GWL_STYLE, lStyle );
		if( bOwnerDraw ){
			// オーナードローに切り替えるときは再度ウィンドウスタイルを設定する。
			// ※ 設定が１度だけだと、非アクティブタブ上でマウスオーバーしてもタブがハイライト表示にならず、
			//    何かのタイミングで ::SetWindowLongPtr() が再実行されると以後はハイライト表示される。
			//    （Vista/7/8 で同様の症状を確認）
			::SetWindowLongPtr( m_hwndTab, GWL_STYLE, lStyle );
		}
	}
	int tabRowHeight = TAB_WINDOW_HEIGHT;
	::GetWindowRect( m_hwndTab, &rcTab );
	if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bTabMultiLine
		&& TabCtrl_GetItemCount( m_hwndTab ) ){
		// 正確に再配置（多段タブでは段数が変わることがあるので必須）
		RECT rcDisp = rcTab;
		rcDisp.left = tabMarginLeft;
		rcDisp.right = rcTab.left + (std::max)(0, tabControlRight - tabMarginLeft);
		TabCtrl_AdjustRect( m_hwndTab, FALSE, &rcDisp );
		tabRowHeight = (rcDisp.top - rcTab.top - 2) + TAB_MARGIN_TOP;
	}
	m_nBreadcrumbHeight = GetBreadcrumbHeight(GetBreadcrumbSegments());
	const int hostHeight = tabRowHeight + m_nBreadcrumbHeight;
	::SetWindowPos( GetHwnd(), nullptr, 0, 0, rcWnd.right - rcWnd.left, hostHeight,
		SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS );
	const bool resizeTab = (targetTabWidth != rcTab.right - rcTab.left)
		|| (tabRowHeight != rcTab.bottom - rcTab.top);
	const auto sizeBox = GetHwndSizeBox();
	const bool resizeSizeBox = sizeBox != nullptr;
	const int sizeBoxWidth = resizeSizeBox ? ::GetSystemMetrics(SM_CXVSCROLL) : 0;
	const int sizeBoxHeight = resizeSizeBox ? ::GetSystemMetrics(SM_CYHSCROLL) : 0;
	const int childCount = static_cast<int>(resizeTab) + static_cast<int>(resizeSizeBox);
	HDWP positions = childCount > 0 ? ::BeginDeferWindowPos(childCount) : nullptr;
	bool positioned = childCount == 0 || positions != nullptr;
	if (positions != nullptr) {
		if (resizeTab) {
			positions = ::DeferWindowPos(positions, m_hwndTab, nullptr,
				TAB_MARGIN_LEFT, TAB_MARGIN_TOP, targetTabWidth, tabRowHeight,
				SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS);
			positioned = positions != nullptr;
		}
		if (positioned && resizeSizeBox) {
			positions = ::DeferWindowPos(positions, sizeBox, nullptr,
				rcWnd.right - rcWnd.left - sizeBoxWidth,
				rcWnd.bottom - rcWnd.top - sizeBoxHeight,
				sizeBoxWidth, sizeBoxHeight,
				SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS);
			positioned = positions != nullptr;
		}
		if (positioned) positioned = ::EndDeferWindowPos(positions) != FALSE;
	}
	if (!positioned) {
		if (resizeTab) {
			::SetWindowPos(m_hwndTab, nullptr, TAB_MARGIN_LEFT, TAB_MARGIN_TOP,
				targetTabWidth, tabRowHeight,
				SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS);
		}
		if (resizeSizeBox && GetHwndSizeBox() == sizeBox) {
			::SetWindowPos(sizeBox, nullptr,
				rcWnd.right - rcWnd.left - sizeBoxWidth,
				rcWnd.bottom - rcWnd.top - sizeBoxHeight,
				sizeBoxWidth, sizeBoxHeight,
				SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS);
		}
	}
}

/*! イメージリストの初期化処理
	@date 2006.02.22 ryoji 新規作成
*/
HIMAGELIST CTabWnd::InitImageList( void )
{
	SHFILEINFO sfi;
	HIMAGELIST hImlSys;
	HIMAGELIST hImlNew;

	hImlNew = nullptr;
	if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabIcon )
	{
		// システムイメージリストを取得する
		// 注：複製後に差し替えて利用するアイコンには事前にアクセスしておかないとイメージが入らない
		//     ここでは「フォルダーを閉じたアイコン」、「フォルダーを開いたアイコン」を差し替え用として利用
		//     WinNT4.0 では SHGetFileInfo() の第一引数に同名を指定すると同じインデックスを返してくることがある？
		// 2016.08.06 ".0" の場合に Win10で同じインデックスが返ってくるので、"C:\\"に変更

		hImlSys = (HIMAGELIST)::SHGetFileInfo(
			L"C:\\",
			FILE_ATTRIBUTE_DIRECTORY,
			&sfi,
			sizeof(sfi),
			SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES
		);
		if( nullptr == hImlSys )
			goto l_end;
		m_iIconApp = sfi.iIcon;

		hImlSys = (HIMAGELIST)::SHGetFileInfo(
			L".1",
			FILE_ATTRIBUTE_DIRECTORY,
			&sfi,
			sizeof(sfi),
			SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES | SHGFI_OPENICON
		);
		if( nullptr == hImlSys )
			goto l_end;
		m_iIconGrep = sfi.iIcon;

		// システムイメージリストを複製する
		hImlNew = ImageList_Duplicate( hImlSys );
		if( nullptr == hImlNew )
			goto l_end;
		ImageList_SetBkColor( hImlNew, CLR_NONE );

		// イメージリストにアプリケーションアイコンと Grepアイコンを登録する
		// （利用しないアイコンと差し替える）
		m_hIconApp = GetAppIcon( GetAppInstance(), ICON_DEFAULT_APP, FN_APP_ICON, true );
		ImageList_ReplaceIcon( hImlNew, m_iIconApp, m_hIconApp );
		if( m_iIconApp != m_iIconGrep ){
			m_hIconGrep = GetAppIcon( GetAppInstance(), ICON_DEFAULT_GREP, FN_GREP_ICON, true );
			ImageList_ReplaceIcon( hImlNew, m_iIconGrep, m_hIconGrep );
		}
	}

l_end:
	// タブに新しいアイコンイメージを設定する
	TabCtrl_SetImageList( m_hwndTab, hImlNew );

	// 新しいイメージリストを記憶する
	if( nullptr != m_hIml )
		ImageList_Destroy( m_hIml );
	m_hIml = hImlNew;

	return m_hIml;	// 新しいイメージリストを返す
}

/*! イメージリストのインデックス取得処理
	@date 2006.01.28 ryoji 新規作成
*/
int CTabWnd::GetImageIndex( EditNode* pNode )
{
	SHFILEINFO sfi;
	HIMAGELIST hImlSys;
	HIMAGELIST hImlNew;

	if( nullptr == m_hIml )
		return -1;	// イメージリストを使っていない

	if( pNode )
	{
		if( pNode->FilePath()[0] )
		{
			// 拡張子を取り出す
			WCHAR szExt[_MAX_EXT];
			_wsplitpath_s( pNode->FilePath(), nullptr, 0, nullptr, 0, nullptr, 0, szExt, std::size(szExt) );

			// 拡張子に関連付けられたアイコンイメージのインデックスを取得する
			hImlSys = (HIMAGELIST)::SHGetFileInfo( szExt, FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES );
			if( nullptr == hImlSys )
				return -1;
			if( ImageList_GetImageCount( m_hIml ) > sfi.iIcon )
				return sfi.iIcon;	// インデックスを返す

			// システムイメージリストを複製する
			hImlNew = ImageList_Duplicate( hImlSys );
			if( nullptr == hImlNew )
				return -1;
			ImageList_SetBkColor( hImlNew, CLR_NONE );

			// イメージリストにアプリケーションアイコンと Grepアイコンを登録する
			// （利用しないアイコンと差し替える）
			ImageList_ReplaceIcon( hImlNew, m_iIconApp, m_hIconApp );
			if( m_iIconApp != m_iIconGrep ){
				ImageList_ReplaceIcon( hImlNew, m_iIconGrep, m_hIconGrep );
			}

			// タブにアイコンイメージを設定する
			if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabIcon )
				TabCtrl_SetImageList( m_hwndTab, hImlNew );

			// 新しいイメージリストを記憶する
			ImageList_Destroy( m_hIml );
			m_hIml = hImlNew;

			return sfi.iIcon;	// インデックスを返す
		}
		else if( pNode->IsGrep() )
			return m_iIconGrep;	// grepアイコンのインデックスを返す
	}

	return m_iIconApp;	// アプリケーションアイコンのインデックスを返す
}

/*! イメージリストの複製処理
	@date 2006.02.17 ryoji 新規作成
*/
HIMAGELIST CTabWnd::ImageList_Duplicate( HIMAGELIST himl )
{
	if( nullptr == himl ) return nullptr;

	// 本物の ImageList_Duplicate() があればそれを呼び出す
	HIMAGELIST hImlNew = ::ImageList_Duplicate(himl);
	if (hImlNew) return hImlNew;

	//いったんは古いコードを残しておく。

	// 本物の ImageList_Duplicate() の代替処理
	// 新しいイメージリストを作成してアイコン単位でコピーする
	//（この場合、多色アイコンは綺麗には表示されないかもしれない）
	int cxIcon = CX_SMICON;
	int cyIcon = CY_SMICON;
	ImageList_GetIconSize( himl, &cxIcon, &cyIcon );
	hImlNew = ImageList_Create( cxIcon, cyIcon, ILC_COLOR32 | ILC_MASK, 4, 4 );
	if( hImlNew )
	{
		ImageList_SetBkColor( hImlNew, CLR_NONE );
		int nCount = ImageList_GetImageCount( himl );
		int i;
		for( i = 0; i < nCount; i++ )
		{
			HICON hIcon = ImageList_GetIcon( himl, i, ILD_TRANSPARENT );
			if( nullptr == hIcon )
			{
				ImageList_Destroy( hImlNew );
				return nullptr;
			}
			int iIcon = ImageList_AddIcon( hImlNew, hIcon );
			::DestroyIcon( hIcon );
			if( 0 > iIcon )
			{
				ImageList_Destroy( hImlNew );
				return nullptr;
			}
		}
	}
	return hImlNew;
}

/*! ボタン背景描画処理
	@date 2006.10.21 ryoji 新規作成
*/
void CTabWnd::DrawBtnBkgnd( HDC hdc, const LPRECT lprcBtn, BOOL bBtnHilighted )
{
	if( bBtnHilighted )
	{
		CGraphics gr(hdc);
		if( IsDarkModeActive() ){
			gr.SetPen( DarkMode::getHotEdgeColor() );
			gr.SetBrushColor( DarkMode::getHotBackgroundColor() );
		}else{
			gr.SetPen( ::GetSysColor(COLOR_HIGHLIGHT) );
			gr.SetBrushColor( ::GetSysColor(COLOR_MENU) );
		}
		::Rectangle( gr, lprcBtn->left, lprcBtn->top, lprcBtn->right, lprcBtn->bottom );
	}
}

/*! Markdownプレビューボタン描画処理 */
void CTabWnd::DrawMarkdownPreviewBtn( CGraphics& gr, const LPRECT lprcClient )
{
	if (!IsMarkdownPreviewActionAvailable()) return;

	RECT rcBtn{};
	GetMarkdownPreviewBtnRect(lprcClient, &rcBtn);
	if (::IsRectEmpty(&rcBtn)) return;

	const auto mode = m_owner.GetShareData()->CommonSettings().m_sWindow.m_bDarkMode
		? theme::ThemeMode::Dark : theme::ThemeMode::Light;
	const auto palette = theme::CThemeService::EffectivePalette(mode);
	const auto visualState = tabbar::ResolveDocumentTabActionVisualState(
		m_bMarkdownPreviewBtnHilighted != FALSE,
		m_eCaptureSrc == CAPT_MARKDOWN_PREVIEW, ::GetCapture() == GetHwnd());
	if (visualState != tabbar::DocumentTabActionVisualState::Normal) {
		::MyFillRect(gr, rcBtn,
			(visualState == tabbar::DocumentTabActionVisualState::Pressed
				? palette.Color(theme::ColorRole::Border) : palette.Color(theme::ColorRole::Raised)).ToColorRef());
	}

	const bool active = IsMarkdownPreviewActionActive();
	// The glyph keeps its normal foreground in every state. VS Code shows a checked
	// action through its background and indicator, never by recoloring the icon,
	// and an accent-colored glyph reads as a status rather than a toggle.
	const COLORREF iconColor =
		(m_bMarkdownPreviewBtnHilighted ? palette.Color(theme::ColorRole::PrimaryText) : palette.Color(theme::ColorRole::SecondaryText)).ToColorRef();
	const UINT dpi = GetHwnd() == nullptr ? 96U : ::GetDpiForWindow(GetHwnd());
	const int lineWidth = (std::max)(1, tabbar::ScaleDocumentTabDip(1, dpi));
	const int insetX = tabbar::ScaleDocumentTabDip(2, dpi);
	const auto iconBox = tabbar::CalculateDocumentTabActionGlyphBounds(
		{ rcBtn.left, rcBtn.top, rcBtn.right, rcBtn.bottom }, dpi);
	const workbench::icons::IconRect previewBox{
		iconBox.left, iconBox.top, iconBox.right, iconBox.bottom };
	if (!workbench::icons::PaintCodiconByName(gr, previewBox,
			tabbar::kMarkdownPreviewCodiconId, iconColor, m_cCodiconGlyphFont)) {
		workbench::icons::codicons::Draw(gr, previewBox,
			workbench::icons::codicons::Icon::OpenPreview, iconColor);
	}
	if (active) {
		RECT indicator = rcBtn;
		indicator.left += insetX;
		indicator.right -= insetX;
		indicator.top = indicator.bottom - lineWidth;
		::MyFillRect(gr, indicator, palette.Color(theme::ColorRole::Accent).ToColorRef());
	}
}

/*! 一覧ボタン描画処理
	@date 2006.02.01 ryoji 新規作成
	@date 2006.10.21 ryoji 背景描画を関数呼び出しに変更
	@date 2009.10.01 ryoji 描画イメージを矩形中央にもってくる
*/
void CTabWnd::DrawListBtn( CGraphics& gr, const LPRECT lprcClient )
{
	RECT rcBtn;
	GetListBtnRect( lprcClient, &rcBtn );
	if (::IsRectEmpty(&rcBtn)) return;
	DrawBtnBkgnd( gr, &rcBtn, m_bListBtnHilighted );	// 2006.10.21 ryoji

	const UINT dpi = GetHwnd() == nullptr ? 96U : ::GetDpiForWindow(GetHwnd());
	const auto iconBox = workbench::icons::CenteredIconBounds(
		{ rcBtn.left, rcBtn.top, rcBtn.right, rcBtn.bottom },
		workbench::icons::kStatusIconDip, dpi);
	const auto listColor = GetBtnTextColor(m_bListBtnHilighted);
	if (!workbench::icons::PaintCodiconByName(gr, iconBox, L"chevron-down", listColor, m_cCodiconGlyphFont)) {
		workbench::icons::codicons::Draw(gr, iconBox,
			workbench::icons::codicons::Icon::ChevronDown, listColor);
	}
}

/*! 閉じるマーク描画処理 */
void CTabWnd::DrawCloseFigure( CGraphics& gr, const RECT& rcBtn, COLORREF color )
{
	const UINT dpi = GetHwnd() == nullptr ? 96U : ::GetDpiForWindow(GetHwnd());
	const auto iconBox = workbench::icons::CenteredIconBounds(
		{ rcBtn.left, rcBtn.top, rcBtn.right, rcBtn.bottom },
		workbench::icons::kStatusIconDip, dpi);
	if (!workbench::icons::PaintCodiconByName(gr, iconBox, L"close", color, m_cCodiconGlyphFont)) {
		workbench::icons::codicons::Draw(gr, iconBox,
			workbench::icons::codicons::Icon::Close, color);
	}
}

/*! 閉じるボタン描画処理
	@date 2006.10.21 ryoji 新規作成
	@date 2009.10.01 ryoji 描画イメージを矩形中央にもってくる
	@date 2012.05.12 syat マーク描画部分を関数に切り出し
*/
void CTabWnd::DrawCloseBtn( CGraphics& gr, const LPRECT lprcClient )
{
	RECT rcBtn;
	GetCloseBtnRect( lprcClient, &rcBtn );
	if (::IsRectEmpty(&rcBtn)) return;

	// ボタンの左側にセパレータを描画する	// 2007.02.27 ryoji
	gr.SetPen( IsDarkModeActive() ? DarkMode::getEdgeColor() : ::GetSysColor( COLOR_3DSHADOW ) );
	::MoveToEx( gr, rcBtn.left - DpiScaleX(4), rcBtn.top + 1, nullptr );
	::LineTo( gr, rcBtn.left - DpiScaleX(4), rcBtn.bottom - 1 );

	DrawBtnBkgnd( gr, &rcBtn, m_bCloseBtnHilighted );

	const UINT dpi = GetHwnd() == nullptr ? 96U : ::GetDpiForWindow(GetHwnd());
	const auto iconBox = workbench::icons::CenteredIconBounds(
		{ rcBtn.left, rcBtn.top, rcBtn.right, rcBtn.bottom },
		workbench::icons::kStatusIconDip, dpi);
	const auto closeColor = GetBtnTextColor(m_bCloseBtnHilighted);
	if (!workbench::icons::PaintCodiconByName(gr, iconBox, L"close-all", closeColor, m_cCodiconGlyphFont)) {
		workbench::icons::codicons::Draw(gr, iconBox,
			workbench::icons::codicons::Icon::CloseAll, closeColor);
	}
}

/*! タブを閉じるボタン描画処理
	@date 2012.04.08 syat 新規作成
*/
void CTabWnd::DrawTabCloseBtn( CGraphics& gr, const LPRECT lprcClient, bool selected, bool bHover )
{
	RECT rcBtn;
	GetTabCloseBtnRect( lprcClient, &rcBtn, selected );

	DrawBtnBkgnd( gr, &rcBtn, bHover );

	COLORREF clrBtn = GetBtnTextColor( FALSE );
	DrawCloseFigure( gr, rcBtn, clrBtn );
}

/*!	指定したタブの上部にその位置を示す帯を描画
	@param[in]	gr			描画管理
	@param[in]	rcClient	タブウィンドウのクライアント領域
	@param[in]	nTabIndex	対象タブのインデックス
*/
void CTabWnd::DrawTopBand( const CGraphics& gr, const RECT& rcClient, int nTabIndex ) const
{
	RECT rcTab = {};
	TabCtrl_GetItemRect( m_hwndTab, nTabIndex, &rcTab );
	POINT pt = { rcTab.left, 0 };
	::ClientToScreen( m_hwndTab, &pt );
	::ScreenToClient( GetHwnd(), &pt );
	RECT rcTopBand = {};
	rcTopBand.left = pt.x;
	rcTopBand.right = pt.x + (rcTab.right - rcTab.left);
	rcTopBand.top = rcClient.top + 1;	// DrawEdgeで描画した境界線(1px)をよける
	rcTopBand.bottom = rcClient.top + TAB_MARGIN_TOP;

	// 左右の範囲制限
	// - 左側はそのまま
	// - 右側は[<][>]ボタンが表示中ならその左端まで
	if( auto hwndUpDown = ::FindWindowEx( m_hwndTab, nullptr, UPDOWN_CLASS, nullptr );
		::IsWindowVisible( hwndUpDown ) ){
		RECT rcUpDown = {};
		::GetWindowRect( hwndUpDown, &rcUpDown );
		POINT ptREnd = { rcUpDown.left, 0 };
		::ScreenToClient( GetHwnd(), &ptREnd );
		if( rcTopBand.right > ptREnd.x ){
			rcTopBand.right = ptREnd.x;	// 右端限界値
		}
	}

	if( rcTopBand.left < rcTopBand.right ){
		COLORREF color = RGB(255, 128, 0);
		if (IsDarkModeActive()) {
			color = theme::CThemeService::EffectivePalette(theme::ThemeMode::Dark).Color(theme::ColorRole::Accent).ToColorRef();
		} else {
			::GetSystemAccentColor(&color);
		}
		::MyFillRect( gr, rcTopBand, color );
	}
}

bool CTabWnd::IsMarkdownPreviewActionAvailable() const
{
	return m_owner.GetHwnd() == GetParentHwnd() && m_owner.IsMarkdownPreviewAvailable();
}

bool CTabWnd::IsMarkdownPreviewActionActive() const
{
	return IsMarkdownPreviewActionAvailable() && m_owner.IsMarkdownPreviewVisible();
}

bool CTabWnd::IsCloseAllActionAvailable() const
{
	return !(m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWnd
		&& !m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWndMultiWin
		&& !m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bTab_CloseOneWin);
}

std::vector<std::wstring> CTabWnd::GetBreadcrumbSegments() const
{
	if (m_eTabPosition != TabPosition_Top) return {};
	if (m_owner.GetHwnd() != GetParentHwnd()) return {};
	return m_owner.BuildActiveDocumentBreadcrumbSegments();
}

int CTabWnd::GetBreadcrumbHeight( const std::vector<std::wstring>& segments )
{
	return segments.empty() ? 0 : BREADCRUMB_HEIGHT;
}

void CTabWnd::DrawBreadcrumbs(
	CGraphics& gr, const RECT& rcClient, const std::vector<std::wstring>& segments ) const
{
	if (segments.empty() || m_nBreadcrumbHeight <= 0) return;
	RECT row = rcClient;
	row.top = (std::max)(row.top, row.bottom - m_nBreadcrumbHeight);
	const auto mode = IsDarkModeActive() ? theme::ThemeMode::Dark : theme::ThemeMode::Light;
	const auto palette = theme::CThemeService::EffectivePalette(mode);
	::MyFillRect(gr, row, palette.Color(theme::ColorRole::Canvas).ToColorRef());

	std::wstring text;
	for (const auto& segment : segments) {
		if (!text.empty()) text += L"  ›  ";
		text += segment;
	}
	row.left += DpiScaleX(8);
	row.right -= DpiScaleX(8);
	gr.SetTextBackTransparent(true);
	gr.PushTextForeColor(palette.Color(theme::ColorRole::SecondaryText).ToColorRef());
	if (m_hFont != nullptr) gr.PushMyFont(m_hFont);
	::DrawTextW(gr, text.c_str(), static_cast<int>(text.size()), &row,
		DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
	if (m_hFont != nullptr) gr.PopMyFont();
	gr.PopTextForeColor();
}

void CTabWnd::GetDocumentActionRects( const RECT& rcClient, RECT* preview, RECT* list,
	RECT* close, int* tabControlRight ) const
{
	const cxx::WindowMessage::Handle dpiWindow = GetHwnd() != nullptr ? GetHwnd() : GetParentHwnd();
	const UINT dpi = dpiWindow == nullptr ? 96U : ::GetDpiForWindow(dpiWindow);
	const int sizeBoxWidth = m_hwndSizeBox == nullptr ? 0 : ::GetSystemMetrics(SM_CXVSCROLL);
	const int tabRowBottom = (std::min)(rcClient.bottom, rcClient.top + TAB_WINDOW_HEIGHT);
	const auto layout = tabbar::CalculateDocumentTabActionLayout(
		rcClient.left, rcClient.top, rcClient.right, tabRowBottom, dpi,
		IsMarkdownPreviewActionAvailable(), IsCloseAllActionAvailable(), sizeBoxWidth);
	const auto copyRect = [](const tabbar::ActionRect& source, RECT* destination) {
		if (destination != nullptr) {
			*destination = { source.left, source.top, source.right, source.bottom };
		}
	};
	copyRect(layout.preview, preview);
	copyRect(layout.list, list);
	copyRect(layout.close, close);
	if (tabControlRight != nullptr) *tabControlRight = layout.tabControlRight;
}

/*! Markdownプレビューボタンの矩形取得処理 */
void CTabWnd::GetMarkdownPreviewBtnRect( const LPRECT lprcClient, LPRECT lprc )
{
	GetDocumentActionRects(*lprcClient, lprc, nullptr, nullptr, nullptr);
}

/*! 一覧ボタンの矩形取得処理
	@date 2006.02.01 ryoji 新規作成
*/
void CTabWnd::GetListBtnRect( const LPRECT lprcClient, LPRECT lprc )
{
	GetDocumentActionRects(*lprcClient, nullptr, lprc, nullptr, nullptr);
}

/*! 閉じるボタンの矩形取得処理
	@date 2006.10.21 ryoji 新規作成
*/
void CTabWnd::GetCloseBtnRect( const LPRECT lprcClient, LPRECT lprc )
{
	GetDocumentActionRects(*lprcClient, nullptr, nullptr, lprc, nullptr);
}

/*! タブを閉じるボタンの矩形取得処理
	@date 2012.04.08 syat 新規作成
*/
void CTabWnd::GetTabCloseBtnRect( const LPRECT lprcTab, LPRECT lprc, bool selected )
{
	UNREFERENCED_PARAMETER(selected);
	const cxx::WindowMessage::Handle dpiWindow = GetHwnd() != nullptr ? GetHwnd() : GetParentHwnd();
	const UINT dpi = dpiWindow == nullptr ? 96U : ::GetDpiForWindow(dpiWindow);
	const auto content = tabbar::CalculateDocumentTabContentLayout(
		{ lprcTab->left, lprcTab->top, lprcTab->right, lprcTab->bottom },
		dpi, m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabIcon != FALSE, true);
	*lprc = { content.close.left, content.close.top, content.close.right, content.close.bottom };
}

/** タブ名取得処理

	@param[in] EditNode 編集ウィンドウ情報
	@param[in] bFull パス名で表示する
	@param[in] bDupamp &を&&に置き換える
	@param[out] pszName タブ名格納先
	@param[in] nLen 格納先最大文字数（終端のnull文字含む）

	@date 2007.06.28 ryoji 新規作成
*/
void CTabWnd::GetTabName( EditNode* pEditNode, BOOL bFull, BOOL bDupamp, LPWSTR pszName, int nLen )
{
	if (nLen <= 0) return;
	std::vector<WCHAR> title(nLen);
	auto* const pszText = title.data();

	if( pEditNode == nullptr )
	{
		::wcsncpy_s(pszText, nLen, LS(STR_NO_TITLE1), _TRUNCATE);
	}
	else if( !bFull || pEditNode->FilePath()[0] == '\0' )
	{
		if( pEditNode->TabCaption()[0] )
		{
			::wcsncpy_s(pszText, nLen, pEditNode->TabCaption(), _TRUNCATE);
		}
		else
		{
			::wcsncpy_s(pszText, nLen,
				GetUntitledDocumentName( EditNode::GetSafeId( pEditNode ) ).c_str(), _TRUNCATE);
		}
	}
	else
	{
		// フルパス名を簡易名に変換する
		cxx::ResourceHolder<&::ReleaseDC> hdc(m_hwndTab);
		hdc = ::GetDC(m_hwndTab);
		cxx::ResourceHolder<&::SelectObject> previous(hdc.get());
		if (hdc && m_hFont) previous = ::SelectObject(hdc, m_hFont);
		CFileNameManager::getInstance()->GetTransformFileNameFast( pEditNode->FilePath(), pszText, nLen, hdc, false );
	}

	if( bDupamp )
	{
		// &を&&に置き換える
		std::vector<WCHAR> escaped(title.size() * 2);
		dupamp( pszText, escaped.data() );
		::wcsncpy_s(pszName, nLen, escaped.data(), _TRUNCATE);
	}
	else
	{
		::wcsncpy_s(pszName, nLen, pszText, _TRUNCATE);
	}
}

/**	タブ一覧表示処理

	@param pt [in] 表示位置
	@param bSel [in] 表示切替メニューを追加する
	@param bFull [in] パス名で表示する（bSelがTRUEの場合は無効）
	@param bOtherGroup [in] 他グループのウィンドウも表示する

	@date 2006.02.01 ryoji 新規作成
	@date 2006.03.23 fon OnListBtnClickから移動(行頭の//>が変更部)
	@date 2006.10.31 ryoji メニューのフルパス名を簡易表示する
	@date 2007.02.28 ryoji タブ名一覧／パス名一覧の表示をメニュー自身で切り替える
	@date 2007.06.28 ryoji グループ化対応（他グループのウィンドウを表示する／しない）
*/
LRESULT CTabWnd::TabListMenu( POINT pt, BOOL bSel/* = TRUE*/, BOOL bFull/* = FALSE*/, BOOL bOtherGroup/* = TRUE*/ )
{
	bool bRepeat;

	if( bSel )
		bFull = m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bTab_ListFull;

	do
	{
		int i;
		int nGroup = 0;

		// タブメニュー用の情報を取得する
		auto pEditNode = CAppNodeManager::getInstance()->GetOpenedWindowArr(true);
		const auto nCount = static_cast<int>(pEditNode.size());
		if( 0 >= nCount )
			return 0L;

		// 自ウィンドウのグループ番号を調べる
		for( i = 0; i < nCount; i++ )
		{
			if( pEditNode[i].GetHwnd() == GetParentHwnd() )
			{
				nGroup = pEditNode[i].GroupId();
				break;
			}
		}
		if( i >= nCount ) {
			return 0L;
		}

		std::vector<TabMenuEntry> pData;
		pData.reserve(pEditNode.size());
		const bool sorted = m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bSortTabList;
		const auto appendGroup = [&](bool sameGroup) {
			const auto first = pData.size();
			for (int index = 0; index < nCount; ++index) {
				auto& node = pEditNode[index];
				if ((node.GroupId() == nGroup) != sameGroup) continue;
				if (node.IsClosing()) continue; // このあとすぐに閉じるウィンドウなのでタブ表示しない
				WCHAR label[_MAX_PATH]{};
				GetTabName(&node, bFull, TRUE, label, static_cast<int>(std::size(label)));
				pData.emplace_back(node.GetHwnd(), index, GetImageIndex(&node), label);
			}
			// 表示文字でソートする
			if (sorted) std::sort(pData.begin() + first, pData.end());
		};

		// 自グループのウィンドウ一覧情報を作成する
		appendGroup(true);
		const auto nSelfTab = static_cast<int>(pData.size());
		// 他グループのウィンドウ一覧情報を作成する
		appendGroup(false);
		const auto nTab = static_cast<int>(pData.size());

		// メニューを作成する
		// 2007.02.28 ryoji 表示切替をメニューに追加
		int iMenuSel = -1;
		cxx::ResourceHolder<&::DestroyMenu> hMenu(::CreatePopupMenu());
		if (!hMenu) return 0L;
		for (i = 0; i < nSelfTab; ++i) {
			if (!pData[i].Insert(hMenu, i, m_hIml != nullptr)) return 0L;
			if (pData[i].Window() == GetParentHwnd()) iMenuSel = i;
		}

		// 自ウィンドウに対応するメニューをチェック状態にする
		if( iMenuSel >= 0 )
		{
			::CheckMenuRadioItem( hMenu, 0, nSelfTab - 1, iMenuSel, MF_BYPOSITION );
		}

		// 他グループのウィンドウ一覧を追加する
		if( nTab > nSelfTab )
		{
			if( bOtherGroup )
			{
				for( i = nSelfTab; i < nTab; i++ )
				{
					if (!pData[i].Insert(hMenu, i, m_hIml != nullptr)) return 0L;
				}
			}
			else
			{
				::InsertMenu( hMenu, nSelfTab, MF_BYPOSITION, 101, LS(STR_TABWND_SHOWALL) );
			}
			::InsertMenu( hMenu, nSelfTab, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);	// セパレータ
		}

		// 表示切替メニューを追加する
		if( bSel )
		{
			::InsertMenu( hMenu, 0, MF_BYPOSITION | MF_STRING, 100, bFull? LS(STR_TABWND_SHOWTABNAME): LS(STR_TABWND_SHOWPATHNAME) );
			::InsertMenu( hMenu, 1, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);	// セパレータ
		}

		// メニューを表示する
		// 2006.04.21 ryoji マルチモニタ対応の修正
		RECT rcWork;
		GetMonitorWorkRect( pt, &rcWork );	// モニタのワークエリア
		int nId = ::TrackPopupMenu( hMenu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_LEFTBUTTON | TPM_RETURNCMD,
									( pt.x > rcWork.left )? pt.x: rcWork.left,
									( pt.y < rcWork.bottom )? pt.y: rcWork.bottom,
									0, GetHwnd(), nullptr);
		hMenu.reset(nullptr);

		// メニュー選択されたタブのウインドウをアクティブにする
		bRepeat = false;
		if( 100 == nId )	// 表示切替
		{
			bFull = !bFull;
			bRepeat = true;
		}
		else if( 101 == nId )
		{
			bOtherGroup = !bOtherGroup;
			bRepeat = true;
		}
		else if( IDM_SELWINDOW <= nId && nId < IDM_SELWINDOW + nTab )
		{
			ActivateFrameWindow( pData[nId - IDM_SELWINDOW].Window() );
		}

	} while( bRepeat );

	if( bSel )
		m_owner.GetShareData()->EditCommonSettings().m_sTabBar.m_bTab_ListFull = bFull;

	return 0L;
}

/** 次のグループの先頭ウィンドウを探す
	@date 2007.06.20 ryoji 新規作成
*/
cxx::WindowMessage::Handle CTabWnd::GetNextGroupWnd( void )
{
	cxx::WindowMessage::Handle hwndRet = nullptr;

	if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWnd && !m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWndMultiWin )
	{
		int i;
		int n;

		auto pWndArr = CAppNodeManager::getInstance()->GetOpenedWindowArr(false, true);	// グループ番号順ソート
		n = static_cast<int>(pWndArr.size());
		if( 0 == n )
			return nullptr;
		for( i = 0; i < n; i++ )
		{
			if( pWndArr[i].GetHwnd() == GetParentHwnd() )
				break;
		}
		if( i < n )
		{
			int j;
			for( j = i + 1; j < n; j++ )
			{
				if( pWndArr[j].GroupId() != pWndArr[i].GroupId() )
				{
					hwndRet = EditNode::GetSafeHwnd(CAppNodeGroupHandle(pWndArr[j].GetHwnd()).GetTopEditNode());
					break;
				}
			}
			if( j >= n )
			{
				for( j = 0; j < i; j++ )
				{
					if( pWndArr[j].GroupId() != pWndArr[i].GroupId() )
					{
						hwndRet = EditNode::GetSafeHwnd(CAppNodeGroupHandle(pWndArr[j].GetHwnd()).GetTopEditNode());
						break;
					}
				}
			}
		}
	}

	return hwndRet;
}

/** 前のグループの先頭ウィンドウを探す
	@date 2007.06.20 ryoji 新規作成
*/
cxx::WindowMessage::Handle CTabWnd::GetPrevGroupWnd( void )
{
	cxx::WindowMessage::Handle hwndRet = nullptr;
	if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWnd && !m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWndMultiWin )
	{
		int i;
		int n;

		auto pWndArr = CAppNodeManager::getInstance()->GetOpenedWindowArr(false, true);	// グループ番号順ソート
		n = static_cast<int>(pWndArr.size());
		if( 0 == n )
			return nullptr;
		for( i = 0; i < n; i++ )
		{
			if( pWndArr[i].GetHwnd() == GetParentHwnd() )
				break;
		}
		if( i < n )
		{
			int j;
			for( j = i - 1; j >= 0; j-- )
			{
				if( pWndArr[j].GroupId() != pWndArr[i].GroupId() )
				{
					hwndRet = EditNode::GetSafeHwnd(CAppNodeGroupHandle(pWndArr[j].GetHwnd()).GetTopEditNode());
					break;
				}
			}
			if( j < 0 )
			{
				for( j = n - 1; j > i; j-- )
				{
					if( pWndArr[j].GroupId() != pWndArr[i].GroupId() )
					{
						hwndRet = EditNode::GetSafeHwnd(CAppNodeGroupHandle(pWndArr[j].GetHwnd()).GetTopEditNode());
						break;
					}
				}
			}
		}
	}

	return hwndRet;
}

/** 次のグループをアクティブにする
	@date 2007.06.20 ryoji 新規作成
*/
void CTabWnd::NextGroup( void )
{
	cxx::WindowMessage::Handle hWnd = GetNextGroupWnd();
	if( hWnd )
	{
		ActivateFrameWindow( hWnd );
	}
}

/** 前のグループをアクティブにする
	@date 2007.06.20 ryoji 新規作成
*/
void CTabWnd::PrevGroup( void )
{
	cxx::WindowMessage::Handle hWnd = GetPrevGroupWnd();
	if( hWnd )
	{
		ActivateFrameWindow( hWnd );
	}
}

/** タブを右に移動する
	@date 2007.06.20 ryoji 新規作成
*/
void CTabWnd::MoveRight( void )
{
	if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWnd )
	{
		int nIndex = FindTabIndexByHWND( GetParentHwnd() );
		if( -1 != nIndex )
		{
			int nCount = TabCtrl_GetItemCount( m_hwndTab );
			if( nCount - 1 > nIndex )
			{
				if( ReorderTab( nIndex, nIndex + 1 ) ){
					BroadcastRefreshToGroup();
				}
			}
		}
	}
}

/** タブを左に移動する
	@date 2007.06.20 ryoji 新規作成
*/
void CTabWnd::MoveLeft( void )
{
	if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWnd )
	{
		int nIndex = FindTabIndexByHWND( GetParentHwnd() );
		if( -1 != nIndex )
		{
			if( 0 < nIndex )
			{
				if( ReorderTab( nIndex, nIndex - 1 ) ){
					BroadcastRefreshToGroup();
				}
			}
		}
	}
}

/** 新規グループを作成する（現在のグループから分離）
	@date 2007.06.20 ryoji 新規作成
	@date 2007.11.30 ryoji 最大化時の分離対応
*/
void CTabWnd::Separate( void )
{
	if( m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWnd && !m_owner.GetShareData()->CommonSettings().m_sTabBar.m_bDispTabWndMultiWin )
	{
		RECT rc;
		POINT ptSrc;
		POINT ptDst;
		RECT rcWork;

		::GetWindowRect( GetParentHwnd(), &rc );
		if( ::IsZoomed( GetParentHwnd() ) )
		{
			ptSrc.x = ptDst.x = ( rc.left + rc.right ) / 2;
			ptSrc.y = ptDst.y = ( rc.top + rc.bottom ) / 2;
		}
		else
		{
			ptSrc.x = rc.left;
			ptSrc.y = rc.top;
			const int cy = ::GetSystemMetrics( SM_CYCAPTION );
			rc.left += cy;
			rc.right += cy;
			rc.top += cy;
			rc.bottom += cy;
			GetMonitorWorkRect( GetParentHwnd(), &rcWork );
			if( rc.bottom > rcWork.bottom ){
				rc.top -= (rc.bottom - rcWork.bottom);
				rc.bottom = rcWork.bottom;
			}
			if( rc.right > rcWork.right ){
				rc.left -= (rc.right - rcWork.right);
				rc.right = rcWork.right;
			}
			if( rc.top < rcWork.top ){
				rc.bottom += (rcWork.top - rc.top);
				rc.top = rcWork.top;
			}
			if( rc.left < rcWork.left ){
				rc.right += (rcWork.left - rc.left);
				rc.left = rcWork.left;
			}
			ptDst.x = rc.left;
			ptDst.y = rc.top;
		}

		SeparateGroup( GetParentHwnd(), nullptr, ptSrc, ptDst );
	}
}

/** 次のグループに移動する（現在のグループから分離、結合）
	@date 2007.06.20 ryoji 新規作成
*/
void CTabWnd::JoinNext( void )
{
	cxx::WindowMessage::Handle hWnd = GetNextGroupWnd();
	if( hWnd )
	{
		POINT ptSrc;
		POINT ptDst;
		ptSrc.x = ptSrc.y = ptDst.x = ptDst.y = 0;
		SeparateGroup( GetParentHwnd(), hWnd, ptSrc, ptDst );
	}
}

/** 前のグループに移動する（現在のグループから分離、結合）
	@date 2007.06.20 ryoji 新規作成
*/
void CTabWnd::JoinPrev( void )
{
	cxx::WindowMessage::Handle hWnd = GetPrevGroupWnd();
	if( hWnd )
	{
		POINT ptSrc;
		POINT ptDst;
		ptSrc.x = ptSrc.y = ptDst.x = ptDst.y = 0;
		SeparateGroup( GetParentHwnd(), hWnd, ptSrc, ptDst );
	}
}

/*! サイズボックスの表示／非表示切り替え */
void CTabWnd::SizeBox_ONOFF( bool bSizeBox )
{
	RECT		rc;
	::GetWindowRect( GetHwnd(), &rc );
	if( m_bSizeBox == bSizeBox ){
		return;
	}
	if( m_bSizeBox ){
		::DestroyWindow( m_hwndSizeBox );
		m_hwndSizeBox = nullptr;
		m_bSizeBox = false;
		OnSize();
	}else{
		m_hwndSizeBox = ::CreateWindowEx(
			0L, 						/* no extended styles			*/
			WC_SCROLLBAR,				/* scroll bar control class		*/
			nullptr,						/* text for window title bar	*/
			WS_VISIBLE | WS_CHILD | SBS_SIZEBOX | SBS_SIZEGRIP, /* scroll bar styles */
			0,							/* horizontal position			*/
			0,							/* vertical position			*/
			200,						/* width of the scroll bar		*/
			CW_USEDEFAULT,				/* default height				*/
			GetHwnd(), 				/* handle of main window		*/
			(HMENU) nullptr,				/* no menu for a scroll bar 	*/
			GetAppInstance(),				/* instance owning this window	*/
			(LPVOID) nullptr			/* pointer not needed				*/
		);
		::ShowWindow( m_hwndSizeBox, SW_SHOW );
		m_bSizeBox = true;
		OnSize();
	}
	return;
}
