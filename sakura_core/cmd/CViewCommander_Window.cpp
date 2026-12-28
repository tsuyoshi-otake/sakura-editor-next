/*!	@file
@brief CViewCommanderクラスのコマンド(ウィンドウ系)関数群

	2012/12/15	CViewCommander.cpp,CViewCommander_New.cppから分離
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000-2001, jepro
	Copyright (C) 2001, MIK
	Copyright (C) 2002, YAZAKI, genta, MIK
	Copyright (C) 2003, MIK, genta
	Copyright (C) 2004, Moca, genta, crayonzen, Kazika
	Copyright (C) 2006, genta, ryoji, maru
	Copyright (C) 2007, ryoji, genta
	Copyright (C) 2008, syat
	Copyright (C) 2009, syat
	Copyright (C) 2010, Moca
	Copyright (C) 2018-2026, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holders to use this code for other purpose.
*/

#include "StdAfx.h"
#include "CViewCommander.h"
#include "cxx/WindowMessage.hpp"
#include "CViewCommander_inline.h"

#include <algorithm>
#include <span>
#include <utility>
#include <vector>

#include "_main/CControlTray.h"
#include "util/os.h"
#include "env/CSakuraEnvironment.h"
#include "env/CShareData.h"
#include "config/system_constants.h"

/*!
 * @brief 上下に分割
 *
 * @date 2000/09/17 jepro 説明の「縦」を「上下に」に変更
 */
void CViewCommander::Command_SPLIT_V()
{
	GetEditWindow()->m_cSplitterWnd.VSplitOnOff();
}

/*!
 * @brief 左右に分割
 *
 * @date 2000/09/17 jepro 説明の「横」を「左右に」に変更
 */
void CViewCommander::Command_SPLIT_H()
{
	GetEditWindow()->m_cSplitterWnd.HSplitOnOff();
}

/*!
 * @brief 縦横に分割
 *
 * @date 2000/09/17 jepro 説明に「に」を追加
 */
void CViewCommander::Command_SPLIT_VH()
{
	GetEditWindow()->m_cSplitterWnd.VHSplitOnOff();
}

// A macro may switch the foreground window. Target the frame that owns
// the command's view, just as for the splitter above.
void CViewCommander::ShowEditorWindow(int showCommand)
{
	if (const auto hwnd = GetEditWindow()->GetHwnd()) ::ShowWindow(hwnd, showCommand);
}

/* ウィンドウを閉じる */
void CViewCommander::Command_WINCLOSE( void )
{
	// MYWM_CLOSE keeps the next-tab handoff on the initiating frame.
	const auto frame = GetEditWindow()->GetHwnd();
	if (!frame) return;
	const auto nextTab = CAppNodeManager::getInstance()->GetNextTab(frame);
	::PostMessage(frame, MYWM_CLOSE, 0, cxx::WindowMessage::ToLong(nextTab));
	return;
}

/* すべてのウィンドウを閉じる */	//Oct. 7, 2000 jepro 「編集ウィンドウの全終了」という説明を左記のように変更
void CViewCommander::Command_FILECLOSEALL( void )
{
	int nGroup = CAppNodeGroupHandle( GetMainWindow() );
	CControlTray::CloseAllEditor( TRUE, GetMainWindow(), FALSE, nGroup );	// 2006.12.25, 2007.02.13 ryoji 引数追加
	return;
}

/* このタブ以外を閉じる */	// 2008.11.22 syat
// 2009.12.26 syat このウィンドウ以外を閉じるとの兼用化
void CViewCommander::Command_TAB_CLOSEOTHER( void )
{
	auto editors = CAppNodeManager::getInstance()->GetOpenedWindowArr(true);
	if (editors.empty()) return;
	const auto owner = GetMainWindow();
	int group = 0;
	std::erase_if(editors, [&](const EditNode& node) {
		if (node.GetHwnd() != owner) return false;
		group = node.GroupId();
		return true;
	});
	CAppNodeGroupHandle(group).RequestCloseEditor(editors, FALSE, TRUE, owner);
	return;
}

/*!	@brief ウィンドウ一覧ポップアップ表示処理（ファイル名のみ）
	@date  2006.03.23 fon 新規作成
	@date  2006.05.19 genta コマンド実行要因を表す引数追加
	@date  2007.07.07 genta コマンド実行要因の値を変更
*/
void CViewCommander::Command_WINLIST( int nCommandFrom )
{
	//ウィンドウ一覧をポップアップ表示する
	GetEditWindow()->PopupWinList(( nCommandFrom & FA_FROMKEYBOARD ) != FA_FROMKEYBOARD );
	// 2007.02.27 ryoji アクセラレータキーからでなければマウス位置に
}

