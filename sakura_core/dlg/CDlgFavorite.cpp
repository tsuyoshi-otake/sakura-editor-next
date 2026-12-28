/*!	@file
	@brief 履歴の管理ダイアログボックス

	@author MIK
	@date 2003.4.8
*/
/*
	Copyright (C) 2003, MIK
	Copyright (C) 2006, ryoji
	Copyright (C) 2010, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include <algorithm>
#include <numeric>
#include "CDlgFavorite.h"
#include "cxx/WindowMessage.hpp"
#include "dlg/CDlgInput1.h"
#include "env/DLLSHAREDATA.h"
#include "func/Funccode.h"
#include "util/shell.h"
#include "util/window.h"
#include "util/file.h"
#include "util/os.h"
#include "util/input.h"
#include "apiwrap/StdControl.h"
#include "CSelectLang.h"
#include "sakura_rc.h"
#include "sakura.hh"
#include "config/system_constants.h"

const DWORD p_helpids[] = {
	IDC_TAB_FAVORITE,				HIDC_TAB_FAVORITE,				//タブ
	IDC_LIST_FAVORITE_FILE,			HIDC_LIST_FAVORITE_FILE,		//ファイル
	IDC_LIST_FAVORITE_FOLDER,		HIDC_LIST_FAVORITE_FOLDER,		//フォルダー
	IDC_LIST_FAVORITE_EXCEPTMRU,	HIDC_LIST_FAVORITE_EXCEPTMRU,	//MRU除外
	IDC_LIST_FAVORITE_SEARCH,		HIDC_LIST_FAVORITE_SEARCH,		//検索
	IDC_LIST_FAVORITE_REPLACE,		HIDC_LIST_FAVORITE_REPLACE,		//置換
	IDC_LIST_FAVORITE_GREP_FILE,	HIDC_LIST_FAVORITE_GREPFILE,	//GREPファイル
	IDC_LIST_FAVORITE_GREP_FOLDER,	HIDC_LIST_FAVORITE_GREPFOLDER,	//GREPフォルダー
	IDC_LIST_FAVORITE_CMD,			HIDC_LIST_FAVORITE_CMD,			//コマンド
	IDC_LIST_FAVORITE_CUR_DIR,		HIDC_LIST_FAVORITE_CUR_DIR,		//カレントディレクトリ
//	IDC_STATIC_BUTTONS,				-1,
	IDC_BUTTON_CLEAR,				HIDC_BUTTON_FAVORITE_CLEAR,		//すべて	// 2006.10.10 ryoji
	IDC_BUTTON_DELETE_NOFAVORATE,   HIDC_BUTTON_FAVORITE_DELETE_NOFAVORATE,  //お気に入り以外
	IDC_BUTTON_DELETE_NOTFOUND,		HIDC_BUTTON_FAVORITE_DELETE_NOTFOUND		,  //存在しない項目
	IDC_BUTTON_DELETE_SELECTED,     HIDC_BUTTON_FAVORITE_DELETE_SELECTED,    //選択項目
	IDC_BUTTON_ADD_FAVORITE,        HIDC_BUTTON_ADD_FAVORITE,		// 追加
	IDOK,							HIDC_FAVORITE_IDOK,				//閉じる
	IDC_BUTTON_HELP,				HIDC_BUTTON_FAVORITE_HELP,		//ヘルプ
//	IDC_STATIC_FAVORITE_MSG,		-1,
	0, 0
};

static const SAnchorList anchorList[] = {
	{IDC_TAB_FAVORITE,              ANCHOR_LEFT_RIGHT},
	{IDC_STATIC_BUTTONS,			ANCHOR_BOTTOM},
	{IDC_BUTTON_CLEAR, 				ANCHOR_BOTTOM},
	{IDC_BUTTON_DELETE_NOFAVORATE,	ANCHOR_BOTTOM},
	{IDC_BUTTON_DELETE_NOTFOUND,	ANCHOR_BOTTOM},
	{IDC_BUTTON_DELETE_SELECTED,	ANCHOR_BOTTOM},
	{IDC_BUTTON_ADD_FAVORITE, 		ANCHOR_BOTTOM},
	{IDOK, 							ANCHOR_BOTTOM},
	{IDC_BUTTON_HELP, 				ANCHOR_BOTTOM},
	{IDC_STATIC_FAVORITE_MSG, 		ANCHOR_BOTTOM},
};

static int FormatFavoriteColumn( WCHAR*, int, int , bool );
// List controls store an index into the captured history, independent of
// display order. The mapping can change during a nested dialog.
void CDlgFavorite::FavoriteInfo::Capture()
{
	m_nViewCount = m_recent.GetViewCount();
	const int count = std::min(m_recent.GetItemCount(), m_recent.GetArrayCount());
	m_rows.clear();
	if (count <= 0) return;
	m_rows.reserve(count);
	for (int i = 0; i < count; ++i) {
		const auto* text = m_recent.GetItemText(i);
		m_rows.emplace_back(text ? text : L"");
	}
}

bool CDlgFavorite::FavoriteInfo::Matches(int index) const
{
	if (index < 0 || index >= Size() || index >= m_recent.GetItemCount()) return false;
	const auto* text = m_recent.GetItemText(index);
	return text && m_rows[index] == text;
}

bool CDlgFavorite::FavoriteInfo::Changed() const
{
	if (m_nViewCount != m_recent.GetViewCount() || Size() != m_recent.GetItemCount()) return true;
	for (int i = 0; i < Size(); ++i) {
		if (!Matches(i)) return true;
	}
	return false;
}

int CDlgFavorite::FavoriteInfo::RecordIndex(cxx::WindowMessage::Handle list, int row) const
{
	if (!list || row < 0) return -1;
	LVITEMW item{};
	item.mask = LVIF_PARAM;
	item.iItem = row;
	if (!ListView_GetItem(list, &item) || item.lParam < 0 || item.lParam >= Size()) return -1;
	const auto index = static_cast<int>(item.lParam);
	return Matches(index) ? index : -1;
}

bool CDlgFavorite::FavoriteInfo::MatchesEditTarget(cxx::WindowMessage::Handle list, int row,
	int record, const std::wstring& original) const
{
	return record >= 0 && RecordIndex(list, row) == record && Text(record) == original;
}

CDlgFavorite::CDlgFavorite()
	: CDialog(true)
	, m_aFavoriteInfo{
		{ m_cRecentFile, LS(STR_DLGFAV_FILE), IDC_LIST_FAVORITE_FILE, HistoryKind::RecentPath },
		{ m_cRecentFolder, LS(STR_DLGFAV_FOLDER), IDC_LIST_FAVORITE_FOLDER, HistoryKind::RecentPath },
		{ m_cRecentExceptMRU, LS(STR_DLGFAV_FF_EXCLUDE), IDC_LIST_FAVORITE_EXCEPTMRU, HistoryKind::EditableText },
		{ m_cRecentSearch, LS(STR_DLGFAV_SEARCH), IDC_LIST_FAVORITE_SEARCH, HistoryKind::EditableText },
		{ m_cRecentReplace, LS(STR_DLGFAV_REPLACE), IDC_LIST_FAVORITE_REPLACE, HistoryKind::EditableText },
		{ m_cRecentGrepFile, LS(STR_DLGFAV_GREP_FILE), IDC_LIST_FAVORITE_GREP_FILE, HistoryKind::EditableText },
		{ m_cRecentGrepFolder, LS(STR_DLGFAV_GREP_FOLDER), IDC_LIST_FAVORITE_GREP_FOLDER, HistoryKind::Path },
		{ m_cRecentCmd, LS(STR_DLGFAV_EXT_COMMAND), IDC_LIST_FAVORITE_CMD, HistoryKind::EditableText },
		{ m_cRecentCurDir, LS(STR_DLGFAV_CURRENT_DIR), IDC_LIST_FAVORITE_CUR_DIR, HistoryKind::Path },
	}
	, m_nCurrentTab(0)
{
	m_szMsg[0] = L'\0';

	/* サイズ変更時に位置を制御するコントロール数 */
	static_assert( int(std::size(anchorList)) == int(std::size(m_rcItems)) );

	m_ptDefaultSize.x = -1;
	m_ptDefaultSize.y = -1;
}

