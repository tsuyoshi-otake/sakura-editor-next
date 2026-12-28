/*!	@file
	共通設定ダイアログボックス、「メインメニュー」ページ

	@author Uchi
*/
/*
	Copyright (C) 2010, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "prop/CPropCommon.h"
#include <bit>
#include <map>
#include "env/CShareData.h"
#include "env/CShareData_IO.h"
#include "typeprop/CImpExpManager.h"
#include "dlg/CDlgInput1.h"
#include "util/shell.h"
#include "apiwrap/StdControl.h"
#include "sakura_rc.h"
#include "sakura.hh"
#include "config/app_constants.h"

// TreeView 表示固定初期値

static const DWORD p_helpids[] = {
	IDC_COMBO_FUNCKIND,				HIDC_COMBO_FUNCKIND,				//機能の種別
	IDC_LIST_FUNC,					HIDC_LIST_FUNC,						//機能一覧
	IDC_TREE_RES,					HIDC_TREE_RES,						//メニュー一覧
	IDC_BUTTON_DELETE,				HIDC_BUTTON_TREE_DELETE,			//メニューから機能削除
	IDC_BUTTON_INSERT_NODE,			HIDC_BUTTON_TREE_INSERT_NODE,		//メニューへノード追加
	IDC_BUTTON_INSERTSEPARATOR,		HIDC_BUTTON_TREE_INSERT_SEPARATOR,	//メニューへ区切線挿入
	IDC_BUTTON_INSERT,				HIDC_BUTTON_TREE_INSERT,			//メニューへ機能挿入(上)
	IDC_BUTTON_INSERT_A,			HIDC_BUTTON_TREE_INSERT_A,			//メニューへ機能挿入(下)
	IDC_BUTTON_ADD,					HIDC_BUTTON_TREE_ADD,				//メニューへ機能追加
	IDC_BUTTON_UP,					HIDC_BUTTON_TREE_UP,				//メニューの機能を上へ移動
	IDC_BUTTON_DOWN,				HIDC_BUTTON_TREE_DOWN,				//メニューの機能を下へ移動
	IDC_BUTTON_RIGHT,				HIDC_BUTTON_TREE_RIGHT,				//メニューの機能を右へ移動
	IDC_BUTTON_LEFT,				HIDC_BUTTON_TREE_LEFT,				//メニューの機能を左へ移動
	IDC_BUTTON_IMPORT,				HIDC_BUTTON_IMPORT,					//メニューのインポート
	IDC_BUTTON_EXPORT,				HIDC_BUTTON_EXPORT,					//メニューのエクスポート
	IDC_BUTTON_CHECK,				HIDC_BUTTON_NENU_CHECK,				//メニューの検査
	IDC_BUTTON_CLEAR,				HIDC_BUTTON_TREE_CLEAR,				//メニューをクリア
	IDC_BUTTON_INITIALIZE,			HIDC_BUTTON_TREE_INITIALIZE,		//メニューを初期状態に戻す
	IDC_CHECK_KEY_PARENTHESES,		HIDC_CHECK_KEY_PARENTHESES,			//アクセスキーを必ず( )付で表示(&P)
	0, 0
};

// 文字列は項目ごとに保持し、TreeView への同期通知中に別の項目のラベルで上書きしない。
class SMainMenuWork final {
	friend class CPropMainMenu;
	std::wstring m_sName;
	EFunctionCode m_nFunc = F_DEFAULT;
	WCHAR m_sKey[2]{};
	bool m_bDupErr = false;
	bool m_bIsNode = false;
	std::wstring m_display;

public:
	[[nodiscard]] bool IsNode() const noexcept { return m_bIsNode; }

	WCHAR* DisplayLabel()
	{
		m_display = m_bDupErr ? L">" : L"";
		m_display.append(m_sName, 0, MAX_MAIN_MENU_NAME_LEN);
		if (m_sKey[0]) {
			m_display += L'(';
			m_display += m_sKey[0];
			m_display += L')';
		}
		return m_display.data();
	}
};

// プロパティシートごとの編集中データ。同一ページの再読込時も古い ID は再利用しない。
class CPropMainMenu::MainMenuDraft final {
	friend class CPropMainMenu;

	SMainMenuWork* Find(cxx::WindowMessage::Long id)
	{
		const auto item = entries.find(id);
		return item == entries.end() ? nullptr : &item->second;
	}

	bool IsNode(cxx::WindowMessage::Long id)
	{
		const auto* item = Find(id);
		return item && item->IsNode();
	}

	[[nodiscard]] HTREEITEM Move(cxx::WindowMessage::Handle tree, HTREEITEM destination,
		HTREEITEM source, bool asChild);

	std::map<cxx::WindowMessage::Long, SMainMenuWork> entries;
	cxx::WindowMessage::Long nextId = 0;
	int specialFunctions = 0;
	bool moving = false;
};


// TreeViewキー入力時のメッセージ処理
LRESULT CALLBACK CPropMainMenu::TreeViewProc(
	cxx::WindowMessage::Handle	hwndTree,		// handle to dialog box
	UINT	uMsg,			// message
	cxx::WindowMessage::Word	wParam,			// first message parameter
	cxx::WindowMessage::Long	lParam,			// second message parameter
	UINT_PTR uIdSubclass,
	DWORD_PTR dwRefData
)
{
	HTREEITEM		htiItem;
	TV_ITEM			tvi = {};	// 取得用
	SMainMenuWork*	pFuncWk;	// 機能

	switch (uMsg) {
	case WM_GETDLGCODE: {
		if (lParam == 0) {
			break;
		}
		const auto* pMsg = reinterpret_cast<const MSG*>(lParam);
		if (pMsg->wParam == wParam && ( wParam == VK_RETURN|| wParam == VK_ESCAPE || wParam == VK_TAB )) {
			break;
		}
		return DLGC_WANTALLKEYS;
	}
	case WM_KEYDOWN: {
		const auto draft = std::bit_cast<CPropMainMenu*>(dwRefData)->m_mainMenuDraft;
		if (!draft) break;
		htiItem = TreeView_GetSelection( hwndTree );
		const auto cKey = static_cast<WCHAR>(::MapVirtualKeyW(static_cast<UINT>(wParam), MAPVK_VK_TO_CHAR));
		if (cKey > ' ') {
			// アクセスキー設定
			tvi.mask = TVIF_HANDLE | TVIF_PARAM;
			tvi.hItem = htiItem;
			if (!TreeView_GetItem( hwndTree, &tvi )) {
				break;
			}
			pFuncWk = draft->Find(tvi.lParam);
			if (!pFuncWk || pFuncWk->m_nFunc == F_SEPARATOR) {
				return 0;
			}
			pFuncWk->m_sKey[0] = cKey;
			pFuncWk->m_sKey[1] = L'\0';
			pFuncWk->m_bDupErr = false;
			tvi.mask = TVIF_HANDLE | TVIF_TEXT | TVIF_PARAM;
			tvi.pszText = pFuncWk->DisplayLabel();
			TreeView_SetItem( hwndTree , &tvi );		//	キー設定結果を反映
			return 0;
		}

		switch (wParam) {
		case VK_BACK:
		case VK_DELETE: {
			const auto page = ::GetParent(hwndTree);
			const auto button = ::GetDlgItem(page, IDC_BUTTON_DELETE);
			if (page && button)
				::SendMessage(page, WM_COMMAND, IDC_BUTTON_DELETE, cxx::WindowMessage::ToLong(button));
			return 0;
		}
		case VK_F2:						// F2で編集
			if (htiItem != nullptr) {
				TreeView_EditLabel( hwndTree, htiItem );
			}
			return 0;
		default:
			break;
		}
		break;
	}
	case WM_CHAR:
		return 0;
	case WM_DESTROY:
		RemoveWindowSubclass(hwndTree, &TreeViewProc, uIdSubclass);
		break;
	default:
		break;
	}
	return ::DefSubclassProc(hwndTree, uMsg, wParam, lParam);
}

// TreeViewラベル編集時のメッセージ処理
static LRESULT CALLBACK WindowProcEdit(cxx::WindowMessage::Handle edit, UINT message,
	cxx::WindowMessage::Word word, cxx::WindowMessage::Long param, UINT_PTR id, DWORD_PTR)
{
	if (message == WM_GETDLGCODE) return DLGC_WANTALLKEYS;
	if (message == WM_NCDESTROY) ::RemoveWindowSubclass(edit, &WindowProcEdit, id);
	return ::DefSubclassProc(edit, message, word, param);
}

static void SetDlgItemsEnableState(
	cxx::WindowMessage::Handle hwndDlg,
	cxx::WindowMessage::Handle hwndTreeRes,
	cxx::WindowMessage::Handle hwndComboFuncKind,
	cxx::WindowMessage::Handle hwndListFunc,
	const CFuncLookup& cLookup, int nSpecialFuncsNum
)
{
	HTREEITEM	nIdxMenu = TreeView_GetSelection( hwndTreeRes );
	int			nIdxFIdx = ApiWrap::Combo_GetCurSel( hwndComboFuncKind );
	int			nIdxFunc = ApiWrap::List_GetCurSel( hwndListFunc );
	//i = List_GetCount( hwndTreeRes );
	if (nIdxMenu == nullptr) {
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_DELETE ), FALSE );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_UP ),     FALSE );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_DOWN ),   FALSE );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_RIGHT ),  FALSE );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_LEFT ),   FALSE );
	}
	else{
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_DELETE ), TRUE );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_UP ),     nullptr != TreeView_GetPrevSibling( hwndTreeRes, nIdxMenu ) );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_DOWN ),   nullptr != TreeView_GetNextSibling( hwndTreeRes, nIdxMenu ) );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_RIGHT ),  nullptr != TreeView_GetPrevSibling( hwndTreeRes, nIdxMenu ) );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_LEFT ),   nullptr != TreeView_GetParent( hwndTreeRes, nIdxMenu ) );
	}
	if (LB_ERR == nIdxFunc ||
		( CB_ERR != nIdxFIdx && LB_ERR != nIdxFunc &&
		(cLookup.Pos2FuncCode( nIdxFIdx, nIdxFunc ) == 0 && nIdxFIdx != nSpecialFuncsNum))) {
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_INSERT ), FALSE );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_INSERT_A ), FALSE );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_ADD ), FALSE );
	}
	else{
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_INSERT ), nullptr != nIdxMenu );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_INSERT_A ), nullptr != nIdxMenu );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_ADD ), TRUE );
	}
}

/* Menu メッセージ処理 */
INT_PTR CPropMainMenu::DispatchEvent(const Event& event)
{
	const auto& [hwndDlg, uMsg, wParam, lParam] = event;
	WORD		wNotifyCode;
	WORD		wID;
	cxx::WindowMessage::Handle		hwndCtl;
	const auto* pNMHDR = event.Notification();
	if (uMsg == WM_INITDIALOG) m_mainMenuDraft = std::make_shared<MainMenuDraft>();
	const auto draft = m_mainMenuDraft;
	if (!draft) return FALSE;
	const auto hwndComboFunkKind = ::GetDlgItem(hwndDlg, IDC_COMBO_FUNCKIND);
	const auto hwndListFunk = ::GetDlgItem(hwndDlg, IDC_LIST_FUNC);
	const auto hwndTreeRes = ::GetDlgItem(hwndDlg, IDC_TREE_RES);

	int			nIdxFIdx;
	int			nIdxFunc = 0;
	WCHAR		szLabel[256+10];

	SMainMenuWork*	pFuncWk;	// 機能

	TV_INSERTSTRUCT	tvis;		// 挿入用
	TV_ITEM			tvi;		// 取得用
	HTREEITEM		htiItem;
	HTREEITEM		htiParent;
	HTREEITEM		htiTemp;
	HTREEITEM		htiTemp2;

	CDlgInput1		cDlgInput1;


	switch( uMsg ){
	case WM_INITDIALOG:
		/* ダイアログデータの設定 Menu */
		SetData( hwndDlg );

		/* キー選択時の処理 */
		::SendMessage( hwndDlg, WM_COMMAND, MAKELONG( IDC_COMBO_FUNCKIND, CBN_SELCHANGE ), cxx::WindowMessage::ToLong(hwndComboFunkKind) );

		// TreeViewのメッセージ処理（アクセスキー入力用）
		::SetWindowSubclass(hwndTreeRes, &TreeViewProc, 0, std::bit_cast<DWORD_PTR>(this));

		StartPageRefresh(hwndDlg, m_mainMenuRefresh);

		SetDlgItemsEnableState( hwndDlg, hwndTreeRes, hwndComboFunkKind, hwndListFunk, Lookup(), draft->specialFunctions );

		draft->moving = false;

		return TRUE;

	case WM_NOTIFY:

		switch( pNMHDR->code ){
		case PSN_HELP:
			OnHelp( hwndDlg, IDD_PROP_MAINMENU );
			return TRUE;
		case PSN_KILLACTIVE:
			/* ダイアログデータの取得 Menu */
			if (!GetData(hwndDlg)) {
				::SetWindowLongPtr(hwndDlg, DWLP_MSGRESULT, TRUE);
				ErrorMessage(hwndDlg, L"%ls", LS(STR_PROPCOMMAINMENU_ERR1));
			}
			return TRUE;
		case PSN_SETACTIVE:
			ActivatePage(ID_PROPCOM_PAGENUM_MAINMENU);

			// 表示を更新する（マクロ設定画面でのマクロ名変更を反映）
			nIdxFIdx = ApiWrap::Combo_GetCurSel( hwndComboFunkKind );
			nIdxFunc = ApiWrap::List_GetCurSel( hwndListFunk );
			if( nIdxFIdx != CB_ERR ){
				::SendMessage( hwndDlg, WM_COMMAND, MAKEWPARAM( IDC_COMBO_FUNCKIND, CBN_SELCHANGE ), cxx::WindowMessage::ToLong(hwndComboFunkKind) );
				if( nIdxFunc != LB_ERR ){
					ApiWrap::List_SetCurSel( hwndListFunk, nIdxFunc );
				}
			}
			return TRUE;
		case TVN_BEGINLABELEDIT:	//	アイテムの編集開始
			if (pNMHDR->hwndFrom == hwndTreeRes) { 
				const auto* ptdi = reinterpret_cast<const NMTVDISPINFOW*>(pNMHDR);
				const auto hEdit = TreeView_GetEditControl(hwndTreeRes);
				pFuncWk = draft->Find(ptdi->item.lParam);
				if (hEdit && pFuncWk && pFuncWk->m_bIsNode) {
					// ノードのみ有効
					SetWindowText( hEdit, pFuncWk->m_sName.c_str() ) ;
					ApiWrap::EditCtl_LimitText( hEdit, MAX_MAIN_MENU_NAME_LEN );
					// 編集時のメッセージ処理
					::SetWindowSubclass(hEdit, &WindowProcEdit, 0, 0);
				}
				else {
					// ノード以外編集不可
					SetWindowLongPtr(hwndDlg, DWLP_MSGRESULT, TRUE);
				}
			}
			return TRUE;
		case TVN_ENDLABELEDIT: {	// アイテムの編集が終了
			if (pNMHDR->hwndFrom != hwndTreeRes) return TRUE;
			auto* ptdi = reinterpret_cast<NMTVDISPINFOW*>(lParam);
			if (draft->IsNode(ptdi->item.lParam)) {
				// ノード有効
				pFuncWk = draft->Find(ptdi->item.lParam);
				if (!pFuncWk) return FALSE;
				std::wstring strNameOld = pFuncWk->m_sName;
				if (ptdi->item.pszText == nullptr) {
					// Esc
					//	何も設定しない（元のまま）
				}
				else if (wcscmp(ptdi->item.pszText, L"") == 0) {
					// 空
					pFuncWk->m_sName = LS(STR_PROPCOMMAINMENU_EDIT);
				}
				else {
					pFuncWk->m_sName = ptdi->item.pszText;
				}
				if( strNameOld != pFuncWk->m_sName ){
					// ラベルを編集したらリソースからの文字列取得をやめる 2012.10.14 syat 各国語対応
					pFuncWk->m_nFunc = F_NODE;
				}
				ptdi->item.pszText = pFuncWk->DisplayLabel();
				TreeView_SetItem( hwndTreeRes , &ptdi->item );	//	編集結果を反映

				// 編集時のメッセージ処理を戻す
				if (const auto edit = TreeView_GetEditControl(hwndTreeRes))
					::RemoveWindowSubclass(edit, &WindowProcEdit, 0);
			}
			return TRUE;
		}
		case TVN_DELETEITEM:
			if (!draft->moving && pNMHDR->hwndFrom == hwndTreeRes) {
				const auto& removal = *reinterpret_cast<const NMTREEVIEW*>(pNMHDR);
				draft->entries.erase(removal.itemOld.lParam);
				return 0;
			}
			break;
		case NM_DBLCLK:
			// ダブルクリック時の処理
			if (pNMHDR->hwndFrom == hwndTreeRes) {
				htiItem = TreeView_GetSelection( hwndTreeRes );
				if (htiItem == nullptr) {
					break;
				}
				tvi.mask = TVIF_HANDLE | TVIF_PARAM;
				tvi.hItem = htiItem;
				if (!TreeView_GetItem( hwndTreeRes, &tvi )) {
					break;
				}
				pFuncWk = draft->Find(tvi.lParam);
				if (pFuncWk && pFuncWk->m_nFunc != F_SEPARATOR) {
					WCHAR szKey[2]{};
					auto_sprintf( szKey, L"%ls", pFuncWk->m_sKey);

					if (!cDlgInput1.DoModal(
							G_AppInstance(),
							hwndDlg,
							LS(STR_PROPCOMMAINMENU_ACCKEY1),
							LS(STR_PROPCOMMAINMENU_ACCKEY2),
							1,
							szKey)) {
						return TRUE;
					}
					// モーダルダイアログの表示中に元の項目が消えた場合は変更を取り消す。
					if (m_mainMenuDraft != draft) return TRUE;
					pFuncWk = draft->Find(tvi.lParam);
					if (!pFuncWk) return TRUE;
					auto_sprintf( pFuncWk->m_sKey, L"%s", szKey);
					pFuncWk->m_bDupErr = false;

					tvi.mask = TVIF_HANDLE | TVIF_TEXT | TVIF_PARAM;
					tvi.pszText = pFuncWk->DisplayLabel();
					TreeView_SetItem( hwndTreeRes, &tvi );
				}
			}
			break;
		default:
			break;
		}
		break;

	case WM_COMMAND:
		if (draft->moving) return TRUE;
		wNotifyCode = HIWORD(wParam);	/* 通知コード */
		wID = LOWORD(wParam);			/* 項目ID､ コントロールID､ またはアクセラレータID */
		hwndCtl = cxx::WindowMessage::Sender(lParam);		/* コントロールのハンドル */

		if (hwndComboFunkKind == hwndCtl) {
			switch( wNotifyCode ){
			case CBN_SELCHANGE:
				nIdxFIdx = ApiWrap::Combo_GetCurSel( hwndComboFunkKind );

				::SendMessage( hwndListFunk, WM_SETREDRAW, FALSE, 0 );
				if (nIdxFIdx == draft->specialFunctions) {
					// 機能一覧に特殊機能をセット
					ApiWrap::List_ResetContent( hwndListFunk );
					for (int i = 0; i < nsFuncCode::nFuncList_Special_Num; i++) {
						ApiWrap::List_AddString( hwndListFunk, LS(nsFuncCode::pnFuncList_Special[i]) );
					}
				}
				else {
					/* 機能一覧に文字列をセット（リストボックス）*/
					Lookup().SetListItem( hwndListFunk, nIdxFIdx );
				}
				::SendMessage( hwndListFunk, WM_SETREDRAW, TRUE, 0 );

				return TRUE;
			default:
				break;
			}
		}
		else{
			switch( wNotifyCode ){
			/* ボタン／チェックボックスがクリックされた */
			case BN_CLICKED:
				switch( wID ){
				case IDC_BUTTON_IMPORT:	/* インポート */
					/* カスタムメニュー設定をインポートする */
					Import( hwndDlg );
					return TRUE;
				case IDC_BUTTON_EXPORT:	/* エクスポート */
					/* カスタムメニュー設定をエクスポートする */
					Export( hwndDlg );
					return TRUE;

				case IDC_BUTTON_CLEAR:
					if (IDCANCEL == ::MYMESSAGEBOX( hwndDlg, MB_OKCANCEL | MB_ICONQUESTION, GSTR_APPNAME,
						LS(STR_PROPCOMMAINMENU_CLEAR)) ) {
						return TRUE;
					}
					// 内部データ初期化
					draft->entries.clear();
					// TreeView初期化
					TreeView_DeleteAllItems( hwndTreeRes );
					return TRUE;

				case IDC_BUTTON_INITIALIZE:
					if (IDCANCEL == ::MYMESSAGEBOX( hwndDlg, MB_OKCANCEL | MB_ICONQUESTION, GSTR_APPNAME,
						LS(STR_PROPCOMMAINMENU_INIT))) {
						return TRUE;
					}
					// 初期状態に戻す
					{
						CDataProfile	cProfile;
						std::vector<std::wstring> data;
						cProfile.SetReadingMode();
						cProfile.ReadProfileRes( MAKEINTRESOURCE(IDR_MENU1), MAKEINTRESOURCE(ID_RC_TYPE_INI), &data );

						CShareData_IO::IO_MainMenu( cProfile, &data, m_Common.m_sMainMenu, false, m_Common.m_sPlugin );
						
						SetData( hwndDlg ); 
					}
					return TRUE;

				case IDC_BUTTON_DELETE:
					htiItem = TreeView_GetSelection( hwndTreeRes );
					if (htiItem != nullptr) {
						if (TreeView_GetChild( hwndTreeRes, htiItem ) != nullptr
						  && IDCANCEL == ::MYMESSAGEBOX( hwndDlg, MB_OKCANCEL | MB_ICONQUESTION, GSTR_APPNAME,
							LS(STR_PROPCOMMAINMENU_DEL))) {
							return TRUE;
						}
						htiTemp = TreeView_GetNextSibling( hwndTreeRes, htiItem );
						if (htiTemp == nullptr) {
							// 末尾ならば、前を取る
							htiTemp = TreeView_GetPrevSibling( hwndTreeRes, htiItem );
						}
						TreeView_DeleteItem( hwndTreeRes, htiItem );
						if (htiTemp != nullptr) {
							TreeView_SelectItem( hwndTreeRes, htiTemp );
						}
					}
					break;

				case IDC_BUTTON_INSERT_NODE:			// ノード挿入
				case IDC_BUTTON_INSERTSEPARATOR:		// 区切線挿入
				case IDC_BUTTON_INSERT:					// 挿入(上)
				case IDC_BUTTON_INSERT_A:				// 挿入(下)
				case IDC_BUTTON_ADD: {					// 追加
					EFunctionCode eFuncCode = F_INVALID;
					switch (wID) {
					case IDC_BUTTON_INSERT_NODE:		// ノード挿入
						eFuncCode = F_NODE;
						wcsncpy_s( szLabel, LS(STR_PROPCOMMAINMENU_EDIT), _TRUNCATE );
						break;
					case IDC_BUTTON_INSERTSEPARATOR:	// 区切線挿入
						eFuncCode = F_SEPARATOR;
						wcsncpy_s( szLabel, LS(STR_PROPCOMMAINMENU_SEP), _TRUNCATE );
						break;
					case IDC_BUTTON_INSERT:				// 挿入
					case IDC_BUTTON_INSERT_A:			// 挿入
					case IDC_BUTTON_ADD:				// 追加
						// Function 取得
						if (CB_ERR == (nIdxFIdx = ApiWrap::Combo_GetCurSel( hwndComboFunkKind ))) {
							return FALSE;
						}
						if (LB_ERR == (nIdxFunc = ApiWrap::List_GetCurSel( hwndListFunk ))) {
							return FALSE;
						}
						if (nIdxFIdx == draft->specialFunctions) {
							// 特殊機能
							wcscpy( szLabel, LS(nsFuncCode::pnFuncList_Special[nIdxFunc]) );
							eFuncCode = nsFuncCode::pnFuncList_Special[nIdxFunc];
						}
						else if (Lookup().Pos2FuncCode( nIdxFIdx, nIdxFunc ) != 0) {
							ApiWrap::List_GetText( hwndListFunk, nIdxFunc, szLabel );
							eFuncCode = Lookup().Pos2FuncCode( nIdxFIdx, nIdxFunc );
						}
						else {
							wcscpy( szLabel, L"?" );
							eFuncCode = F_SEPARATOR;
						}
						break;
					default:
						break;
					}

					// 挿入位置検索
					htiTemp = TreeView_GetSelection( hwndTreeRes );
					if (htiTemp == nullptr) {
						// 取れなかったらRootの末尾
						htiParent = TVI_ROOT;
						htiTemp = TVI_LAST;
					}
					else {
						if (wID == IDC_BUTTON_ADD) {
							// 追加
							tvi.mask = TVIF_HANDLE | TVIF_PARAM;
							tvi.hItem = htiTemp;
							if (!TreeView_GetItem( hwndTreeRes, &tvi )) {
								// 取れなかったらRootの末尾
								htiParent = TVI_ROOT;
								htiTemp = TVI_LAST;
							}
							else {
								if (draft->IsNode(tvi.lParam)) {
									// ノード
									htiParent = htiTemp;
									htiTemp = TVI_LAST;
								}
								else {
									// 子を付けられないので親に付ける（選択アイテムの下に付く）
									htiParent = TreeView_GetParent( hwndTreeRes, htiTemp );
									htiTemp = TVI_LAST;
									if (htiParent == nullptr) {
										// 取れなかったらRootの末尾
										htiParent = TVI_ROOT;
									}
								}
							}
						}
						else if (wID == IDC_BUTTON_INSERT_NODE || wID == IDC_BUTTON_INSERT_A) {
							// ノード挿入、挿入(下)
							// 追加先を探る
							htiTemp = TreeView_GetSelection( hwndTreeRes );
							if (htiTemp == nullptr) {
								htiParent = TVI_ROOT;
								htiTemp = TVI_LAST;
							}
							else {
								tvi.mask = TVIF_HANDLE | TVIF_PARAM;
								tvi.hItem = htiTemp;
								if (TreeView_GetItem( hwndTreeRes, &tvi )) {
									if (draft->IsNode(tvi.lParam)) {
										// ノード
										htiParent = htiTemp;
										htiTemp = TVI_FIRST;
									}
									else {
										// 子を付けられないので親に付ける（選択アイテムの下に付く）
										htiParent = TreeView_GetParent( hwndTreeRes, htiTemp );
										if (htiParent == nullptr) {
											// 取れなかったらRoot
											htiParent = TVI_ROOT;
										}
									}
								}
								else {
									// 取れなかったらRoot
									htiParent = TVI_ROOT;
									htiTemp = TVI_LAST;
								}
							}
						}
						else {
							// 挿入(上)、区切線
							// 挿入先を探る
							htiParent = TreeView_GetParent( hwndTreeRes, htiTemp );
							if (htiParent == nullptr) {
								// 取れなかったらRootのトップ
								htiParent = TVI_ROOT;
								htiTemp = TVI_FIRST;
							}
							else {
								// 一つ手前
								htiTemp = TreeView_GetPrevSibling( hwndTreeRes, htiTemp );
								if (htiTemp == nullptr) {
									// 取れなかったら親の最初
									htiTemp = TVI_FIRST;
								}
							}
						}
					}

					// TreeViewに挿入
					pFuncWk = &draft->entries[draft->nextId];
					pFuncWk->m_nFunc = eFuncCode;
					pFuncWk->m_sName = szLabel;
					pFuncWk->m_bDupErr = false;
					pFuncWk->m_bIsNode = (wID == IDC_BUTTON_INSERT_NODE);
					pFuncWk->m_sKey[0] = L'\0';
					tvis.item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_CHILDREN;
					tvis.hParent = htiParent;
					tvis.hInsertAfter = htiTemp;
					tvis.item.pszText = const_cast<WCHAR*>(szLabel);
					tvis.item.lParam = draft->nextId++;
					tvis.item.cChildren = ( wID == IDC_BUTTON_INSERT_NODE );
					htiItem = TreeView_InsertItem( hwndTreeRes, &tvis );
					if (!htiItem) {
						draft->entries.erase(tvis.item.lParam);
						return TRUE;
					}
					// 展開
					if (htiParent != TVI_ROOT) {
						TreeView_Expand( hwndTreeRes, htiParent, TVE_EXPAND );
					}
					TreeView_SelectItem( hwndTreeRes, htiItem );

					// リストを1つ進める
					switch (wID) {
					case IDC_BUTTON_INSERT:				// 挿入
					case IDC_BUTTON_INSERT_A:			// 挿入
					case IDC_BUTTON_ADD:				// 追加
						ApiWrap::List_SetCurSel( hwndListFunk, nIdxFunc+1 );
						break;
					default:
						break;
					}
					break;
				}

				case IDC_BUTTON_UP:
					htiItem = TreeView_GetSelection( hwndTreeRes );
					if (htiItem == nullptr) {
						break;
					}
					htiTemp = TreeView_GetPrevSibling( hwndTreeRes, htiItem );
					if (htiTemp == nullptr) {
						// そのエリアで最初
						break;
					}

					if (!draft->Move(hwndTreeRes, htiItem, htiTemp, false)) return TRUE;
					break;

				case IDC_BUTTON_DOWN:
					htiItem = TreeView_GetSelection( hwndTreeRes );
					if (htiItem == nullptr) {
						break;
					}
					htiTemp = TreeView_GetNextSibling( hwndTreeRes, htiItem );
					if (htiTemp == nullptr) {
						// そのエリアで最後
						break;
					}

					htiTemp2 = draft->Move(hwndTreeRes, htiTemp, htiItem, false);
					if (htiTemp2) TreeView_SelectItem(hwndTreeRes, htiTemp2);
					break;

				case IDC_BUTTON_RIGHT:
					htiItem = TreeView_GetSelection( hwndTreeRes );
					if (htiItem == nullptr) {
						break;
					}
					htiTemp = TreeView_GetPrevSibling( hwndTreeRes, htiItem );
					if (htiTemp == nullptr) {
						// そのエリアで最初
						break;
					}
					// ノード確認
					tvi.mask = TVIF_HANDLE | TVIF_PARAM | TVIF_CHILDREN;
					tvi.hItem = htiTemp;
					if (!TreeView_GetItem( hwndTreeRes, &tvi )) {
						// エラー
						break;
					}
					if (tvi.cChildren) {
						// 直前がノード

						htiTemp2 = draft->Move(hwndTreeRes, htiTemp, htiItem, true);
						if (htiTemp2) TreeView_SelectItem(hwndTreeRes, htiTemp2);
					}
					else {
						// ノードが無い
						break;
					}
					break;

				case IDC_BUTTON_LEFT:
					htiItem = TreeView_GetSelection( hwndTreeRes );
					if (htiItem == nullptr) {
						break;
					}
					htiParent = TreeView_GetParent( hwndTreeRes, htiItem );
					if (htiParent == nullptr) {
						// Root
						break;
					}
					htiTemp2 = draft->Move(hwndTreeRes, htiParent, htiItem, false);
					if (htiTemp2) TreeView_SelectItem(hwndTreeRes, htiTemp2);
					break;

				case IDC_BUTTON_CHECK:		// メニューの検査
					{
						std::wstring sErrMsg;
						if (Check_MainMenu( hwndTreeRes, sErrMsg )) {
							InfoMessage( hwndDlg, LS(STR_PROPCOMMAINMENU_OK));
						}
						else {
							WarningMessage( hwndDlg, sErrMsg.c_str() );
						}
					}
					break;

				case IDC_BUTTON_EXPAND:		// ツリー全開
					ApiWrap::TreeView_ExpandAll( hwndTreeRes, true );
					break;

				case IDC_BUTTON_COLLAPSE:	// ツリー全閉
					ApiWrap::TreeView_ExpandAll( hwndTreeRes, false );
					break;
				default:
					break;
				}

				break;
			default:
				break;
			}
		}
		break;

	case WM_TIMER:
		SetDlgItemsEnableState( hwndDlg, hwndTreeRes, hwndComboFunkKind, hwndListFunk, Lookup(), draft->specialFunctions );
		break;
	case WM_DESTROY:
		m_mainMenuRefresh.Stop();

		// ワークのクリア
		if (hwndTreeRes) ::RemoveWindowSubclass(hwndTreeRes, &TreeViewProc, 0);
		m_mainMenuDraft.reset();
		break;

	case WM_HELP:
	case WM_CONTEXTMENU:
		return event.ShowHelp(p_helpids);
	default:
		break;
	}
	return FALSE;
}