/*! ウィンドウ一覧表示
*/
void CViewCommander::Command_DLGWINLIST( void )
{
	DWORD dwPid;
	const auto hwnd = GetEditWindow()->GetShareData()->Endpoints().TrayWindow();
	::GetWindowThreadProcessId(hwnd, &dwPid);
	::AllowSetForegroundWindow(dwPid);
	::PostMessage(hwnd, MYWM_DLGWINLIST, 0, 0);
}

/*!	@brief 重ねて表示

	@date 2002.01.08 YAZAKI 「左右に並べて表示」すると、
		裏で最大化されているエクスプローラが「元の大きさ」になるバグ修正。
	@date 2003.06.12 MIK タブウインドウ時は動作しないように
	@date 2004.03.19 crayonzen カレントウィンドウを最後に配置．
		ウィンドウが多い場合に2周目以降は右にずらして配置．
	@date 2004.03.20 genta Z-Orderの上から順に並べていくように．(SetWindowPosを利用)
	@date 2007.06.20 ryoji タブモードは解除せずグループ単位で並べる
*/
void CViewCommander::Command_CASCADE( void )
{
	// ワーク領域の計算、全ウィンドウの復元、Z 順の配置を別々に行う。
	// 途中でメッセージ処理が走っても、配置先と座標の組を取り違えない。
	class CascadeTarget final {
	public:
		explicit CascadeTarget(cxx::WindowMessage::Handle window) noexcept : m_window(window) {}
		void SetOrigin(int x, int y) noexcept { m_origin = { x, y }; }
		void Restore() const { ::ShowWindow(m_window, SW_RESTORE | SW_SHOWNA); }
		void PlaceBelow(const CascadeTarget* above, int width, int height) const
		{
			::SetWindowPos(m_window, above ? above->m_window : HWND_TOP,
				m_origin.x, m_origin.y, width, height, above ? SWP_NOACTIVATE : 0);
		}

	private:
		const cxx::WindowMessage::Handle m_window;
		POINT m_origin{};
	};

	const auto nodes = CAppNodeManager::getInstance()->GetOpenedWindowArr(true, true);
	const auto active = GetEditWindow()->GetHwnd();
	std::vector<CascadeTarget> targets;
	targets.reserve(nodes.size());
	bool includeActive = false;
	for (const auto& node : nodes) {
		const auto hwnd = node.GetHwnd();
		if (::IsIconic(hwnd) || !::IsWindowVisible(hwnd)) continue;
		// Mar. 20, 2004 genta 現在のウィンドウは末尾に挿入する。
		if (hwnd == active) includeActive = true;
		else targets.emplace_back(hwnd);
	}
	if (includeActive) targets.emplace_back(active);
	if (targets.empty()) return;

	//	デスクトップサイズを得る
	RECT	rcDesktop;
	//	May 01, 2004 genta マルチモニタ対応
	::GetMonitorWorkRect( m_pCommanderView->GetHwnd(), &rcDesktop );

	int width = (rcDesktop.right - rcDesktop.left ) * 4 / 5; // Mar. 9, 2003 genta 整数演算のみにする
	int height = (rcDesktop.bottom - rcDesktop.top ) * 4 / 5;
	int w_delta = ::GetSystemMetrics(SM_CXSIZEFRAME) + ::GetSystemMetrics(SM_CXSIZE);
	int h_delta = ::GetSystemMetrics(SM_CYSIZEFRAME) + ::GetSystemMetrics(SM_CYSIZE);
	int w_offset = rcDesktop.left; //Mar. 19, 2004 crayonzen 絶対値だとエクスプローラーのウィンドウに重なるので
	int h_offset = rcDesktop.top; //初期値をデスクトップ内に収める。

	// -----------------------------------------
	//	座標計算
	//
	//	Mar. 19, 2004 crayonzen
	//		左上をデスクトップ領域に合わせる(タスクバーが上・左にある場合のため)．
	//		ウィンドウが右下からはみ出たら左上に戻るが，
	//		2周目以降は開始位置を右にずらしてアイコンが見えるようにする．
	//
	//	Mar. 20, 2004 genta ここでは計算値を保管するだけでウィンドウの再配置は行わない
	// -----------------------------------------

	int roundtrip = 0; //２度目の描画以降で使用するカウント
	int sw_offset = w_delta; //右スライドの幅

	for (auto& target : targets) {
		if (w_offset + width > rcDesktop.right || h_offset + height > rcDesktop.bottom){
			++roundtrip;
			if ((rcDesktop.right - rcDesktop.left) - sw_offset * roundtrip < width){
				//	これ以上右にずらせないときはしょうがないから左上に戻る
				roundtrip = 0;
			}
			//	ウィンドウ領域の左上にセット
			//	craonzen 初期値修正(２度目以降の描画で少しづつスライド)
			w_offset = rcDesktop.left + sw_offset * roundtrip;
			h_offset = rcDesktop.top;
		}

		target.SetOrigin(w_offset, h_offset);

		w_offset += w_delta;
		h_offset += h_delta;
	}

	// -----------------------------------------
	//	最大化/非表示解除
	//	最大化されたウィンドウを元に戻す．これがないと，最大化ウィンドウが
	//	最大化状態のまま並び替えられてしまい，その後最大化動作が変になる．
	//
	//	Sep. 04, 2004 genta
	// -----------------------------------------
	for (const auto& target : targets) target.Restore();

	// -----------------------------------------
	//	ウィンドウ配置
	//
	//	Mar. 20, 2004 genta APIを素直に使ってZ-Orderの上から下の順で並べる．
	// -----------------------------------------

	const CascadeTarget* above = nullptr;
	for (auto it = targets.rbegin(); it != targets.rend(); ++it) {
		it->PlaceBelow(above, width, height);
		above = &*it;
	}
}