CDlgFavorite::~CDlgFavorite()
{
	for( auto& tab : m_aFavoriteInfo ){
		tab.m_recent.Terminate();
	}
}

/* モーダルダイアログの表示 */
int CDlgFavorite::DoModal(HINSTANCE hInstance, cxx::WindowMessage::Handle hwndParent)
{
	return (int)CDialog::DoModal( hInstance, hwndParent, IDD_FAVORITE );
}

/* ダイアログデータの設定 */
void CDlgFavorite::SetData( void )
{
	int		nTab;

	for( nTab = 0; nTab < FAVORITE_INFO_MAX; nTab++ )
	{
		SetDataOne( nTab, 0 );
	}

	ApiWrap::DlgItem_SetText( GetHwnd(), IDC_STATIC_FAVORITE_MSG, L"" );

	UpdateUIState();

	return;
}

/* ダイアログデータの1つのタブの設定・更新
	@param nIndex       タブのIndex
	@param nLvItemIndex 選択・表示したいListViewのIndex。-1で選択しない
*/
void CDlgFavorite::SetDataOne( int nIndex, int nLvItemIndex )
{
	auto& tab = m_aFavoriteInfo[nIndex];
	const auto hwndList = GetItemHwnd(tab.m_nId);
	if (!hwndList) return;
	tab.Capture();
	ListView_DeleteAllItems(hwndList);
	for (int i = 0; i < tab.Size(); ++i) {
		WCHAR text[1024]{};
		FormatFavoriteColumn(text, int(std::size(text)), i, i < tab.ViewCount());
		LVITEMW item{};
		item.mask = LVIF_TEXT | LVIF_PARAM;
		item.pszText = text;
		item.iItem = i;
		item.lParam = i;
		const int row = ListView_InsertItem(hwndList, &item);
		if (row < 0) continue;
		auto_snprintf_s(text, std::size(text), L"%s", tab.Text(i).c_str());
		ListView_SetItemText(hwndList, row, 1, text);
		if (tab.HasFavorites()) ListView_SetCheckState(hwndList, row, tab.m_recent.IsFavorite(i));
	}
	tab.RestoreOrder(hwndList);
	const int nItemCount = ListView_GetItemCount(hwndList);
	int nNewFocus = -1;
	if( -1 != nLvItemIndex && nLvItemIndex < nItemCount )
	{
		nNewFocus = nLvItemIndex;
	}

	//アイテムがあってどれも非選択なら、要求に近いアイテム(先頭か末尾)を選択
	if( nItemCount > 0 && -1 != nLvItemIndex && nNewFocus == -1 )
	{
		nNewFocus = (0 < nLvItemIndex ? nItemCount - 1: 0);
	}

	if( -1 != nNewFocus )
	{
		ListView_SetItemState( hwndList, nNewFocus, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED );
		ListView_EnsureVisible( hwndList, nNewFocus, FALSE );
	}

	return;
}