// & の補完
static std::wstring	SupplementAmpersand( std::wstring sLavel)
{
	size_t	nPos =0;
	while ((nPos = sLavel.find( L'&', nPos)) != std::wstring::npos) {
		if (sLavel[nPos+1] != L'&') {
			// &&でない
			sLavel.replace( nPos, 1, L"&&");
		}
		nPos +=2;
	}
	return sLavel;
}

// & の削除
static std::wstring	RemoveAmpersand( std::wstring sLavel)
{
	size_t	nPos =0;
	while ((nPos = sLavel.find( L'&', nPos)) != std::wstring::npos) {
		if (sLavel[nPos+1] == L'&') {
			// &&
			sLavel.replace( nPos, 1, L"");
		}
		nPos ++;
	}
	return sLavel;
}

/* ダイアログデータの設定 MainMenu */
void CPropMainMenu::SetData( cxx::WindowMessage::Handle hwndDlg )
{
	const auto draft = m_mainMenuDraft;
	if (!draft) return;
	const CMainMenu* pcMenuTBL = m_Common.m_sMainMenu.m_cMainMenuTbl;
	const CMainMenu* pcFunc;
	const int		MAX_LABEL_CCH = 256+10;
	WCHAR			szLabel[MAX_LABEL_CCH];
	int				nCurLevel;
	HTREEITEM		htiItem;
	HTREEITEM		htiParent;
	TV_INSERTSTRUCT	tvis;			// 挿入用
	SMainMenuWork*	pFuncWk;		// 機能(work)
	int 			i;

	/* 機能種別一覧に文字列をセット（コンボボックス） */
	const auto hwndCombo = ::GetDlgItem(hwndDlg, IDC_COMBO_FUNCKIND);
	Lookup().SetCategory2Combo( hwndCombo );

	// 特別機能追加
	draft->specialFunctions = ApiWrap::Combo_AddString( hwndCombo, LS( STR_SPECIAL_FUNC ) );

	/* 種別の先頭の項目を選択（コンボボックス）*/
	ApiWrap::Combo_SetCurSel( hwndCombo, 0 );

	// ワーク、TreeViewの初期化
	draft->entries.clear();

	const auto hwndTreeRes = ::GetDlgItem(hwndDlg, IDC_TREE_RES);
	TreeView_DeleteAllItems( hwndTreeRes );

	// アクセスキーを( )付で表示
	const auto hwndCheck = ::GetDlgItem(hwndDlg, IDC_CHECK_KEY_PARENTHESES);
	ApiWrap::BtnCtl_SetCheck( hwndCheck, m_Common.m_sMainMenu.m_bMainMenuKeyParentheses );

	/* メニュー項目一覧と内部データをセット（TreeView）*/
	nCurLevel = 0;
	htiParent = TVI_ROOT;
	htiItem = TreeView_GetRoot( hwndTreeRes );
	for (i = 0; i < m_Common.m_sMainMenu.m_nMainMenuNum; i++) {
		pcFunc = &pcMenuTBL[i];
		if (pcFunc->Level() < nCurLevel) {
			// Level Up
			for (; pcFunc->Level() < nCurLevel; nCurLevel--) {
				htiParent = (htiParent == TVI_ROOT) ? TVI_ROOT : TreeView_GetParent( hwndTreeRes, htiParent );
				if (htiParent == nullptr)		htiParent = TVI_ROOT;
			}
		}
		else if (pcFunc->Level() > nCurLevel) {
			// Level Down
			for ( htiParent = htiItem, nCurLevel++; pcFunc->Level() < nCurLevel; nCurLevel++) {
				// 実行されることは無いはず（データが正常ならば）
				htiParent = TreeView_GetChild( hwndTreeRes, htiItem );
				if (htiParent == nullptr)		htiParent = htiItem;
			}
		}

		// 内部データを作成
		pFuncWk = &draft->entries[draft->nextId];
		pFuncWk->m_nFunc = pcFunc->Command();
		pFuncWk->m_bIsNode = false;
		switch (pcFunc->Type()) {
			case T_LEAF:
				Lookup().Funccode2Name( pcFunc->Command(), szLabel, MAX_LABEL_CCH );
				pFuncWk->m_sName = szLabel;
				break;
			case T_SEPARATOR:
				pFuncWk->m_sName = LS(STR_PROPCOMMAINMENU_SEP);
				break;
			case T_SPECIAL:
				// 2014.05.04 各国語対応
				pFuncWk->m_sName = LS(pcFunc->Command());
				break;
			case T_NODE:
				pFuncWk->m_bIsNode = true;
				// ラベル編集後のノードはiniから、それ以外はリソースからラベルを取得 2012.10.14 syat 各国語対応
				if (pFuncWk->m_nFunc == F_NODE) {
					pFuncWk->m_sName = RemoveAmpersand( pcFunc->Name() );
				} else {
					pFuncWk->m_sName = LS( pFuncWk->m_nFunc );
				}
				break;
		}
		wcscpy(pFuncWk->m_sKey, pcFunc->Key());
		pFuncWk->m_bDupErr = false;
		// TreeViewに挿入
		tvis.item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_CHILDREN;
		tvis.hParent = htiParent;
		tvis.hInsertAfter = TVI_LAST;
		tvis.item.pszText = pFuncWk->DisplayLabel();
		tvis.item.lParam = draft->nextId++;								// 内部データインデックスのインクリメント
		tvis.item.cChildren = ( pcFunc->Type() == T_NODE );
		htiItem = TreeView_InsertItem( hwndTreeRes, &tvis );
	}
}