// 上下・左右のいずれも同じ対象を同じ順序で並べ、操作元にフォーカスを戻す。
void CViewCommander::TileEditorWindows(TileDirection direction)
{
	const auto nodes = CAppNodeManager::getInstance()->GetOpenedWindowArr(true, true);
	if (nodes.empty()) return;

	const auto active = GetEditWindow()->GetHwnd();
	RECT desktop{};
	::GetMonitorWorkRect(m_pCommanderView->GetHwnd(), &desktop);

	std::vector<cxx::WindowMessage::Handle> windows;
	windows.reserve(nodes.size());
	for (const auto& node : nodes) {
		const auto hwnd = node.GetHwnd();
		if (::IsIconic(hwnd) || !::IsWindowVisible(hwnd)) continue;
		windows.push_back(hwnd);
		// Jul. 28, 2002 genta 現在のウィンドウと先頭だけを入れ替える。
		if (hwnd == active) std::swap(windows.front(), windows.back());
	}
	if (windows.empty()) return;

	const int count = static_cast<int>(windows.size());
	const bool rows = direction == TileDirection::Rows;
	const int width = (desktop.right - desktop.left) / (rows ? 1 : count);
	const int height = (desktop.bottom - desktop.top) / (rows ? count : 1);
	for (int i = 0; i < count; ++i) {
		::ShowWindow(windows[i], SW_RESTORE);
		::SetWindowPos(windows[i], nullptr,
			desktop.left + (rows ? 0 : width * i), desktop.top + (rows ? height * i : 0),
			width, height, SWP_NOOWNERZORDER | SWP_NOZORDER);
	}
	::SetFocus(windows.front()); // Aug. 17, 2002 MIK
}

//Start 2004.07.14 Kazika 追加
/*!	@brief 結合して表示

	タブウィンドウの結合、非結合を切り替えるコマンドです。
	[共通設定]->[ウィンドウ]->[タブ表示 まとめない]の切り替えと同じです。
	@author Kazika
	@date 2004.07.14 Kazika 新規作成
	@date 2007.06.20 ryoji GetDllShareData().m_TabWndWndplの廃止，グループIDリセット
*/
void CViewCommander::Command_BIND_WINDOW( void )
{
	//タブモードであるならば
	if (m_pCommanderView->ViewSettings().m_sTabBar.m_bDispTabWnd)
	{
		//タブウィンドウの設定を変更
		auto& multiWindow = GetEditWindow()->GetShareData()->EditCommonSettings().m_sTabBar.m_bDispTabWndMultiWin;
		multiWindow = !multiWindow;

		// まとめるときは WS_EX_TOPMOST 状態を同期する	// 2007.05.18 ryoji
		if( !m_pCommanderView->ViewSettings().m_sTabBar.m_bDispTabWndMultiWin )
		{
			GetEditWindow()->WindowTopMost(
				( (DWORD)::GetWindowLongPtr( GetEditWindow()->GetHwnd(), GWL_EXSTYLE ) & WS_EX_TOPMOST )? 1: 2
			);
		}

		//Start 2004.08.27 Kazika 変更
		//タブウィンドウの設定を変更をブロードキャストする
		CAppNodeManager::getInstance()->ResetGroupId();
		CAppNodeGroupHandle(0).PostMessageToAllEditors(
			MYWM_TAB_WINDOW_NOTIFY,						//タブウィンドウイベント
			cxx::WindowMessage::ToWord(m_pCommanderView->ViewSettings().m_sTabBar.m_bDispTabWndMultiWin ? TWNT_MODE_DISABLE : TWNT_MODE_ENABLE),//タブモード有効/無効化イベント
			cxx::WindowMessage::ToLong(GetEditWindow()->GetHwnd()),	//CEditWndのウィンドウハンドル
			m_pCommanderView->GetHwnd());									//自分自身
		//End 2004.08.27 Kazika
	}
}
//End 2004.07.14 Kazika