/*! ダイアログデータを取得し、共有データのお気に入りを更新
	
	@retval TRUE 正常(今のところFALSEは返さない)
*/
int CDlgFavorite::GetData( void )
{
	int		nTab;

	for( nTab = 0; nTab < FAVORITE_INFO_MAX; nTab++ )
	{
		if( m_aFavoriteInfo[nTab].HasFavorites() )
		{
			GetFavorite( nTab );

			//リストを更新する。
			m_aFavoriteInfo[nTab].m_recent.UpdateView();
		}
	}

	return TRUE;
}

BOOL CDlgFavorite::OnInitDialog()
{
	const auto hwndDlg = GetHwnd();
	TCITEM		tcitem;
	LV_COLUMN	col;
	RECT		rc;
	int			nTab;

	EnableDialogNotifications();

	::GetWindowRect( hwndDlg, &rc );
	m_ptDefaultSize.x = rc.right - rc.left;
	m_ptDefaultSize.y = rc.bottom - rc.top;

	for( int i = 0; i < int(std::size(anchorList)); i++ ){
		GetItemClientRect( anchorList[i].id, m_rcItems[i] );
	}

	CreateSizeBox();
	CDialog::OnSize();

	RECT rcDialog = m_pShareData->CommonSettings().m_sOthers.m_rcFavoriteDialog;
	if( rcDialog.left != 0 ||
		rcDialog.bottom != 0 ){
		m_xPos = rcDialog.left;
		m_yPos = rcDialog.top;
		m_nWidth = rcDialog.right - rcDialog.left;
		m_nHeight = rcDialog.bottom - rcDialog.top;
	}

	//リストビューの表示位置を取得する。
	m_nCurrentTab = 0;
	const auto hwndBaseList = GetItemHwnd(m_aFavoriteInfo[0].m_nId);
	{
		rc.left = rc.top = rc.right = rc.bottom = 0;
		GetItemClientRect( m_aFavoriteInfo[0].m_nId, rc );
		m_rcListDefault = rc;
	}

	// ウィンドウのリサイズ
	SetDialogPosSize();

	const auto hwndTab = GetItemHwnd(IDC_TAB_FAVORITE);
	TabCtrl_DeleteAllItems( hwndTab );

	GetItemClientRect( m_aFavoriteInfo[0].m_nId, rc );

	// リストビューのItem/SubItem幅を計算
	std::wstring pszFavTest = LS( STR_DLGFAV_FAVORITE );
	WCHAR* pszFAVORITE_TEXT = const_cast<WCHAR*>(pszFavTest.c_str());
	const int nListViewWidthClient = rc.right - rc.left
		 - CTextWidthCalc::WIDTH_MARGIN_SCROLLBER - ::GetSystemMetrics(SM_CXVSCROLL);
	// 初期値は従来方式の%指定
	int nItemCx = nListViewWidthClient * 16 / 100;
	int nSubItem1Cx = nListViewWidthClient * 79 / 100;
	
	{
		// 適用されているフォントから算出
		CTextWidthCalc calc( hwndBaseList );
		calc.SetTextWidthIfMax( pszFAVORITE_TEXT, CTextWidthCalc::WIDTH_LV_HEADER );
		WCHAR szBuf[200];
		for(int i = 0; i < 40; i++ ){
			// 「M (非表示)」等の幅を求める
			FormatFavoriteColumn( szBuf, int(std::size(szBuf)), i, false);
			calc.SetTextWidthIfMax( szBuf, CTextWidthCalc::WIDTH_LV_ITEM_CHECKBOX );
		}
		
		if( 0 < calc.GetCx() ){
			nItemCx = calc.GetCx();
			nSubItem1Cx = nListViewWidthClient - nItemCx;
		}
	}

	for( nTab = 0; nTab < FAVORITE_INFO_MAX; nTab++ )
	{
		const auto hwndList = GetItemHwnd(m_aFavoriteInfo[nTab].m_nId);
		
		::MoveWindow( hwndList, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, FALSE );
		::ShowWindow( hwndList, SW_HIDE );

		col.mask     = LVCF_FMT | LVCF_WIDTH | LVCF_TEXT | LVCF_SUBITEM;
		col.fmt      = LVCFMT_LEFT;
		col.cx       = nItemCx;
		col.pszText  = pszFAVORITE_TEXT;
		col.iSubItem = 0;
		ListView_InsertColumn( hwndList, 0, &col );

		col.mask     = LVCF_FMT | LVCF_WIDTH | LVCF_TEXT | LVCF_SUBITEM;
		col.fmt      = LVCFMT_LEFT;
		col.cx       = nSubItem1Cx;
		col.pszText  = const_cast<WCHAR*>(m_aFavoriteInfo[nTab].m_strCaption.c_str());
		col.iSubItem = 1;
		ListView_InsertColumn( hwndList, 1, &col );

		/* 行選択 */
		auto lngStyle = ListView_GetExtendedListViewStyle( hwndList );
		lngStyle |= LVS_EX_FULLROWSELECT;
		if( m_aFavoriteInfo[nTab].HasFavorites() ) lngStyle |= LVS_EX_CHECKBOXES;
		ListView_SetExtendedListViewStyle( hwndList, lngStyle );

		/* タブ項目追加 */
		tcitem.mask = TCIF_TEXT;
		tcitem.pszText = const_cast<WCHAR*>(m_aFavoriteInfo[nTab].m_strCaption.c_str());
		TabCtrl_InsertItem( hwndTab, nTab, &tcitem );
	}

	::ShowWindow(hwndBaseList, SW_SHOW);
	TabCtrl_SetCurSel( hwndTab, m_nCurrentTab );
	//ChangeSlider( m_nCurrentTab );

	return CDialog::OnInitDialog();
}

