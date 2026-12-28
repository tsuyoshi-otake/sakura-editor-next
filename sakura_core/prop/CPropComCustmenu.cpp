/*!	@file
	共通設定ダイアログボックス、「カスタムメニュー」ページ

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000-2001, genta, MIK, jepro
	Copyright (C) 2002, YAZAKI, MIK, aroka
	Copyright (C) 2003, KEITA
	Copyright (C) 2006, ryoji
	Copyright (C) 2007, ryoji
	Copyright (C) 2009, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#include "StdAfx.h"
#include <algorithm>
#include "prop/CPropCommon.h"
#include "dlg/CDlgInput1.h"
#include "env/CShareData.h"
#include "util/shell.h"
#include "util/window.h"
#include "typeprop/CImpExpManager.h"	// 20210/4/23 Uchi
#include "apiwrap/StdApi.h"
#include "apiwrap/StdControl.h"
#include "sakura_rc.h"
#include "sakura.hh"


//@@@ 2001.02.04 Start by MIK: Popup Help
static const DWORD p_helpids[] = {	//10100
	IDC_BUTTON_DELETE,				HIDC_BUTTON_DELETE,				//メニューから機能削除
	IDC_BUTTON_INSERTSEPARATOR,		HIDC_BUTTON_INSERTSEPARATOR,	//セパレータ挿入
	IDC_BUTTON_INSERT,				HIDC_BUTTON_INSERT,				//メニューへ機能挿入
	IDC_BUTTON_ADD,					HIDC_BUTTON_ADD,				//メニューへ機能追加
	IDC_BUTTON_UP,					HIDC_BUTTON_UP,					//メニューの機能を上へ移動
	IDC_BUTTON_DOWN,				HIDC_BUTTON_DOWN,				//メニューの機能を下へ移動
	IDC_BUTTON_IMPORT,				HIDC_BUTTON_IMPORT,				//インポート
	IDC_BUTTON_EXPORT,				HIDC_BUTTON_EXPORT,				//エクスポート
	IDC_COMBO_FUNCKIND,				HIDC_COMBO_FUNCKIND,			//機能の種別
	IDC_COMBO_MENU,					HIDC_COMBO_MENU,				//メニューの種別
	IDC_EDIT_MENUNAME,				HIDC_EDIT_MENUNAME,				//メニュー名		// 2009.02.20 ryoji
	IDC_BUTTON_MENUNAME,			HIDC_BUTTON_MENUNAME,			//メニュー名設定	// 2009.02.20 ryoji
	IDC_LIST_FUNC,					HIDC_LIST_FUNC,					//機能一覧
	IDC_LIST_RES,					HIDC_LIST_RES,					//メニュー一覧
	IDC_CHECK_SUBMENU,				HIDC_CHECK_SUBMENU,				//サブメニューとして表示
//	IDC_LABEL_MENUFUNCKIND,			-1,
//	IDC_LABEL_MENUCHOICE,			-1,
//	IDC_LABEL_MENUFUNC,				-1,
//	IDC_LABEL_MENU,					-1,
//	IDC_LABEL_MENUKEYCHANGE,		-1,
//	IDC_STATIC,						-1,
	0, 0
};
//@@@ 2001.02.04 End


static void SetDlgItemsEnableState(
	cxx::WindowMessage::Handle hwndDlg,
	cxx::WindowMessage::Handle hwndCOMBO_MENU,
	cxx::WindowMessage::Handle hwndLIST_RES,
	cxx::WindowMessage::Handle hwndCOMBO_FUNCKIND,
	cxx::WindowMessage::Handle hwndLIST_FUNC,
	const CFuncLookup& cLookup,
	const CommonSetting& common,
	int nSpecialFuncsNum
)
{
	int nIdx1 = ApiWrap::Combo_GetCurSel( hwndCOMBO_MENU );
	int nIdx2 = ApiWrap::List_GetCurSel( hwndLIST_RES );
	int nIdx3 = ApiWrap::Combo_GetCurSel( hwndCOMBO_FUNCKIND );
	int nIdx4 = ApiWrap::List_GetCurSel( hwndLIST_FUNC );
	int i = ApiWrap::List_GetCount( hwndLIST_RES );
	if( LB_ERR == nIdx2	){
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_DELETE ), FALSE );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_UP ), FALSE );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_DOWN ), FALSE );
	}else{
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_DELETE ), TRUE );
		if( nIdx2 <= 0 ){
			::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_UP ), FALSE );
		}else{
			::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_UP ), TRUE );
		}
		if( nIdx2 + 1 >= i ){
			::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_DOWN ), FALSE );
		}else{
			::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_DOWN ), TRUE );
		}
	}
	if( LB_ERR == nIdx2 || LB_ERR == nIdx4 ){
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_INSERT ), FALSE );
	}else{
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_INSERT ), TRUE );
	}
	if( LB_ERR == nIdx4 ){
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_ADD ), FALSE );
	}else{
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_ADD ), TRUE );
	}
	if( MAX_CUSTOM_MENU_ITEMS <= common.m_sCustomMenu.m_nCustMenuItemNumArr[nIdx1] ){
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_INSERTSEPARATOR ), FALSE );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_INSERT ), FALSE );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_ADD ), FALSE );
	}
	if( CB_ERR != nIdx3 && LB_ERR != nIdx4 &&
		cLookup.Pos2FuncCode( nIdx3, nIdx4 ) == 0 &&
		!(nIdx3 == nSpecialFuncsNum && 0 <= nIdx4 && nIdx4 < nsFuncCode::nFuncList_Special_Num)
	){
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_INSERT ), FALSE );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_ADD ), FALSE );
	}
}

/* Custom menu メッセージ処理 */
INT_PTR CPropCustmenu::DispatchEvent(const Event& event)
{
	const auto& [hwndDlg, uMsg, wParam, lParam] = event;
	const auto* pNMHDR = event.Notification();
	const auto hwndCOMBO_FUNCKIND = ::GetDlgItem(hwndDlg, IDC_COMBO_FUNCKIND);
	const auto hwndLIST_FUNC = ::GetDlgItem(hwndDlg, IDC_LIST_FUNC);
	const auto hwndCOMBO_MENU = ::GetDlgItem(hwndDlg, IDC_COMBO_MENU);
	const auto hwndLIST_RES = ::GetDlgItem(hwndDlg, IDC_LIST_RES);


	int			nIdx1;
	int			nIdx2;
	int			nIdx3;
	int			nIdx4;

	CDlgInput1	cDlgInput1;

	switch( uMsg ){
	case WM_INITDIALOG:
		/* ダイアログデータの設定 Custom menu */
		SetData( hwndDlg );

		/* キー選択時の処理 */
		::SendMessageCmd( hwndDlg, WM_COMMAND, MAKELONG( IDC_COMBO_FUNCKIND, CBN_SELCHANGE ), cxx::WindowMessage::ToLong(hwndCOMBO_FUNCKIND) );

		StartPageRefresh(hwndDlg, m_customMenuRefresh);
		SetDlgItemsEnableState( hwndDlg, hwndCOMBO_MENU, hwndLIST_RES, hwndCOMBO_FUNCKIND, hwndLIST_FUNC, Lookup(), m_Common, m_specialFuncsNum );

		return TRUE;

	case WM_NOTIFY:
		switch( pNMHDR->code ){
		case PSN_HELP:
			OnHelp( hwndDlg, IDD_PROP_CUSTMENU );
			return TRUE;
		case PSN_KILLACTIVE:
//			MYTRACE( L"Custom menu PSN_KILLACTIVE\n" );
			// 各操作が編集用の設定へ即時反映するため、離脱時の転記は不要。
			return TRUE;
//@@@ 2002.01.03 YAZAKI 最後に表示していたシートを正しく覚えていないバグ修正
		case PSN_SETACTIVE:
			ActivatePage(ID_PROPCOM_PAGENUM_CUSTMENU);

			// 表示を更新する（マクロ設定画面でのマクロ名変更を反映）	// 2007.11.02 ryoji
			nIdx1 = ApiWrap::Combo_GetCurSel( hwndCOMBO_MENU );
			nIdx2 = ApiWrap::List_GetCurSel( hwndLIST_RES );
			nIdx3 = ApiWrap::Combo_GetCurSel( hwndCOMBO_FUNCKIND );
			nIdx4 = ApiWrap::List_GetCurSel( hwndLIST_FUNC );
			if( nIdx1 != CB_ERR ){
				::SendMessage( hwndDlg, WM_COMMAND, MAKEWPARAM( IDC_COMBO_MENU, CBN_SELCHANGE ), cxx::WindowMessage::ToLong(hwndCOMBO_MENU) );
				if( nIdx2 != LB_ERR ){
					ApiWrap::List_SetCurSel( hwndLIST_RES, nIdx2 );
				}
			}
			if( nIdx3 != CB_ERR ){
				::SendMessage( hwndDlg, WM_COMMAND, MAKEWPARAM( IDC_COMBO_FUNCKIND, CBN_SELCHANGE ), cxx::WindowMessage::ToLong(hwndCOMBO_FUNCKIND) );
				if( nIdx4 != LB_ERR ){
					ApiWrap::List_SetCurSel( hwndLIST_FUNC, nIdx4 );
				}
			}
			return TRUE;
		default:
			break;
		}
		break;

	case WM_COMMAND: {
		WCHAR szLabel[300]{};
		const WORD wNotifyCode = HIWORD(wParam);	/* 通知コード */
		const WORD wID = LOWORD(wParam);			/* 項目ID､ コントロールID､ またはアクセラレータID */
		const auto hwndCtl = cxx::WindowMessage::Sender(lParam);		/* コントロールのハンドル */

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
			case IDC_BUTTON_MENUNAME:
				WCHAR buf[ MAX_CUSTOM_MENU_NAME_LEN + 1 ];
				//	メニュー文字列の設定
				nIdx1 = ApiWrap::Combo_GetCurSel( hwndCOMBO_MENU );
				if( CB_ERR == nIdx1 ){
					break;
				}
				ApiWrap::DlgItem_GetText( hwndDlg, IDC_EDIT_MENUNAME,
					m_Common.m_sCustomMenu.m_szCustMenuNameArr[nIdx1], MAX_CUSTOM_MENU_NAME_LEN );
				//	Combo Boxも変更 削除＆再登録
				ApiWrap::Combo_DeleteString( hwndCOMBO_MENU, nIdx1 );
				ApiWrap::Combo_InsertString( hwndCOMBO_MENU, nIdx1,
					Lookup().Custmenu2Name( nIdx1, buf, int(std::size(buf)) ) );
				// 削除すると選択が解除されるので，元に戻す
				ApiWrap::Combo_SetCurSel( hwndCOMBO_MENU, nIdx1 );
				return TRUE;
			default:
				break;
			}
			break;	/* BN_CLICKED */
		default:
			break;
		}

		if( hwndCOMBO_MENU == hwndCtl ){
			switch( wNotifyCode ){
			case CBN_SELCHANGE:
				nIdx1 = ApiWrap::Combo_GetCurSel( hwndCOMBO_MENU );
				if( CB_ERR == nIdx1 ){
					break;
				}
				SetDataMenuList( hwndDlg, nIdx1 );
				break;	/* CBN_SELCHANGE */
			default:
				break;
			}
		}else
		if( hwndLIST_RES == hwndCtl ){
			switch( wNotifyCode ){
			case LBN_DBLCLK: {
				nIdx1 = ApiWrap::Combo_GetCurSel( hwndCOMBO_MENU );
				if( CB_ERR == nIdx1 ){
					break;
				}
				nIdx2 = ApiWrap::List_GetCurSel( hwndLIST_RES );
				if( LB_ERR == nIdx2 ){
					break;
				}

				if( 0 == m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][nIdx2] ){
					break;
				}

//			idListBox = (int) LOWORD(wParam);	// identifier of list box
//			hwndListBox = cxx::WindowMessage::Sender(lParam);		// handle of list box
				WCHAR		szKey[2];
				auto_sprintf( szKey, L"%hc", m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][nIdx2] );
				{
					BOOL bDlgInputResult = cDlgInput1.DoModal(
						G_AppInstance(),
						hwndDlg,
						LS(STR_PROPCOMCUSTMENU_AC1),
						LS(STR_PROPCOMCUSTMENU_AC2),
						1,
						szKey
					);
					if( !bDlgInputResult ){
						return TRUE;
					}
				}
				//	Oct. 3, 2001 genta
				Lookup().Funccode2Name( m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][nIdx2], szLabel, 255 );

				{
					KEYCODE keycode[MB_LEN_MAX]{};
					int bytes = 0;
					wctomb_s(&bytes, keycode, std::size(keycode), szKey[0]);
					m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][nIdx2] = keycode[0];
				}