/* グループを閉じる */	// 2007.06.20 ryoji 追加
void CViewCommander::Command_GROUPCLOSE( void )
{
	if( m_pCommanderView->ViewSettings().m_sTabBar.m_bDispTabWnd && !m_pCommanderView->ViewSettings().m_sTabBar.m_bDispTabWndMultiWin ){
		int nGroup = CAppNodeGroupHandle( GetMainWindow() );
		CControlTray::CloseAllEditor( TRUE, GetMainWindow(), TRUE, nGroup );
	}
	return;
}

/* 次のグループ */			// 2007.06.20 ryoji
void CViewCommander::Command_NEXTGROUP( void )
{
	CTabWnd* pcTabWnd = &GetEditWindow()->m_cTabWnd;
	if( pcTabWnd->GetHwnd() == nullptr )
		return;
	pcTabWnd->NextGroup();
}

/* 前のグループ */			// 2007.06.20 ryoji
void CViewCommander::Command_PREVGROUP( void )
{
	CTabWnd* pcTabWnd = &GetEditWindow()->m_cTabWnd;
	if( pcTabWnd->GetHwnd() == nullptr )
		return;
	pcTabWnd->PrevGroup();
}

/* タブを右に移動 */		// 2007.06.20 ryoji
void CViewCommander::Command_TAB_MOVERIGHT( void )
{
	CTabWnd* pcTabWnd = &GetEditWindow()->m_cTabWnd;
	if( pcTabWnd->GetHwnd() == nullptr )
		return;
	pcTabWnd->MoveRight();
}

/* タブを左に移動 */		// 2007.06.20 ryoji
void CViewCommander::Command_TAB_MOVELEFT( void )
{
	CTabWnd* pcTabWnd = &GetEditWindow()->m_cTabWnd;
	if( pcTabWnd->GetHwnd() == nullptr )
		return;
	pcTabWnd->MoveLeft();
}

/* 新規グループ */			// 2007.06.20 ryoji
void CViewCommander::Command_TAB_SEPARATE( void )
{
	CTabWnd* pcTabWnd = &GetEditWindow()->m_cTabWnd;
	if( pcTabWnd->GetHwnd() == nullptr )
		return;
	pcTabWnd->Separate();
}

/* 次のグループに移動 */	// 2007.06.20 ryoji
void CViewCommander::Command_TAB_JOINTNEXT( void )
{
	CTabWnd* pcTabWnd = &GetEditWindow()->m_cTabWnd;
	if( pcTabWnd->GetHwnd() == nullptr )
		return;
	pcTabWnd->JoinNext();
}

/* 前のグループに移動 */	// 2007.06.20 ryoji
void CViewCommander::Command_TAB_JOINTPREV( void )
{
	CTabWnd* pcTabWnd = &GetEditWindow()->m_cTabWnd;
	if( pcTabWnd->GetHwnd() == nullptr )
		return;
	pcTabWnd->JoinPrev();
}

/* 左をすべて閉じる */		// 2008.11.22 syat
void CViewCommander::Command_TAB_CLOSELEFT( void )
{
	if( m_pCommanderView->ViewSettings().m_sTabBar.m_bDispTabWnd ){
		const auto editors = CAppNodeManager::getInstance()->GetOpenedWindowArr(true);
		if (editors.empty()) return;
		const auto owner = GetMainWindow();
		const auto self = std::ranges::find(editors, owner, &EditNode::GetHwnd);
		const auto group = self == editors.end() ? 0 : self->GroupId();
		const std::span<const EditNode> targets(editors.begin(), self);
		CAppNodeGroupHandle(group).RequestCloseEditor(targets, FALSE, TRUE, owner);
	}
	return;
}