BOOL CDlgFavorite::OnDestroy( void )
{
	CDialog::OnDestroy();
	RECT& rect = m_pShareData->EditCommonSettings().m_sOthers.m_rcFavoriteDialog;
	rect.left = m_xPos;
	rect.top = m_yPos;
	rect.right = rect.left + m_nWidth;
	rect.bottom = rect.top + m_nHeight;
	return TRUE;
}

BOOL CDlgFavorite::OnBnClicked( int wID )
{
	switch( wID )
	{
	case IDC_BUTTON_HELP:
		/* ヘルプ */
		MyWinHelp( GetHwnd(), HELP_CONTEXT, ::FuncID_To_HelpContextID( F_FAVORITE ) );	// 2006.10.10 ryoji MyWinHelpに変更に変更
		return TRUE;

	case IDOK:
		/* ダイアログデータの取得 */
		::EndDialog( GetHwnd(), (BOOL)GetData() );
		return TRUE;

	case IDCANCEL:
		// 2010.03.20 キャンセルを廃止。OKと同じにする。
		// [X]ボタンを押すと通過する
		::EndDialog( GetHwnd(), (BOOL)GetData() );
		return TRUE;

	// 2010.03.20 Moca 「お気に入り以外かすべて削除」選択メッセージボックスを廃止し
	//     それぞれのボタンに変更
	case IDC_BUTTON_CLEAR:
	case IDC_BUTTON_DELETE_NOFAVORATE:
	case IDC_BUTTON_DELETE_NOTFOUND: {
		const auto owner = GetHwnd();
		const int index = m_nCurrentTab;
		auto& tab = m_aFavoriteInfo[index];
		ApiWrap::DlgItem_SetText(owner, IDC_STATIC_FAVORITE_MSG, L"");
		if (wID == IDC_BUTTON_DELETE_NOFAVORATE && !tab.HasFavorites()) return TRUE;
		if (wID == IDC_BUTTON_DELETE_NOTFOUND && !tab.IsFilePath()) return TRUE;
		const auto prompt = wID == IDC_BUTTON_CLEAR ? STR_DLGFAV_CONF_DEL_FAV
			: wID == IDC_BUTTON_DELETE_NOFAVORATE ? STR_DLGFAV_CONF_DEL_NOTFAV : STR_DLGFAV_CONF_DEL_PATH;
		if (ConfirmMessage(owner, LS(prompt), tab.m_strCaption.c_str()) != IDYES) return TRUE;
		// 確認中に別タブへ切り替わっても、その履歴を削除しない。
		if (!GetHwnd() || GetHwnd() != owner || m_nCurrentTab != index) return TRUE;
		auto& recent = tab.m_recent;
		if (wID == IDC_BUTTON_CLEAR) {
			recent.DeleteAllItem();
		} else {
			GetFavorite(index);
			if (wID == IDC_BUTTON_DELETE_NOFAVORATE) {
				recent.DeleteItemsNoFavorite();
			} else {
				// 存在しないパスは末尾から削除する。
				for (int i = recent.GetItemCount() - 1; i >= 0; --i) {
					const auto* text = recent.GetItemText(i);
					std::vector<WCHAR> path(wcslen(text) + 2);
					auto_strcpy_s(path, text);
					CutLastYenFromDirectoryPath(path.data());
					if (!IsFileExists(path.data(), false)) recent.DeleteItem(i);
				}
			}
			recent.UpdateView();
		}
		RefreshListOne(index);
		UpdateUIState();
		return TRUE;
	}
	//選択項目の削除
	case IDC_BUTTON_DELETE_SELECTED:
		{
			DeleteSelected();
		}
		return TRUE;
	case IDC_BUTTON_ADD_FAVORITE:
		{
			AddItem();
		}
		return TRUE;
	default:
		break;
	}

	/* 基底クラスメンバ */
	return CDialog::OnBnClicked( wID );
}