//@@@ 2002.01.08 YAZAKI カスタムメニューでアクセスキーを消した時、左カッコ ( がメニュー項目に一回残るバグ修正
				WCHAR szLabel2[304]{};
				if (m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][nIdx2]){
					auto_sprintf( szLabel2, L"%s(%hc)",
						szLabel,
						m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][nIdx2]
					);
				}
				else {
					auto_sprintf( szLabel2, L"%ls", szLabel );
				}

				ApiWrap::List_InsertString( hwndLIST_RES, nIdx2, szLabel2 );
				ApiWrap::List_DeleteString( hwndLIST_RES, nIdx2 + 1 );
				break;
			}
			case LBN_SELCHANGE:
				nIdx1 = ApiWrap::Combo_GetCurSel( hwndCOMBO_MENU );
				if( CB_ERR == nIdx1 ){
					break;
				}

				if( MAX_CUSTOM_MENU_ITEMS <= m_Common.m_sCustomMenu.m_nCustMenuItemNumArr[nIdx1] ){
					break;
				}

				nIdx2 = ApiWrap::List_GetCurSel( hwndLIST_RES );
				if( LB_ERR == nIdx2 ){
					break;
				}

				/* キー */
				if( '\0' == m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][nIdx2] ||
					' '  == m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][nIdx2] ){
				}else{
				}
				break;	/* LBN_SELCHANGE */
			default:
				break;
			}
		}
		else if( hwndCOMBO_FUNCKIND == hwndCtl ){
			switch( wNotifyCode ){
			case CBN_SELCHANGE:
				nIdx3 = ApiWrap::Combo_GetCurSel( hwndCOMBO_FUNCKIND );

				if (nIdx3 == m_specialFuncsNum) {
					// 機能一覧に特殊機能をセット
					ApiWrap::List_ResetContent( hwndLIST_FUNC );
					for (int i = 0; i < nsFuncCode::nFuncList_Special_Num; i++) {
						ApiWrap::List_AddString( hwndLIST_FUNC, LS( nsFuncCode::pnFuncList_Special[i] ) );
					}
				}
				else {
					// Oct. 3, 2001 genta
					// 専用ルーチンに置き換え
					Lookup().SetListItem( hwndLIST_FUNC, nIdx3 );
				}
				return TRUE;
			default:
				break;
			}
		}else{
			EFunctionCode	eFuncCode = F_0;
			switch( wNotifyCode ){
			/* ボタン／チェックボックスがクリックされた */
			case BN_CLICKED:
				switch( wID ){
				case IDC_BUTTON_INSERTSEPARATOR:
					nIdx1 = ApiWrap::Combo_GetCurSel( hwndCOMBO_MENU );
					if( CB_ERR == nIdx1 ){
						break;
					}

					if( MAX_CUSTOM_MENU_ITEMS <= m_Common.m_sCustomMenu.m_nCustMenuItemNumArr[nIdx1] ){
						break;
					}

					nIdx2 = ApiWrap::List_GetCurSel( hwndLIST_RES );
					if( LB_ERR == nIdx2 ){
						nIdx2 = 0;
					}
					nIdx2 = ApiWrap::List_InsertString( hwndLIST_RES, nIdx2, LS(STR_PROPCOMCUSTMENU_SEP) );	//Oct. 18, 2000 JEPRO 「ツールバー」タブで使っているセパレータと同じ線種に統一した
					if( nIdx2 == LB_ERR || nIdx2 == LB_ERRSPACE ){
						break;
					}
					ApiWrap::List_SetCurSel( hwndLIST_RES, nIdx2 );

					for( int i = m_Common.m_sCustomMenu.m_nCustMenuItemNumArr[nIdx1]; i > nIdx2; i--){
						m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][i] = m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][i - 1];
						m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][i] = m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][i - 1];
					}
					m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][nIdx2] = F_0;
					m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][nIdx2] = '\0';
					m_Common.m_sCustomMenu.m_nCustMenuItemNumArr[nIdx1]++;