/* ダイアログデータの取得 MainMenu */
int CPropMainMenu::GetData( cxx::WindowMessage::Handle hwndDlg )
{
	HTREEITEM		htiItem;
	const auto pending = std::make_unique<CommonSetting_MainMenu>(m_Common.m_sMainMenu);
	auto& menu = *pending;

	// アクセスキーを( )付で表示
	const auto hwndCheck = ::GetDlgItem(hwndDlg, IDC_CHECK_KEY_PARENTHESES);
	menu.m_bMainMenuKeyParentheses = (ApiWrap::BtnCtl_GetCheck( hwndCheck ) != 0);

	// メニュートップ項目をセット
	menu.m_nMainMenuNum = 0;
	memset( menu.m_nMenuTopIdx, -1, sizeof(menu.m_nMenuTopIdx) );

	const auto hwndTreeRes = ::GetDlgItem(hwndDlg, IDC_TREE_RES);

	htiItem = TreeView_GetRoot( hwndTreeRes );
	bool hasOptions = false;
	if (!GetDataTree(hwndTreeRes, htiItem, 0, hasOptions, menu)) return FALSE;
	m_Common.m_sMainMenu = menu;
	return TRUE;
}

/* ダイアログデータの取得 TreeViewの 1 level */
bool CPropMainMenu::GetDataTree( cxx::WindowMessage::Handle hwndTree, HTREEITEM htiTrg, int nLevel, bool& bOptionOk, CommonSetting_MainMenu& menu )
{
	const auto draft = m_mainMenuDraft;
	if (!draft) return false;
	CMainMenu* pcMenuTBL = menu.m_cMainMenuTbl;
	HTREEITEM		s;
	HTREEITEM		ts;
	TV_ITEM			tvi;			// 取得用
	SMainMenuWork*	pFuncWk;		// 機能(work)
	int 			nTopCount = 0;

	for (s = htiTrg; s != nullptr; s = TreeView_GetNextSibling( hwndTree, s )) {
		if (menu.m_nMainMenuNum >= MAX_MAINMENU) {
			// 登録数 over
			return false;
		}
		tvi.mask = TVIF_HANDLE | TVIF_PARAM | TVIF_CHILDREN;
		tvi.hItem = s;
		if (!TreeView_GetItem( hwndTree, &tvi )) {
			// Error
			return false;
		}
		pFuncWk = draft->Find(tvi.lParam);
		if (!pFuncWk) return false;

		if (nLevel == 0) {
			if (nTopCount >= MAX_MAINMENU_TOP) {
				continue;
			}
			// Top Levelの記録
			menu.m_nMenuTopIdx[nTopCount++] = menu.m_nMainMenuNum;
		}
		const auto function = pFuncWk->m_nFunc;
		EMainMenuType type;
		std::wstring name;
		if (function == F_NODE) {
			type = T_NODE;
			name = SupplementAmpersand(pFuncWk->m_sName);
			if (name.size() > MAX_MAIN_MENU_NAME_LEN) return false;
		} else if (function == F_SEPARATOR) {
			type = T_SEPARATOR;
		} else if (pFuncWk->m_bIsNode) {
			// コマンド定義外のノード名はリソースから取得する。
			type = T_NODE;
		} else if (function >= F_SPECIAL_FIRST && function <= F_SPECIAL_LAST) {
			type = T_SPECIAL;
		} else {
			if (function == F_OPTION) bOptionOk = true;
			type = T_LEAF;
		}
		pcMenuTBL[menu.m_nMainMenuNum++] = CMainMenu::Create(type, function, nLevel, pFuncWk->m_sKey[0], name);

		if (tvi.cChildren) {
			ts = TreeView_GetChild( hwndTree, s );	//	子の取得
			if (ts != nullptr) {
				if (!GetDataTree( hwndTree, ts, nLevel+1, bOptionOk, menu )) {
					return false;
				}
			}
		}
	}

	if (nLevel == 0 && !bOptionOk) {
		// 共通設定が無い
		if (nTopCount < MAX_MAINMENU_TOP && menu.m_nMainMenuNum+1 < MAX_MAINMENU) {
			// Top Levelの記録
			menu.m_nMenuTopIdx[nTopCount++] = menu.m_nMainMenuNum;
			// Top Levelの追加（ダミー）
			pcMenuTBL[menu.m_nMainMenuNum++] = CMainMenu::Create(T_NODE, F_NODE, nLevel++, L'\0', L"auto_add");
		}
		else {
			// 末尾に追加を指定
			nLevel = 1;
		}
		if (menu.m_nMainMenuNum < MAX_MAINMENU) {
			// 共通設定
			pcMenuTBL[menu.m_nMainMenuNum++] = CMainMenu::Create(T_LEAF, F_OPTION, nLevel);
		}
		else {
			// 登録数 over
			return false;
		}
	}

	return true;
}