/* 右をすべて閉じる */		// 2008.11.22 syat
void CViewCommander::Command_TAB_CLOSERIGHT( void )
{
	if( m_pCommanderView->ViewSettings().m_sTabBar.m_bDispTabWnd ){
		const auto editors = CAppNodeManager::getInstance()->GetOpenedWindowArr(true);
		if (editors.empty()) return;
		const auto owner = GetMainWindow();
		const auto self = std::ranges::find(editors, owner, &EditNode::GetHwnd);
		const auto group = self == editors.end() ? 0 : self->GroupId();
		const std::span<const EditNode> targets(self == editors.end() ? self : self + 1, editors.end());
		CAppNodeGroupHandle(group).RequestCloseEditor(targets, FALSE, TRUE, owner);
	}
	return;
}

//縦方向に最大化
void CViewCommander::Command_MAXIMIZE_V( void )
{
	const auto hwndFrame = GetEditWindow()->GetHwnd();
	RECT rcOrg{};
	RECT rcDesktop{};
	if (!hwndFrame || !::GetWindowRect(hwndFrame, &rcOrg)) return;
	//	May 01, 2004 genta マルチモニタ対応
	::GetMonitorWorkRect( hwndFrame, &rcDesktop );
	::SetWindowPos(
		hwndFrame, nullptr,
		rcOrg.left, rcDesktop.top,
		rcOrg.right - rcOrg.left, rcDesktop.bottom - rcDesktop.top,
		SWP_NOOWNERZORDER | SWP_NOZORDER
	);
	return;
}

//2001.02.10 Start by MIK: 横方向に最大化
//横方向に最大化
void CViewCommander::Command_MAXIMIZE_H( void )
{
	const auto hwndFrame = GetEditWindow()->GetHwnd();
	RECT rcOrg{};
	RECT rcDesktop{};
	if (!hwndFrame || !::GetWindowRect(hwndFrame, &rcOrg)) return;
	//	May 01, 2004 genta マルチモニタ対応
	::GetMonitorWorkRect( hwndFrame, &rcDesktop );
	::SetWindowPos(
		hwndFrame, nullptr,
		rcDesktop.left, rcOrg.top,
		rcDesktop.right - rcDesktop.left, rcOrg.bottom - rcOrg.top,
		SWP_NOOWNERZORDER | SWP_NOZORDER
	);
	return;
}
//2001.02.10 End: 横方向に最大化

/* すべて最小化 */	//	Sept. 17, 2000 jepro 説明の「全て」を「すべて」に統一
void CViewCommander::Command_MINIMIZE_ALL( void )
{
	// ウィンドウ操作が共有配列を変更し得るので、ロック中に順序を保った一覧を取得する。
	const auto windows = CAppNodeManager::getInstance()->GetOpenedWindowArr(false);
	for (const auto& node : windows) {
		const auto hwnd = node.GetHwnd();
		if (IsSakuraMainWindow(hwnd) && ::IsWindowVisible(hwnd)) {
			::ShowWindow(hwnd, SW_MINIMIZE);
		}
	}
}

/* 再描画 */
void CViewCommander::Command_REDRAW( void )
{
	/* フォーカス移動時の再描画 */
	m_pCommanderView->RedrawAll();
	return;
}

//アウトプットウィンドウ表示
void CViewCommander::Command_WIN_OUTPUT( void )
{
	// 2010.05.11 Moca CShareData::OpenDebugWindow()に統合
	// メッセージ表示ウィンドウをViewから親に変更
	// TraceOut経由ではCODE_UNICODE,こちらではCODE_SJISだったのを無指定に変更
	CShareData::getInstance()->OpenDebugWindow( GetMainWindow(), true );
	return;
}

//	from CViewCommander_New.cpp
/*!	@brief マクロ用アウトプットウインドウに表示
	@date 2006.04.26 maru 新規作成
*/
void CViewCommander::Command_TRACEOUT( const wchar_t* outputstr, int nLen, int nFlgOpt )
{
	if( outputstr == nullptr )
		return;

	// 0x01 ExpandParameterによる文字列展開有無
	if (nFlgOpt & 0x01) {
		wchar_t Buffer[2048];
		CSakuraEnvironment::ExpandParameter(outputstr, Buffer, 2047);
		CShareData::getInstance()->TraceOutString( Buffer );
	} else {
		CShareData::getInstance()->TraceOutString(outputstr, nLen);
	}

	// 0x02 改行コードの有無
	if ((nFlgOpt & 0x02) == 0) CShareData::getInstance()->TraceOutString( L"\r\n" );
}