//					::SetWindowText( hwndEDIT_KEY, L"" );
					break;
				case IDC_BUTTON_DELETE: {
					nIdx1 = ApiWrap::Combo_GetCurSel( hwndCOMBO_MENU );
					if( CB_ERR == nIdx1 ){
						break;
					}

					if( 0 == m_Common.m_sCustomMenu.m_nCustMenuItemNumArr[nIdx1] ){
						break;
					}

					nIdx2 = ApiWrap::List_GetCurSel( hwndLIST_RES );
					if( LB_ERR == nIdx2 ){
						break;
					}
					const int nNum2 = ApiWrap::List_DeleteString( hwndLIST_RES, nIdx2 );
					if( nNum2 == LB_ERR ){
						break;
					}

					for( int i = nIdx2; i + 1 < m_Common.m_sCustomMenu.m_nCustMenuItemNumArr[nIdx1]; ++i ){
						m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][i] = m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][i + 1];
						m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][i] = m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][i + 1];
					}
					m_Common.m_sCustomMenu.m_nCustMenuItemNumArr[nIdx1]--;

					if (nNum2 > 0) {
						ApiWrap::List_SetCurSel(hwndLIST_RES, std::min(nIdx2, nNum2 - 1));
					}
					break;

				}
				case IDC_BUTTON_INSERT:
					nIdx1 = ApiWrap::Combo_GetCurSel( hwndCOMBO_MENU );
					if( CB_ERR == nIdx1 ){
						break;
					}

					if( MAX_CUSTOM_MENU_ITEMS <= m_Common.m_sCustomMenu.m_nCustMenuItemNumArr[nIdx1] ){
						break;
					}

					nIdx2 = ApiWrap::List_GetCurSel( hwndLIST_RES );
					if( LB_ERR == nIdx2 ){
						nIdx2 = 0;
					}
					nIdx3 = ApiWrap::Combo_GetCurSel( hwndCOMBO_FUNCKIND );
					if( CB_ERR == nIdx3 ){
						break;
					}
					nIdx4 = ApiWrap::List_GetCurSel( hwndLIST_FUNC );
					if( LB_ERR == nIdx4 ){
						break;
					}
					ApiWrap::List_GetText( hwndLIST_FUNC, nIdx4, szLabel );

					for( int i = m_Common.m_sCustomMenu.m_nCustMenuItemNumArr[nIdx1]; i > nIdx2; i-- ){
						m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][i] = m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][i - 1];
						m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][i] = m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][i - 1];
					}
					//	Oct. 3, 2001 genta
					if (nIdx3 == m_specialFuncsNum) {
						// 特殊機能
						eFuncCode = nsFuncCode::pnFuncList_Special[nIdx4];
					}else{
						eFuncCode = Lookup().Pos2FuncCode( nIdx3, nIdx4 );
					}
					m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][nIdx2] = eFuncCode;
					m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][nIdx2] = '\0';
					m_Common.m_sCustomMenu.m_nCustMenuItemNumArr[nIdx1]++;

					nIdx2 = ApiWrap::List_InsertString( hwndLIST_RES, nIdx2, szLabel );
					if( LB_ERR == nIdx2 || LB_ERRSPACE == nIdx2 ){
						break;
					}
					ApiWrap::List_SetCurSel( hwndLIST_RES, nIdx2 );

					// 機能リストを1つ進める
					ApiWrap::List_SetCurSel( hwndLIST_FUNC, nIdx4 + 1 );
					break;

				case IDC_BUTTON_ADD: {
					nIdx1 = ApiWrap::Combo_GetCurSel( hwndCOMBO_MENU );
					if( CB_ERR == nIdx1 ){
						break;
					}

					if( MAX_CUSTOM_MENU_ITEMS <= m_Common.m_sCustomMenu.m_nCustMenuItemNumArr[nIdx1] ){
						break;
					}

					nIdx2 = ApiWrap::List_GetCurSel( hwndLIST_RES );
					if( LB_ERR == nIdx2 ){
						nIdx2 = 0;
					}
					int nNum2 = ApiWrap::List_GetCount( hwndLIST_RES );
					if( LB_ERR == nNum2 ){
						nNum2 = 0;
					}
					nIdx3 = ApiWrap::Combo_GetCurSel( hwndCOMBO_FUNCKIND );
					if( CB_ERR == nIdx3 ){
						break;
					}
					nIdx4 = ApiWrap::List_GetCurSel( hwndLIST_FUNC );
					if( LB_ERR == nIdx4 ){
						break;
					}

					ApiWrap::List_GetText( hwndLIST_FUNC, nIdx4, szLabel );
					eFuncCode = F_DISABLE;
					if (nIdx3 == m_specialFuncsNum) {
						// 特殊機能
						if( 0 <= nIdx4 && nIdx4 < nsFuncCode::nFuncList_Special_Num ){
							eFuncCode = nsFuncCode::pnFuncList_Special[nIdx4];
						}
					}else{
						eFuncCode = Lookup().Pos2FuncCode( nIdx3, nIdx4 );
					}
					//	Oct. 3, 2001 genta
					if( eFuncCode == F_DISABLE )
						break;
					m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][nNum2] = eFuncCode;
					m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][nNum2] = '\0';
					m_Common.m_sCustomMenu.m_nCustMenuItemNumArr[nIdx1]++;

					nIdx2 = ApiWrap::List_AddString( hwndLIST_RES, szLabel );
					if( LB_ERR == nIdx2 || LB_ERRSPACE == nIdx2 ){
						break;
					}
					ApiWrap::List_SetCurSel( hwndLIST_RES, nIdx2 );

					// 機能リストを1つ進める
					ApiWrap::List_SetCurSel( hwndLIST_FUNC, nIdx4 + 1 );
					break;

				}
				case IDC_BUTTON_UP:
					nIdx1 = ApiWrap::Combo_GetCurSel( hwndCOMBO_MENU );
					if( CB_ERR == nIdx1 ){
						break;
					}
					nIdx2 = ApiWrap::List_GetCurSel( hwndLIST_RES );
					if( LB_ERR == nIdx2 ){
						break;
					}
					if( 0 == nIdx2 ){
						break;
					}

					{
						EFunctionCode	nFunc = m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][nIdx2 - 1];
						KEYCODE key = m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][nIdx2 - 1];
						m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][nIdx2 - 1] = m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][nIdx2];
						m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][nIdx2 - 1]  = m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][nIdx2];
						m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][nIdx2] =	nFunc;
						m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][nIdx2]  = key;
					}

					ApiWrap::List_GetText( hwndLIST_RES, nIdx2, szLabel );
					ApiWrap::List_DeleteString( hwndLIST_RES, nIdx2 );
					ApiWrap::List_InsertString( hwndLIST_RES, nIdx2 - 1, szLabel );
					ApiWrap::List_SetCurSel( hwndLIST_RES, nIdx2 - 1 );
					break;

				case IDC_BUTTON_DOWN: {
					nIdx1 = ApiWrap::Combo_GetCurSel( hwndCOMBO_MENU );
					if( CB_ERR == nIdx1 ){
						break;
					}
					nIdx2 = ApiWrap::List_GetCurSel( hwndLIST_RES );
					if( LB_ERR == nIdx2 ){
						break;
					}
					const int nNum2 = ApiWrap::List_GetCount( hwndLIST_RES );
					if( LB_ERR == nNum2 ){
						break;
					}
					if( nNum2 - 1 <= nIdx2 ){
						break;
					}

					{
						EFunctionCode	nFunc = m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][nIdx2 + 1];
						KEYCODE key = m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][nIdx2 + 1];
						m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][nIdx2 + 1] = m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][nIdx2];
						m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][nIdx2 + 1]  = m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][nIdx2];
						m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx1][nIdx2] =	nFunc;
						m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx1][nIdx2]  = key;
					}
					ApiWrap::List_GetText( hwndLIST_RES, nIdx2, szLabel );
					ApiWrap::List_DeleteString( hwndLIST_RES, nIdx2 );
					ApiWrap::List_InsertString( hwndLIST_RES, nIdx2 + 1, szLabel );
					ApiWrap::List_SetCurSel( hwndLIST_RES, nIdx2 + 1 );
					break;
				}
				case IDC_CHECK_SUBMENU:
					nIdx1 = ApiWrap::Combo_GetCurSel( hwndCOMBO_MENU );
					if( CB_ERR == nIdx1 ){
						break;
					}
					m_Common.m_sCustomMenu.m_bCustMenuPopupArr[nIdx1] = IsDlgButtonCheckedBool( hwndDlg, IDC_CHECK_SUBMENU );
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

	}
	case WM_TIMER:
		SetDlgItemsEnableState( hwndDlg, hwndCOMBO_MENU, hwndLIST_RES, hwndCOMBO_FUNCKIND, hwndLIST_FUNC, Lookup(), m_Common, m_specialFuncsNum );
		break;
	case WM_DESTROY:
		m_customMenuRefresh.Stop();
		break;