/* メインメニュー設定をインポートする */
void CPropMainMenu::Import( cxx::WindowMessage::Handle hwndDlg )
{
	CImpExpMainMenu	cImpExp( m_Common );

	// インポート
	if (!cImpExp.ImportUI( G_AppInstance(), hwndDlg )) {
		// インポートをしていない
		return;
	}
	SetData( hwndDlg );
}

/* メインメニュー設定をエクスポートする */
void CPropMainMenu::Export( cxx::WindowMessage::Handle hwndDlg )
{
	CImpExpMainMenu	cImpExp( m_Common );

	if (!GetData(hwndDlg)) {
		ErrorMessage(hwndDlg, L"%ls", LS(STR_PROPCOMMAINMENU_ERR1));
		return;
	}

	// エクスポート
	if (!cImpExp.ExportUI( G_AppInstance(), hwndDlg )) {
		// エクスポートをしていない
		return;
	}
}

// 子孫を含めて複製できなければ、作成途中のツリーだけを取り消す。
static HTREEITEM CopyMenuTree(cxx::WindowMessage::Handle tree, HTREEITEM parent,
	HTREEITEM after, HTREEITEM source)
{
	WCHAR label[MAX_MAIN_MENU_NAME_LEN + 10]{};
	TV_ITEM item{};
	item.mask = TVIF_HANDLE | TVIF_TEXT | TVIF_PARAM | TVIF_CHILDREN | TVIF_STATE;
	item.hItem = source;
	item.pszText = label;
	item.cchTextMax = static_cast<int>(std::size(label));
	item.stateMask = TVIS_EXPANDED;
	if (!TreeView_GetItem(tree, &item)) return nullptr;

	TV_INSERTSTRUCT insert{};
	insert.hParent = parent;
	insert.hInsertAfter = after;
	insert.item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_CHILDREN;
	insert.item.pszText = label;
	insert.item.lParam = item.lParam;
	insert.item.cChildren = item.cChildren;
	const auto copy = TreeView_InsertItem(tree, &insert);
	if (!copy) return nullptr;

	for (auto child = TreeView_GetChild(tree, source); child; child = TreeView_GetNextSibling(tree, child)) {
		if (!CopyMenuTree(tree, copy, TVI_LAST, child)) {
			TreeView_DeleteItem(tree, copy);
			return nullptr;
		}
	}
	if (item.state & TVIS_EXPANDED) TreeView_Expand(tree, copy, TVE_EXPAND);
	return copy;
}