BOOL CDlgFavorite::OnNotify(NMHDR* pNMHDR)
{
	const auto hwndTab = GetItemHwnd(IDC_TAB_FAVORITE);
	if (hwndTab && pNMHDR->hwndFrom == hwndTab) {
		if (pNMHDR->code == TCN_SELCHANGE) {
			TabSelectChange(false);
			return TRUE;
		}
	} else {
		auto& tab = m_aFavoriteInfo[m_nCurrentTab];
		const auto hwndList = GetItemHwnd(tab.m_nId);
		if (hwndList && hwndList == pNMHDR->hwndFrom) {
			switch (pNMHDR->code) {
			case NM_DBLCLK:
				EditItem();
				return TRUE;
			case NM_RCLICK:
				{
					POINT po;
					if( 0 != GetCursorPos( &po ) ){
						RightMenu( po );
					}
				}
				return TRUE;

			// ListViewヘッダークリック:ソートする
			case LVN_COLUMNCLICK:
				tab.Sort(hwndList, reinterpret_cast<const NMLISTVIEW*>(pNMHDR)->iSubItem);
				return TRUE;
			
			// ListViewでDeleteキーが押された:削除
			case LVN_KEYDOWN:
			{
				const WORD key = reinterpret_cast<const NMLVKEYDOWN*>(pNMHDR)->wVKey;
				switch (key)
				{
				case VK_DELETE:
					DeleteSelected();
					return TRUE;
				case VK_APPS:
					{
						POINT po;
						RECT rc;
						::GetWindowRect( hwndList, &rc );
						po.x = rc.left;
						po.y = rc.top;
						RightMenu( po );
					}
					return TRUE;
				default:
					break;
				}
				if ((key == VK_NEXT || key == VK_PRIOR) && getCtrlKeyState() == _CTRL) {
					const int step = key == VK_NEXT ? 1 : -1;
					const int next = (m_nCurrentTab + step + FAVORITE_INFO_MAX) % FAVORITE_INFO_MAX;
					TabCtrl_SetCurSel(hwndTab, next);
					TabSelectChange(true);
					return FALSE;
				}
				break;
			}
			default:
				break;
			}
		}
	}

	/* 基底クラスメンバ */
	return CDialog::OnNotify(pNMHDR);
}

void CDlgFavorite::TabSelectChange(bool bSetFocus)
{
	ApiWrap::DlgItem_SetText( GetHwnd(), IDC_STATIC_FAVORITE_MSG, L"" );
	const int index = TabCtrl_GetCurSel(GetItemHwnd(IDC_TAB_FAVORITE));
	if (index < 0 || index >= FAVORITE_INFO_MAX) return;
	const auto next = GetItemHwnd(m_aFavoriteInfo[index].m_nId);
	if (!next) return;
	if (index != m_nCurrentTab) {
		const auto previous = GetItemHwnd(m_aFavoriteInfo[m_nCurrentTab].m_nId);
		m_nCurrentTab = index;
		::ShowWindow(next, SW_SHOW);
		::ShowWindow(previous, SW_HIDE);
	}
	if (bSetFocus) ::SetFocus(next);
	UpdateUIState();
}

BOOL CDlgFavorite::OnActivate(bool active)
{
	if (!active) return FALSE;
	RefreshList();
	ApiWrap::DlgItem_SetText(GetHwnd(), IDC_STATIC_FAVORITE_MSG, m_szMsg);
	return TRUE;
}

LPVOID CDlgFavorite::GetHelpIdTable( void )
{
	return (LPVOID)p_helpids;
}

/*
	リストを更新する。
*/
bool CDlgFavorite::RefreshList( void )
{
	std::wstring msg;

	m_szMsg[0] = L'\0';

	for (int index = 0; index < FAVORITE_INFO_MAX; ++index) {
		if (!RefreshListOne(index)) continue;
		if (!msg.empty()) msg += LS(STR_DLGFAV_DELIMITER);
		msg += m_aFavoriteInfo[index].m_strCaption;
	}
	if (msg.empty()) return false;
	auto_snprintf_s(m_szMsg, std::size(m_szMsg), LS(STR_DLGFAV_FAV_REFRESH), msg.c_str());
	return true;
}

/*
	履歴種別リストのうち1個のリストビューを更新する。
*/
bool CDlgFavorite::RefreshListOne( int nIndex )
{
	const auto& tab = m_aFavoriteInfo[nIndex];
	const auto list = GetItemHwnd(tab.m_nId);
	if (!list || (ListView_GetItemCount(list) == tab.Size() && !tab.Changed())) return false;
	int row = ListView_GetNextItem(list, -1, LVNI_SELECTED);
	if (row == -1) row = ListView_GetNextItem(list, -1, LVNI_FOCUSED);
	SetDataOne(nIndex, row);
	return true;
}

// お気に入りのフラグだけ適用
void CDlgFavorite::GetFavorite( int nIndex )
{
	CRecent& recent = m_aFavoriteInfo[nIndex].m_recent;
	const auto& tab = m_aFavoriteInfo[nIndex];
	const auto list = GetItemHwnd(tab.m_nId);
	if (!list || !tab.HasFavorites()) return;
	const int count = ListView_GetItemCount(list);
	for (int row = 0; row < count; ++row) {
		const int index = tab.RecordIndex(list, row);
		if (index >= 0) recent.SetFavorite(index, ListView_GetCheckState(list, row) != FALSE);
	}
}