//@@@ 2001.02.04 Start by MIK: Popup Help
	case WM_HELP:
	case WM_CONTEXTMENU:
		return event.ShowHelp(p_helpids);
//@@@ 2001.12.22 End
	default:
		break;
	}
	return FALSE;
}

/* ダイアログデータの設定 Custom menu */
void CPropCustmenu::SetData( cxx::WindowMessage::Handle hwndDlg )
{
	cxx::WindowMessage::Handle		hwndCOMBO_MENU;
	cxx::WindowMessage::Handle		hwndCombo;
	int			i;
	WCHAR		buf[ MAX_CUSTOM_MENU_NAME_LEN + 1 ];

	/* 機能種別一覧に文字列をセット（コンボボックス） */
	hwndCombo = ::GetDlgItem( hwndDlg, IDC_COMBO_FUNCKIND );
	Lookup().SetCategory2Combo( hwndCombo );	//	Oct. 3, 2001 genta
	// 特別機能追加
	m_specialFuncsNum = ApiWrap::Combo_AddString( hwndCombo, LS( STR_SPECIAL_FUNC ) );

	/* 種別の先頭の項目を選択（コンボボックス）*/
	ApiWrap::Combo_SetCurSel( hwndCombo, 0 );	//Oct. 14, 2000 JEPRO 「--未定義--」を表示させないように大元 Funcode.cpp で変更してある

	/* メニュー一覧に文字列をセット（コンボボックス）*/
	hwndCOMBO_MENU = ::GetDlgItem( hwndDlg, IDC_COMBO_MENU );
	for( i = 0; i < MAX_CUSTOM_MENU; ++i ){
		ApiWrap::Combo_AddString( hwndCOMBO_MENU, Lookup().Custmenu2Name( i, buf, int(std::size(buf)) ) );
	}
	/* メニュー一覧の先頭の項目を選択（コンボボックス）*/
	ApiWrap::Combo_SetCurSel( hwndCOMBO_MENU, 0 );
	SetDataMenuList( hwndDlg, 0 );

//	/* カスタムメニューの先頭の項目を選択（リストボックス）*/	//Oct. 8, 2000 JEPRO ここをコメントアウトすると先頭項目が選択されなくなる
	auto hwndLIST_RES = ::GetDlgItem( hwndDlg, IDC_LIST_RES );
	ApiWrap::List_SetCurSel( hwndLIST_RES, 0 );
}