HTREEITEM CPropMainMenu::MainMenuDraft::Move(cxx::WindowMessage::Handle tree, HTREEITEM destination,
	HTREEITEM source, bool asChild)
{
	if (moving) return nullptr;
	// 複製・削除の通知では両方のツリーが同じ項目 ID を指す。
	moving = true;
	const auto parent = asChild ? destination : TreeView_GetParent(tree, destination);
	auto copy = CopyMenuTree(tree, parent, asChild ? TVI_LAST : destination, source);
	if (copy && !TreeView_DeleteItem(tree, source)) {
		TreeView_DeleteItem(tree, copy);
		copy = nullptr;
	}
	moving = false;
	return copy;
}

// メニュー検査一回分の集計。子メニューまで同じ集計を渡す。
class CPropMainMenu::MenuCheck final {
	friend class CPropMainMenu;
	bool bOptionOk = false;
	int nMenuNum = 0;
	int nTopNum = 0;
	int nDupErrNum = 0;
	int nNoSetErrNum = 0;
	HTREEITEM htiErr = nullptr;
};

// メニューの検査
bool CPropMainMenu::Check_MainMenu( 
	cxx::WindowMessage::Handle	hwndTree,		// handle to TreeView
	std::wstring&	sErrMsg			// エラーメッセージ
)
{
	HTREEITEM		htiItem;
	
	sErrMsg.clear();
	
	htiItem = TreeView_GetRoot( hwndTree );

	MenuCheck check;
	return Check_MainMenu_Sub(hwndTree, htiItem, 0, sErrMsg, check);
}