/*
	選択中の項目を削除
	リストの更新もする
*/
int CDlgFavorite::DeleteSelected()
{
	ApiWrap::DlgItem_SetText( GetHwnd(), IDC_STATIC_FAVORITE_MSG, L"" );
	int     nDelItemCount = 0;
	auto& tab = m_aFavoriteInfo[m_nCurrentTab];
	const auto hwndList = GetItemHwnd(tab.m_nId);
	int nSelectedCount = ListView_GetSelectedCount(hwndList);
	if( 0 < nSelectedCount ){
		auto& recent = tab.m_recent;
		GetFavorite( m_nCurrentTab );

		int nLastSelectedItem = -1;
		std::vector<int> selRecIndexs;
		{
			int nLvItem = -1;
			while( (nLvItem = ListView_GetNextItem(hwndList, nLvItem, LVNI_SELECTED)) != -1 )
			{
				const int nRecIndex = tab.RecordIndex(hwndList, nLvItem);
				if( 0 <= nRecIndex ){
					selRecIndexs.push_back( nRecIndex );
					nLastSelectedItem = nLvItem;
				}
			}
		}
		std::sort(selRecIndexs.rbegin(),selRecIndexs.rend());
		selRecIndexs.erase(std::unique(selRecIndexs.begin(), selRecIndexs.end()), selRecIndexs.end());
		// 大きいほうから削除しないと、CRecent側のindexがずれる
		nDelItemCount = std::accumulate(selRecIndexs.begin(), selRecIndexs.end(), 0,
			[&recent](int count, int record) { return count + (recent.DeleteItem(record) ? 1 : 0); });
		recent.UpdateView();
		if( 0 < nDelItemCount ){
			int nItem = nLastSelectedItem;
			if( -1 != nItem ){
				nItem += 1; // 削除したアイテムの次のアイテム
				nItem -= nDelItemCount; // 新しい位置は、削除した分だけずれる
				if( recent.GetItemCount() <= nItem ){
					// 旧データの最後の要素が削除されているときは、
					// 新データの最後を選択
					nItem = recent.GetItemCount() -1;
				}
			}
			int nLvTopIndex = ListView_GetTopIndex(hwndList);
			SetDataOne(m_nCurrentTab, nItem);
			if( 1 == nDelItemCount ){
				// 1つ削除のときは、Yスクロール位置を保持
				// 2つ以上は複雑なのでSetDataOneにおまかせする
				nLvTopIndex = t_max(0, t_min(recent.GetItemCount() - 1, nLvTopIndex));
				int nNowLvTopIndex = ListView_GetTopIndex(hwndList);
				if( nNowLvTopIndex != nLvTopIndex ){
					CMyRect rect;
					if( ListView_GetItemRect(hwndList, nNowLvTopIndex, &rect, LVIR_BOUNDS) ){
						// ListView_ScrollのY座標はpixel単位でスクロール変化分を指定
						ListView_Scroll(hwndList, 0,
							(nLvTopIndex - nNowLvTopIndex) * (rect.bottom - rect.top) );
					}
				}
			}
			UpdateUIState();
		}
	}
	return nDelItemCount;
}

void CDlgFavorite::UpdateUIState()
{
	const CRecent& recent = m_aFavoriteInfo[m_nCurrentTab].m_recent;

	DlgItem_Enable( GetHwnd(), IDC_BUTTON_ADD_FAVORITE,
		m_aFavoriteInfo[m_nCurrentTab].IsEditable() && recent.GetItemCount() <= recent.GetArrayCount() );

	// 削除の有効・無効化
	DlgItem_Enable( GetHwnd(), IDC_BUTTON_CLEAR,
		0 < recent.GetItemCount() );

	DlgItem_Enable( GetHwnd(), IDC_BUTTON_DELETE_NOFAVORATE,
		m_aFavoriteInfo[m_nCurrentTab].HasFavorites() && 0 < recent.GetItemCount() );

	DlgItem_Enable( GetHwnd(), IDC_BUTTON_DELETE_NOTFOUND,
		m_aFavoriteInfo[m_nCurrentTab].IsFilePath() && 0 < recent.GetItemCount() );

	DlgItem_Enable( GetHwnd(), IDC_BUTTON_DELETE_SELECTED,
		0 < recent.GetItemCount() );
}

void CDlgFavorite::AddItem()
{
	const int index = m_nCurrentTab;
	auto& tab = m_aFavoriteInfo[index];
	if (!tab.IsEditable()) return;
	const auto capacity = tab.m_recent.GetTextMaxLength();
	if (capacity < 2) return;
	std::vector<WCHAR> text(capacity);
	CDlgInput1 input;
	const std::wstring title = LS(STR_DLGFAV_ADD);
	const std::wstring message = LS(STR_DLGFAV_ADD_PROMPT);
	if (input.DoModal(G_AppInstance(), GetHwnd(), title.c_str(), message.c_str(), capacity - 1, text.data()) != TRUE) return;
	if (index != m_nCurrentTab || !GetHwnd()) return;
	if (tab.m_recent.AppendItemText(text.data())) {
		SetDataOne(index, -1);
		UpdateUIState();
	}
}

void CDlgFavorite::EditItem()
{
	const int index = m_nCurrentTab;
	auto& tab = m_aFavoriteInfo[index];
	if (!tab.IsEditable()) return;
	const auto list = GetItemHwnd(tab.m_nId);
	const int row = ListView_GetNextItem(list, -1, LVNI_SELECTED);
	const int record = tab.RecordIndex(list, row);
	if (record < 0) return;
	const auto original = tab.Text(record);
	const auto capacity = tab.m_recent.GetTextMaxLength();
	if (capacity < 2) return;
	std::vector<WCHAR> text(capacity);
	wcsncpy_s(text.data(), capacity, original.c_str(), _TRUNCATE);
	CDlgInput1 input;
	const std::wstring title = LS(STR_DLGFAV_EDIT);
	const std::wstring message = LS(STR_DLGFAV_EDIT_PROMPT);
	if (input.DoModal(G_AppInstance(), GetHwnd(), title.c_str(), message.c_str(), capacity - 1, text.data()) != TRUE) return;
	// WM_ACTIVATE can rebuild the history while the input dialog owns focus.
	if (index != m_nCurrentTab || list != GetItemHwnd(tab.m_nId)
		|| !tab.MatchesEditTarget(list, row, record, original)) return;
	if (tab.m_recent.EditItemText(record, text.data())) {
		SetDataOne(index, row);
		UpdateUIState();
	}
}