void CPropCustmenu::SetDataMenuList(cxx::WindowMessage::Handle hwndDlg, int nIdx)
{
	int			i;
	WCHAR		szLabel[300];
	WCHAR		szLabel2[300+4];

	::SendMessage( hwndDlg, WM_SETREDRAW, FALSE, 0 );
	/* メニュー項目一覧に文字列をセット（リストボックス）*/
	auto hwndLIST_RES = ::GetDlgItem( hwndDlg, IDC_LIST_RES );
//	hwndEDIT_KEY = ::GetDlgItem( hwndDlg, IDC_EDIT_KEY );
	ApiWrap::List_ResetContent( hwndLIST_RES );
	for( i = 0; i < m_Common.m_sCustomMenu.m_nCustMenuItemNumArr[nIdx]; ++i ){
		if( 0 == m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx][i] ){
			auto_strcpy_s(szLabel, LS(STR_PROPCOMCUSTMENU_SEP));	//Oct. 18, 2000 JEPRO 「ツールバー」タブで使っているセパレータと同じ線種に統一した
			szLabel[std::size(szLabel) - 1] = L'\0';
		}else{
			EFunctionCode code = m_Common.m_sCustomMenu.m_nCustMenuItemFuncArr[nIdx][i];
			//	Oct. 3, 2001 genta
			Lookup().Funccode2Name( code, szLabel, 256 );
		}
		/* キー */
		if( '\0' == m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx][i] ){
			wcscpy( szLabel2, szLabel );
		}else{
			auto_sprintf( szLabel2, L"%ls(%hc)",
				szLabel,
				m_Common.m_sCustomMenu.m_nCustMenuItemKeyArr[nIdx][i]
			);
		}
		ApiWrap::List_AddString( hwndLIST_RES, szLabel2 );
	}
	
	//	Oct. 15, 2001 genta メニュー名を設定
	ApiWrap::DlgItem_SetText( hwndDlg, IDC_EDIT_MENUNAME, m_Common.m_sCustomMenu.m_szCustMenuNameArr[nIdx] );

	CheckDlgButtonBool( hwndDlg, IDC_CHECK_SUBMENU, m_Common.m_sCustomMenu.m_bCustMenuPopupArr[nIdx] );
	::SendMessage( hwndDlg, WM_SETREDRAW, TRUE, 0 );
	::InvalidateRect( hwndDlg, nullptr, FALSE );
	return;
}


/* カスタムメニュー設定をインポートする */
void CPropCustmenu::Import( cxx::WindowMessage::Handle hwndDlg )
{
	CImpExpCustMenu	cImpExpCustMenu( m_Common );

	// インポート
	if (!cImpExpCustMenu.ImportUI( G_AppInstance(), hwndDlg )) {
		// インポートをしていない
		return;
	}
	
	// 画面更新
	auto hwndCtrl = ::GetDlgItem( hwndDlg, IDC_COMBO_MENU );
	::SendMessageCmd( hwndDlg, WM_COMMAND, MAKELONG( IDC_COMBO_MENU, CBN_SELCHANGE ), cxx::WindowMessage::ToLong(hwndCtrl) );
}

/* カスタムメニュー設定をエクスポートする */
void CPropCustmenu::Export( cxx::WindowMessage::Handle hwndDlg )
{
	CImpExpCustMenu	cImpExpCustMenu( m_Common );

	// エクスポート
	if (!cImpExpCustMenu.ExportUI( G_AppInstance(), hwndDlg )) {
		// エクスポートをしていない
		return;
	}
}