// メニューの検査 TreeViewの 1 level
bool CPropMainMenu::Check_MainMenu_Sub(
	cxx::WindowMessage::Handle		hwndTree,		// handle to dialog box
	HTREEITEM 	htiTrg,			// ターゲット
	int 		nLevel,
	std::wstring& sErrMsg, MenuCheck& check)
{
	const auto draft = m_mainMenuDraft;
	if (!draft) return false;
	bool			bRet = true;
	EMainMenuType	nType;
	HTREEITEM		s;
	HTREEITEM		ts;
	TV_ITEM			tvi;							// 取得用
	SMainMenuWork*	pFuncWk;						// 機能(work)
	std::map< WCHAR, HTREEITEM >	mKey;			// 重複エラー検出用

	for (s = htiTrg; s != nullptr; s = TreeView_GetNextSibling( hwndTree, s )) {
		// メニュー数のカウント
		check.nMenuNum++;
		if (nLevel == 0) {
			check.nTopNum++;
		}
		tvi.mask = TVIF_HANDLE | TVIF_PARAM | TVIF_CHILDREN;
		tvi.hItem = s;
		if (!TreeView_GetItem( hwndTree, &tvi )) {
			// Error
			sErrMsg = LS(STR_PROPCOMMAINMENU_ERR1);
			return false;
		}
		pFuncWk = draft->Find(tvi.lParam);
		if (!pFuncWk) {
			sErrMsg = LS(STR_PROPCOMMAINMENU_ERR1);
			return false;
		}
		switch (pFuncWk->m_nFunc) {
		case F_NODE:
			nType = T_NODE;
			break;
		case F_SEPARATOR:
			nType = T_SEPARATOR;
			break;
		default:
			if (pFuncWk->m_nFunc >= F_SPECIAL_FIRST && pFuncWk->m_nFunc <= F_SPECIAL_LAST) {
				nType = T_SPECIAL;
			}
			else if (pFuncWk->m_bIsNode) {
				nType = T_NODE;
			}
			else {
				if (pFuncWk->m_nFunc == F_OPTION) {
					check.bOptionOk = true;
				}
				nType = T_LEAF;
			}
			break;
		}
		if (pFuncWk->m_sKey[0] == '\0') {
			if (nType == T_NODE || nType == T_LEAF) {
				// 未設定
				if (check.nNoSetErrNum == 0) {
					if (check.htiErr == nullptr) {
						check.htiErr = s;
					}
				}
				TreeView_SelectItem( hwndTree, s );
				check.nNoSetErrNum++;
			}
		}
		else {
			auto itKey = mKey.find( pFuncWk->m_sKey[0] );
			if (itKey == mKey.end()) {
				mKey[pFuncWk->m_sKey[0]] = s;

				if (pFuncWk->m_bDupErr) {
					// 目印クリア
					pFuncWk->m_bDupErr = false;
					tvi.mask = TVIF_HANDLE | TVIF_TEXT | TVIF_PARAM;
					tvi.pszText =  pFuncWk->DisplayLabel();
					TreeView_SetItem( hwndTree , &tvi );		//	キー設定結果を反映
				}
			}
			else {
				// 重複エラー
				if (check.nDupErrNum == 0) {
					if (check.htiErr == nullptr) {
						check.htiErr = mKey[pFuncWk->m_sKey[0]];
					}
				}
				TreeView_SelectItem( hwndTree, mKey[pFuncWk->m_sKey[0]] );

				check.nDupErrNum++;

				// 目印設定
				pFuncWk->m_bDupErr = true;
				tvi.mask = TVIF_HANDLE | TVIF_TEXT | TVIF_PARAM;
				tvi.pszText = pFuncWk->DisplayLabel();
				TreeView_SetItem( hwndTree , &tvi );		//	キー設定結果を反映

				// 目印設定（元分）
				tvi.mask = TVIF_HANDLE | TVIF_PARAM | TVIF_CHILDREN;
				tvi.hItem = mKey[pFuncWk->m_sKey[0]];
				if (!TreeView_GetItem( hwndTree, &tvi )) {
					// Error
					sErrMsg = LS(STR_PROPCOMMAINMENU_ERR1);
					return false;
				}
				auto* original = draft->Find(tvi.lParam);
				if (!original) {
					sErrMsg = LS(STR_PROPCOMMAINMENU_ERR1);
					return false;
				}
				if (!original->m_bDupErr) {
					original->m_bDupErr = true;
					tvi.mask = TVIF_HANDLE | TVIF_TEXT | TVIF_PARAM;
					tvi.pszText = original->DisplayLabel();
					TreeView_SetItem( hwndTree , &tvi );		//	キー設定結果を反映
				}
			}
		}
		if (tvi.cChildren) {
			ts = TreeView_GetChild( hwndTree, s );	//	子の取得
			if (ts != nullptr) {
				if (!Check_MainMenu_Sub( hwndTree, ts, nLevel+1, sErrMsg, check )) {
					// 内部エラー
					return false;
				}
			}
		}
	}

	if (nLevel == 0) {
		sErrMsg.clear();
		if (!check.bOptionOk) {
			sErrMsg += LS(STR_PROPCOMMAINMENU_ERR2);
			bRet = false;
		}
		if (check.nTopNum > MAX_MAINMENU_TOP) {
			sErrMsg += LS(STR_PROPCOMMAINMENU_ERR3);
			bRet = false;
		}
		if (check.nMenuNum > MAX_MAINMENU) {
			sErrMsg += LS(STR_PROPCOMMAINMENU_ERR4);
			bRet = false;
		}
		if (check.nDupErrNum > 0) {
			sErrMsg += LS(STR_PROPCOMMAINMENU_ERR5);
			bRet = false;
		}
		if (check.nNoSetErrNum > 0) {
			sErrMsg += LS(STR_PROPCOMMAINMENU_ERR6);
			bRet = false;
		}
		if (check.htiErr != nullptr) {
			TreeView_SelectItem( hwndTree, check.htiErr );
			TreeView_SelectSetFirstVisible( hwndTree, check.htiErr );
		}
	}
	return bRet;
}