void CDlgFavorite::RightMenu(POINT &menuPos)
{
	HMENU hMenu = ::CreatePopupMenu();
	const int MENU_EDIT = 100;
	const int MENU_ADD_EXCEPT = 101;
	const int MENU_ADD_NEW = 102;
	const int MENU_DELETE_ALL = 200;
	const int MENU_DELETE_NOFAVORATE = 201;
	const int MENU_DELETE_NOTFOUND = 202;
	const int MENU_DELETE_SELECTED = 203;
	const CRecent& recent = m_aFavoriteInfo[m_nCurrentTab].m_recent;
	CRecent& exceptMRU = m_cRecentExceptMRU;
	
	int iPos = 0;
	int nEnable;
	nEnable = (m_aFavoriteInfo[m_nCurrentTab].IsEditable() && 0 < recent.GetItemCount() ? 0 : MF_GRAYED);
	::InsertMenu( hMenu, iPos++, MF_BYPOSITION | MF_STRING | nEnable, MENU_EDIT, LS( STR_DLGFAV_MENU_EDIT ) );
	::InsertMenu( hMenu, iPos++, MF_BYPOSITION | MF_SEPARATOR, 0,	nullptr );
	nEnable = (m_aFavoriteInfo[m_nCurrentTab].IsEditable() ? 0 : MF_GRAYED);
	::InsertMenu( hMenu, iPos++, MF_BYPOSITION | MF_STRING | nEnable, MENU_ADD_NEW, LS( STR_DLGFAV_MENU_ADD ) );
	if( m_aFavoriteInfo[m_nCurrentTab].m_kind == HistoryKind::RecentPath ){
		nEnable = (exceptMRU.GetItemCount() <= exceptMRU.GetArrayCount() ? 0 : MF_GRAYED);
		::InsertMenu( hMenu, iPos++, MF_BYPOSITION | MF_STRING | nEnable, MENU_ADD_EXCEPT, LS( STR_DLGFAV_MENU_EXCLUDE ) );
	}
	::InsertMenu( hMenu, iPos++, MF_BYPOSITION | MF_SEPARATOR, 0,	nullptr );
	nEnable = (0 < recent.GetItemCount() ? 0 : MF_GRAYED);
	::InsertMenu( hMenu, iPos++, MF_BYPOSITION | MF_STRING | nEnable, MENU_DELETE_ALL, LS( STR_DLGFAV_MENU_DEL_ALL ) );
	nEnable = (m_aFavoriteInfo[m_nCurrentTab].HasFavorites() && 0 < recent.GetItemCount() ? 0 : MF_GRAYED);
	::InsertMenu( hMenu, iPos++, MF_BYPOSITION | MF_STRING | nEnable, MENU_DELETE_NOFAVORATE, LS( STR_DLGFAV_MENU_DEL_NOTFAV ) );
	nEnable = (m_aFavoriteInfo[m_nCurrentTab].IsFilePath() && 0 < recent.GetItemCount() ? 0 : MF_GRAYED);
	::InsertMenu( hMenu, iPos++, MF_BYPOSITION | MF_STRING | nEnable, MENU_DELETE_NOTFOUND, LS( STR_DLGFAV_MENU_DEL_INVALID ) );
	nEnable = (0 < recent.GetItemCount() ? 0 : MF_GRAYED);
	::InsertMenu( hMenu, iPos++, MF_BYPOSITION | MF_STRING | nEnable, MENU_DELETE_SELECTED, LS( STR_DLGFAV_MENU_DEL_SEL ) );

	// メニューを表示する
	POINT pt = menuPos;
	RECT rcWork;
	GetMonitorWorkRect( pt, &rcWork );	// モニタのワークエリア
	int nId = ::TrackPopupMenu( hMenu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_LEFTBUTTON | TPM_RETURNCMD,
								( pt.x > rcWork.left )? pt.x: rcWork.left,
								( pt.y < rcWork.bottom )? pt.y: rcWork.bottom,
								0, GetHwnd(), nullptr);
	::DestroyMenu( hMenu );	// サブメニューは再帰的に破棄される

	switch( nId ){
	case MENU_EDIT:
		EditItem();
		break;
	case MENU_ADD_EXCEPT:
		{
			ApiWrap::DlgItem_SetText( GetHwnd(), IDC_STATIC_FAVORITE_MSG, L"" );
			const auto hwndList = GetItemHwnd(m_aFavoriteInfo[m_nCurrentTab].m_nId);
			const auto& sourceRecent = m_aFavoriteInfo[m_nCurrentTab].m_recent;
			int nSelectedCount = ListView_GetSelectedCount(hwndList);
			if( 0 < nSelectedCount ){
				int nLvItem = -1;
				bool bAddFalse = false;
				while( (nLvItem = ListView_GetNextItem(hwndList, nLvItem, LVNI_SELECTED)) != -1 ) {
					const int nRecIndex = m_aFavoriteInfo[m_nCurrentTab].RecordIndex(hwndList, nLvItem);
					if (nRecIndex < 0) continue;
					if( exceptMRU.GetArrayCount() <= exceptMRU.GetItemCount() ){
						bAddFalse = true;
					}else{
						exceptMRU.AppendItemText(sourceRecent.GetItemText(nRecIndex));
					}
				}
				if( bAddFalse ){
					WarningMessage(GetHwnd(), LS( STR_DLGFAV_LIST_LIMIT_OVER ) );	// "除外リストがいっぱいで追加できませんでした。"
				}
				for( int tab = 0; tab < FAVORITE_INFO_MAX; ++tab ){
					if( &m_aFavoriteInfo[tab].m_recent == &exceptMRU ){
						SetDataOne(tab, -1);
						break;
					}
				}
				UpdateUIState();
			}
		}
		break;
	case MENU_ADD_NEW:
		AddItem();
		break;
	case MENU_DELETE_ALL:
		OnBnClicked( IDC_BUTTON_CLEAR );
		break;
	case MENU_DELETE_NOFAVORATE:
		OnBnClicked( IDC_BUTTON_DELETE_NOFAVORATE );
		break;
	case MENU_DELETE_NOTFOUND:
		OnBnClicked( IDC_BUTTON_DELETE_NOTFOUND );
		break;
	case MENU_DELETE_SELECTED:
		OnBnClicked( IDC_BUTTON_DELETE_SELECTED );
		break;
	default:
		break;
	}
}

int FormatFavoriteColumn(WCHAR* buf, int size, int index, bool view)
{
	// 2010.03.21 Moca Textに連番を設定することによってアクセスキーにする
	// 0 - 9 A - Z
	const int mod = index % 36;
	const WCHAR c = (WCHAR)(((mod) <= 9)?(L'0' + mod):(L'A' + mod - 10));
	return auto_snprintf_s( buf, size, L"%c %s", c, (view ? L"  " : LS( STR_DLGFAV_HIDDEN )) );
}

void CDlgFavorite::FavoriteInfo::Sort(cxx::WindowMessage::Handle list, int column)
{
	if (column != 0 && column != 1) return;
	const bool ascending = column != m_column || !m_ascending;
	const auto updateHeader = [&](int index, bool active) {
		WCHAR text[200]{};
		LVCOLUMNW header{};
		header.mask = LVCF_TEXT;
		header.pszText = text;
		header.cchTextMax = int(std::size(text)) - 1;
		if (!ListView_GetColumn(list, index, &header)) return;
		const size_t length = wcslen(text);
		if (length && (text[length - 1] == L'▼' || text[length - 1] == L'▲')) text[length - 1] = 0;
		if (active) wcscat_s(text, ascending ? L"▼" : L"▲");
		ListView_SetColumn(list, index, &header);
	};
	if (m_column >= 0 && m_column != column) updateHeader(m_column, false);
	updateHeader(column, true);
	m_column = column;
	m_ascending = ascending;
	ListView_SortItems(list, Compare, cxx::WindowMessage::ToLong(this));
}

void CDlgFavorite::FavoriteInfo::RestoreOrder(cxx::WindowMessage::Handle list)
{
	if (m_column < 0) return;
	// Repopulating used to restore ascending order even after a reverse sort.
	m_ascending = false;
	Sort(list, m_column);
}

int CALLBACK CDlgFavorite::FavoriteInfo::Compare(cxx::WindowMessage::Long first,
	cxx::WindowMessage::Long second, cxx::WindowMessage::Long context)
{
	const auto& tab = *reinterpret_cast<const FavoriteInfo*>(context);
	const auto& rows = tab.m_rows;
	const auto left = static_cast<size_t>(first);
	const auto right = static_cast<size_t>(second);
	if (left >= rows.size() || right >= rows.size()) return (left < right) ? -1 : (left != right);
	const int result = tab.m_column == 0 ? (left < right ? -1 : left != right)
		: wmemicmp(rows[left].c_str(), rows[right].c_str());
	return tab.m_ascending ? result : -result;
}

BOOL CDlgFavorite::OnSize(bool maximized)
{
	/* 基底クラスメンバ */
	CDialog::OnSize(maximized);

	RECT rc;
	POINT ptNew;
	::GetWindowRect( GetHwnd(), &rc );
	ptNew.x = rc.right - rc.left;
	ptNew.y = rc.bottom - rc.top;

	for( int i = 0 ; i < int(std::size(anchorList)); i++ ){
		ResizeItem(anchorList[i], m_ptDefaultSize, ptNew, m_rcItems[i]);
	}

	for( int i = 0; i < FAVORITE_INFO_MAX; i++ ){
		ResizeItem({ m_aFavoriteInfo[i].m_nId, ANCHOR_ALL }, m_ptDefaultSize, ptNew, m_rcListDefault, i == m_nCurrentTab);
	}
	::InvalidateRect( GetHwnd(), nullptr, TRUE );
	return TRUE;
}

BOOL CDlgFavorite::OnMinMaxInfo(MINMAXINFO& limits)
{
	return LimitResize(limits, m_ptDefaultSize, { 2, 2 });
}
