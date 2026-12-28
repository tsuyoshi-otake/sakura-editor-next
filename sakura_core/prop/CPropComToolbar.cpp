/*!	@file
	@brief 共通設定ダイアログボックス、「ツールバー」ページ

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000-2001, genta, jepro, MIK
	Copyright (C) 2002, genta, MIK, YAZAKI, aroka
	Copyright (C) 2003, Moca, KEITA
	Copyright (C) 2005, aroka
	Copyright (C) 2006, ryoji
	Copyright (C) 2007, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holders to use this code for other purpose.
*/

#include "StdAfx.h"
#include "prop/CPropCommon.h"
#include "uiparts/CGraphics.h"
#include "uiparts/CImageListMgr.h" // 2005/8/9 aroka
#include "uiparts/CMenuDrawer.h" // 2002/2/10 aroka
#include "util/shell.h"
#include "util/window.h"
#include "apiwrap/StdApi.h"
#include "apiwrap/StdControl.h"
#include "CSelectLang.h"
#include "sakura_rc.h"
#include "sakura.hh"
#include "apiwrap/DarkMode.h"

//@@@ 2001.02.04 Start by MIK: Popup Help
static const DWORD p_helpids[] = {	//11000
	IDC_BUTTON_DELETE,				HIDC_BUTTON_DELETE_TOOLBAR,				//ツールバーから機能削除
	IDC_BUTTON_INSERTSEPARATOR,		HIDC_BUTTON_INSERTSEPARATOR_TOOLBAR,	//セパレータ挿入
	IDC_BUTTON_INSERT,				HIDC_BUTTON_INSERT_TOOLBAR,				//ツールバーへ機能挿入
	IDC_BUTTON_ADD,					HIDC_BUTTON_ADD_TOOLBAR,				//ツールバーへ機能追加
	IDC_BUTTON_UP,					HIDC_BUTTON_UP_TOOLBAR,					//ツールバーの機能を上へ移動
	IDC_BUTTON_DOWN,				HIDC_BUTTON_DOWN_TOOLBAR,				//ツールバーの機能を下へ移動
	IDC_CHECK_TOOLBARISFLAT,		HIDC_CHECK_TOOLBARISFLAT,				//フラットなボタン
	IDC_COMBO_FUNCKIND,				HIDC_COMBO_FUNCKIND_TOOLBAR,			//機能の種別
	IDC_LIST_FUNC,					HIDC_LIST_FUNC_TOOLBAR,					//機能一覧
	IDC_LIST_RES,					HIDC_LIST_RES_TOOLBAR,					//ツールバー一覧
	IDC_BUTTON_INSERTWRAP,			HIDC_BUTTON_INSERTWRAP,					//ツールバー折返	// 2006.08.06 ryoji
	IDC_LABEL_MENUFUNCKIND,			(DWORD)-1,
	IDC_LABEL_MENUFUNC,				(DWORD)-1,
	IDC_LABEL_TOOLBAR,				(DWORD)-1,
//	IDC_STATIC,						-1,
	0, 0
};
//@@@ 2001.02.04 End


//	From Here Apr. 13, 2002 genta
/*!
	Owner Draw List Boxに指定の値を挿入する (Windows XPの問題回避用)
	
	Windows XP + manifestの時にLB_INSERTSTRINGが値0を受け付けないので
	とりあえず0以外の値を入れてから0に設定し直して回避する。
	1回目の挿入は0でなければ何でもいいはず。
	
	@param hWnd [in] リストボックスのウィンドウハンドル
	@param index [in] 挿入位置
	@param value [in] 挿入する値
	@return 挿入位置。エラーの時はLB_ERRまたはLB_ERRSPACE
	
	@date 2002.04.13 genta 
*/
int Listbox_INSERTDATA(
	cxx::WindowMessage::Handle hWnd,              //!< handle to destination window
	int index,          //!< item index
	int value
)
{
	int nIndex1 = ApiWrap::List_InsertItemData( hWnd, index, 1 );
	if( nIndex1 == LB_ERR || nIndex1 == LB_ERRSPACE ){
		TopErrorMessage( nullptr, LS(STR_PROPCOMTOOL_ERR01), index, nIndex1 );
		return nIndex1;
	}
	else if( ApiWrap::List_SetItemData( hWnd, nIndex1, value ) == LB_ERR ){
		TopErrorMessage( nullptr, LS(STR_PROPCOMTOOL_ERR02), nIndex1 );
		return LB_ERR;
	}
	return nIndex1;
}

//	From Here Apr. 13, 2002 genta
/*!
	Owner Draw List Boxに指定の値を追加する (Windows XPの問題回避用)
	
	Windows XP + manifestの時にLB_ADDSTRINGが値0を受け付けないので
	とりあえず0以外の値を入れてから0に設定し直して回避する。
	1回目の挿入は0でなければ何でもいいはず。
	
	@param hWnd [in] リストボックスのウィンドウハンドル
	@param index [in] 挿入位置
	@param value [in] 挿入する値
	@return 挿入位置。エラーの時はLB_ERRまたはLB_ERRSPACE
	
	@date 2002.04.13 genta 
*/
int Listbox_ADDDATA(
	cxx::WindowMessage::Handle hWnd,              //!< handle to destination window
	cxx::WindowMessage::Long lParam
)
{
	auto value = int(lParam);

	int nIndex1 = ApiWrap::List_AddItemData( hWnd, 1 );
	if( nIndex1 == LB_ERR || nIndex1 == LB_ERRSPACE ){
		TopErrorMessage( nullptr, LS(STR_PROPCOMTOOL_ERR03), nIndex1 );
		return nIndex1;
	}
	else if( ApiWrap::List_SetItemData( hWnd, nIndex1, value ) == LB_ERR ){
		TopErrorMessage( nullptr, LS(STR_PROPCOMTOOL_ERR04), nIndex1 );
		return LB_ERR;
	}
	return nIndex1;
}


static void SetDlgItemsEnableState(
	cxx::WindowMessage::Handle	hwndDlg,
	cxx::WindowMessage::Handle	hwndResList,
	cxx::WindowMessage::Handle	hwndFuncList
)
{
	int nIndex1 = ApiWrap::List_GetCurSel( hwndResList );
	int nIndex2 = ApiWrap::List_GetCurSel( hwndFuncList );
	int i = ApiWrap::List_GetCount( hwndResList );
	if( LB_ERR == nIndex1 ){
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_DELETE ), FALSE );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_UP ), FALSE );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_DOWN ), FALSE );
	}else{
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_DELETE ), TRUE );
		if( nIndex1 <= 0 ){
			::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_UP ), FALSE );
		}else{
			::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_UP ), TRUE );
		}
		if( nIndex1 + 1 >= i ){
			::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_DOWN ), FALSE );
		}else{
			::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_DOWN ), TRUE );
		}
	}
	if( LB_ERR == nIndex1 || LB_ERR == nIndex2 ){
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_INSERT ), FALSE );
	}else{
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_INSERT ), TRUE );
	}
	if( LB_ERR == nIndex2 ){
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_ADD ), FALSE );
	}else{
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_ADD ), TRUE );
	}
}

/* Toolbar メッセージ処理 */
INT_PTR CPropToolbar::DispatchEvent(const Event& event)
{
	const auto& [hwndDlg, uMsg, wParam, lParam] = event;
	WORD				wNotifyCode;
	WORD				wID;
	cxx::WindowMessage::Handle				hwndCtl;
	const auto* pNMHDR = event.Notification();
	int					idCtrl;
	const auto hwndCombo = ::GetDlgItem(hwndDlg, IDC_COMBO_FUNCKIND);
	const auto hwndFuncList = ::GetDlgItem(hwndDlg, IDC_LIST_FUNC);
	const auto hwndResList = ::GetDlgItem(hwndDlg, IDC_LIST_RES);
	LPDRAWITEMSTRUCT	pDis;

	switch( uMsg ){
	case WM_INITDIALOG:
		{
			// pixel数をベタ書きするとHighDPI環境でずれるのでシステム値を取得して使う
			const int cyEdge = ::GetSystemMetrics(SM_CYEDGE);

			// 2014.11.25 フォントの高さが正しくなかったバグを修正
			CTextWidthCalc calc(hwndResList);
			int nFontHeight = calc.GetTextHeight();
			m_listItemHeight = std::max(nFontHeight, GetSystemMetrics(SM_CYSMICON)) + cyEdge;
		}
		/* ダイアログデータの設定 Toolbar */
		SetData( hwndDlg );

//	From Here Oct.14, 2000 JEPRO added	(Ref. CPropComCustmenu.cpp 内のWM_INITDIALOGを参考にした)
		/* キー選択時の処理 */
		::SendMessageCmd( hwndDlg, WM_COMMAND, MAKELONG( IDC_COMBO_FUNCKIND, CBN_SELCHANGE ), cxx::WindowMessage::ToLong(hwndCombo) );
//	To Here Oct. 14, 2000

		StartPageRefresh(hwndDlg, m_toolbarRefresh);
		SetDlgItemsEnableState( hwndDlg, hwndResList, hwndFuncList );

		return TRUE;

	case WM_DRAWITEM:
		idCtrl = (UINT) wParam;	/* コントロールのID */
		pDis = (LPDRAWITEMSTRUCT) lParam;	/* 項目描画情報 */
		switch( idCtrl ){
		case IDC_LIST_RES:	/* ツールバーボタン結果リスト */
		case IDC_LIST_FUNC:	/* ボタン一覧リスト */
			DrawToolBarItemList( pDis );	/* ツールバーボタンリストのアイテム描画 */
			return TRUE;
		default:
			break;
		}
		return TRUE;

	case WM_NOTIFY:
		idCtrl = (int)wParam;
		switch( pNMHDR->code ){
		case PSN_HELP:
			OnHelp( hwndDlg, IDD_PROP_TOOLBAR );
			return TRUE;
		case PSN_KILLACTIVE:
//			MYTRACE( L"PROP_TOOLBAR PSN_KILLACTIVE\n" );
			/* ダイアログデータの取得 Toolbar */
			GetData( hwndDlg );
			return TRUE;
//@@@ 2002.01.03 YAZAKI 最後に表示していたシートを正しく覚えていないバグ修正
		case PSN_SETACTIVE:
			ActivatePage(ID_PROPCOM_PAGENUM_TOOLBAR);
			return TRUE;
		default:
			break;
		}
		break;

	case WM_COMMAND:
		wNotifyCode = HIWORD( wParam );	/* 通知コード */
		wID = LOWORD( wParam );			/* 項目ID､ コントロールID､ またはアクセラレータID */
		hwndCtl = cxx::WindowMessage::Sender(lParam);		/* コントロールのハンドル */

		if( hwndResList == hwndCtl ){
			switch( wNotifyCode ){
			case LBN_SELCHANGE:
				return TRUE;
			default:
				break;
			}
		}else
		if( hwndCombo == hwndCtl ){
			switch( wNotifyCode ){
			case CBN_SELCHANGE: {
				const int category = ApiWrap::Combo_GetCurSel(hwndCombo);

				::SendMessage( hwndFuncList, WM_SETREDRAW, FALSE, 0 );
				ApiWrap::List_ResetContent( hwndFuncList );

				/* 機能一覧に文字列をセット (リストボックス) */
				//	From Here Oct. 15, 2001 genta Lookupを使うように変更
				const int count = Lookup().GetItemCount(category);
				for (int i = 0; i < count; ++i) {
					const int command = Lookup().Pos2FuncCode(category, i);
					const int nbarNo = m_sheet.m_pcMenuDrawer->FindToolbarNoFromCommandId(command);

					if( nbarNo >= 0 ){
						/* ツールバーボタンの情報をセット (リストボックス) */
						const int lResult = ::Listbox_ADDDATA( hwndFuncList, cxx::WindowMessage::ToLong(nbarNo) );
						if( lResult == LB_ERR || lResult == LB_ERRSPACE ){
							break;
						}
						ApiWrap::List_SetItemHeight( hwndFuncList, lResult, m_listItemHeight );
					}
				}
				::SendMessage( hwndFuncList, WM_SETREDRAW, TRUE, 0 );
				return TRUE;
			}
			default:
				break;
			}
		}else{
			switch( wNotifyCode ){
			/* ボタン／チェックボックスがクリックされた */
			case BN_CLICKED:
				switch( wID ){
				case IDC_BUTTON_INSERTSEPARATOR:
				case IDC_BUTTON_INSERTWRAP: {
					// 2005/8/9 aroka 折返ボタンが押されたら、右のリストに「ツールバー折返」を追加する。
					// 2010.06.25 Moca 折り返しは末尾の位置に依存しない固定の番号を使う。
					const int selection = ApiWrap::List_GetCurSel(hwndResList);
					const int value = wID == IDC_BUTTON_INSERTWRAP ? CMenuDrawer::TOOLBAR_BUTTON_F_TOOLBARWRAP : 0;
					const int inserted = ::Listbox_INSERTDATA(hwndResList, selection == LB_ERR ? 0 : selection, value);
					if (inserted >= 0) ApiWrap::List_SetCurSel(hwndResList, inserted);
					break;
				}
				case IDC_BUTTON_DELETE: {
					const int selection = ApiWrap::List_GetCurSel(hwndResList);
					if (selection == LB_ERR) break;
					const int remaining = ApiWrap::List_DeleteString(hwndResList, selection);
					if (remaining == LB_ERR) break;
					ApiWrap::List_SetCurSel(hwndResList, remaining == 0 ? 0 : std::min(selection, remaining - 1));
					break;
				}
				case IDC_BUTTON_INSERT:
				case IDC_BUTTON_ADD: {
					const bool append = wID == IDC_BUTTON_ADD;
					const int selection = append ? ApiWrap::List_GetCount(hwndResList) : ApiWrap::List_GetCurSel(hwndResList);
					const int from = ApiWrap::List_GetCurSel(hwndFuncList);
					if (from == LB_ERR) break;
					const int button = static_cast<int>(ApiWrap::List_GetItemData(hwndFuncList, from));
					// Apr. 13, 2002 genta 値が 0 でも登録できるリスト操作を使う。
					const int where = !append && selection == LB_ERR ? 0 : selection;
					const int inserted = ::Listbox_INSERTDATA(hwndResList, where, button);
					if (inserted < 0) {
						if (append) TopErrorMessage(nullptr, LS(STR_PROPCOMTOOL_ERR05), inserted);
						break;
					}
					// 末尾への追加は追加行、挿入はその次の行を選択し、機能リストも一つ進める。
					ApiWrap::List_SetCurSel(hwndResList, append ? inserted : inserted + 1);
					ApiWrap::List_SetCurSel(hwndFuncList, from + 1);
					break;
				}
				case IDC_BUTTON_UP:
				case IDC_BUTTON_DOWN: {
					const int selection = ApiWrap::List_GetCurSel(hwndResList);
					if (selection == LB_ERR) break;
					const int target = selection + (wID == IDC_BUTTON_UP ? -1 : 1);
					if (target < 0 || target >= ApiWrap::List_GetCount(hwndResList)) break;
					const int button = static_cast<int>(ApiWrap::List_GetItemData(hwndResList, selection));
					if (ApiWrap::List_DeleteString(hwndResList, selection) == LB_ERR) break;
					const int inserted = ::Listbox_INSERTDATA(hwndResList, target, button);
					if (inserted < 0) {
						TopErrorMessage(nullptr, LS(STR_PROPCOMTOOL_ERR05), inserted);
						break;
					}
					ApiWrap::List_SetCurSel(hwndResList, inserted);
					break;
				}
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
		SetDlgItemsEnableState( hwndDlg, hwndResList, hwndFuncList );
		break;

	case WM_DESTROY:
		m_toolbarRefresh.Stop();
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

/* ダイアログデータの設定 Toolbar */
void CPropToolbar::SetData( cxx::WindowMessage::Handle hwndDlg )
{
	// pixel数をベタ書きするとHighDPI環境でずれるのでシステム値を取得して使う
	const int cyEdge = ::GetSystemMetrics(SM_CYEDGE);

	cxx::WindowMessage::Handle		hwndCombo;
	cxx::WindowMessage::Handle		hwndResList;
	int			i;
	int			nListItemHeight;

	/* 機能種別一覧に文字列をセット(コンボボックス) */
	hwndCombo = ::GetDlgItem( hwndDlg, IDC_COMBO_FUNCKIND );
	Lookup().SetCategory2Combo( hwndCombo );	//	Oct. 15, 2001 genta
	
	/* 種別の先頭の項目を選択(コンボボックス) */
	ApiWrap::Combo_SetCurSel( hwndCombo, 0 );	//Oct. 14, 2000 JEPRO JEPRO 「--未定義--」を表示させないように大元 Funcode.cpp で変更してある
	::PostMessageCmd( hwndCombo, WM_COMMAND, MAKELONG( IDC_COMBO_FUNCKIND, CBN_SELCHANGE ), cxx::WindowMessage::ToLong(hwndCombo) );

	/* コントロールのハンドルを取得 */
	hwndResList = ::GetDlgItem( hwndDlg, IDC_LIST_RES );

	// 2014.11.25 フォントの高さが正しくなかったバグを修正
	int nFontHeight = CTextWidthCalc(hwndResList).GetTextHeight();

	nListItemHeight = std::max(nFontHeight, GetSystemMetrics(SM_CYSMICON)) + cyEdge;

	/* ツールバーボタンの情報をセット(リストボックス)*/
	for( i = 0; i < m_Common.m_sToolBar.m_nToolBarButtonNum; ++i ){
		//	From Here Apr. 13, 2002 genta
		const int lResult = ::Listbox_ADDDATA( hwndResList, cxx::WindowMessage::ToLong(m_Common.m_sToolBar.m_nToolBarButtonIdxArr[i]) );
		if( lResult == LB_ERR || lResult == LB_ERRSPACE ){
			break;
		}
		//	To Here Apr. 13, 2002 genta
		ApiWrap::List_SetItemHeight( hwndResList, lResult, nListItemHeight );
	}
	/* ツールバーの先頭の項目を選択(リストボックス)*/
	ApiWrap::List_SetCurSel( hwndResList, 0 );	//Oct. 14, 2000 JEPRO ここをコメントアウトすると先頭項目が選択されなくなる

	/* フラットツールバーにする／しない  */
	::CheckDlgButton( hwndDlg, IDC_CHECK_TOOLBARISFLAT, m_Common.m_sToolBar.m_bToolBarIsFlat );
	return;
}

/* ダイアログデータの取得 Toolbar */
void CPropToolbar::GetData( cxx::WindowMessage::Handle hwndDlg )
{
	cxx::WindowMessage::Handle	hwndResList;
	int		i;
	int		k;

	hwndResList = ::GetDlgItem( hwndDlg, IDC_LIST_RES );

	/* ツールバーボタンの数 */
	m_Common.m_sToolBar.m_nToolBarButtonNum = ApiWrap::List_GetCount( hwndResList );

	/* ツールバーボタンの情報を取得 */
	k = 0;
	for( i = 0; i < m_Common.m_sToolBar.m_nToolBarButtonNum; ++i ){
		const int j = static_cast<int>(ApiWrap::List_GetItemData(hwndResList, i));
		if( LB_ERR != j ){
			m_Common.m_sToolBar.m_nToolBarButtonIdxArr[k] = j;
			k++;
		}
	}
	m_Common.m_sToolBar.m_nToolBarButtonNum = k;

	/* フラットツールバーにする／しない  */
	m_Common.m_sToolBar.m_bToolBarIsFlat = ::IsDlgButtonChecked( hwndDlg, IDC_CHECK_TOOLBARISFLAT );
}

/* ツールバーボタンリストのアイテム描画
	@date 2003.08.27 Moca システムカラーのブラシはCreateSolidBrushをやめGetSysColorBrushに
	@date 2005.08.09 aroka CPropCommon.cpp から移動
	@date 2007.11.02 ryoji ボタンとセパレータとで処理を分ける
*/
void CPropToolbar::DrawToolBarItemList( DRAWITEMSTRUCT* pDis )
{
	// pixel数をベタ書きするとHighDPI環境でずれるのでシステム値を取得して使う
	const int cxBorder = ::GetSystemMetrics(SM_CXBORDER);
	const int cyBorder = ::GetSystemMetrics(SM_CYBORDER);
	const int cxEdge = ::GetSystemMetrics(SM_CXEDGE);
	const int cyEdge = ::GetSystemMetrics(SM_CYEDGE);
	const int cxFrame = ::GetSystemMetrics(SM_CXFRAME);
	const int cxSmIcon = ::GetSystemMetrics(SM_CXSMICON);
	const int cySmIcon = ::GetSystemMetrics(SM_CYSMICON);

	RECT rcItem = pDis->rcItem;
	RECT rcText = rcItem;
	rcText.left += GetSystemMetrics( SM_CXSMICON ) + DpiScaleX( 2 );
	RECT rcFrame = rcText;

	// アイテム背景をウインドウ背景色で塗りつぶす
	::MyFillRect( pDis->hDC, rcItem, DarkMode::getCtrlBackgroundColor() );

	// 背景色と前景色
	COLORREF bkColor;
	COLORREF textColor;

	/* アイテムが選択されている */
	if( pDis->itemState & ODS_SELECTED ){
		bkColor = DarkMode::getHotBackgroundColor();
		textColor = DarkMode::getTextColor();
	}else{
		bkColor = DarkMode::getCtrlBackgroundColor();
		textColor = DarkMode::getTextColor();
	}

	// デバイスコンテキストのオプションを設定する
	int bkModeOld = ::SetBkMode( pDis->hDC, TRANSPARENT );
	COLORREF bkColorOld = ::SetBkColor( pDis->hDC, bkColor );
	COLORREF textColorOld = ::SetTextColor( pDis->hDC, textColor );

	// itemDataに紐づくボタン情報を取得する
	TBBUTTON tbb = m_sheet.m_pcMenuDrawer->getButton((int)pDis->itemData);

	// ボタンとセパレータとで処理を分ける	2007.11.02 ryoji
	WCHAR	szLabel[256];
	if( tbb.fsStyle & TBSTYLE_SEP ){
		// テキストだけ表示する
		if( tbb.idCommand == F_SEPARATOR ){
			wcsncpy_s(szLabel, LS(STR_PROPCOMTOOL_ITEM1), _TRUNCATE); // nLength 未使用 2003/01/09 Moca
		}else if( tbb.idCommand == F_MENU_NOT_USED_FIRST ){
			// ツールバー折返
			wcsncpy_s(szLabel, LS(STR_PROPCOMTOOL_ITEM2), _TRUNCATE);
		}else{
			wcsncpy_s(szLabel, LS(STR_PROPCOMTOOL_ITEM3), _TRUNCATE);
		}
	}else{
		// アイコンとテキストを表示する
		m_sheet.m_pcIcons->DrawToolIcon(
			pDis->hDC,
			rcItem.left + cxEdge,
			rcItem.top + cyEdge + (rcItem.bottom - rcItem.top - cySmIcon) / 2,
			tbb.iBitmap,
			true,
			cxSmIcon,
			cySmIcon
		);
		Lookup().Funccode2Name( tbb.idCommand, szLabel, int(std::size(szLabel)) );
	}

	// 微調整 フォーカス枠の分へこませる
	::InflateRect( &rcText, -cxBorder, -cyBorder );

	// 選択アイテムの背景を描画
	::ExtTextOut( pDis->hDC, 0, 0, ETO_OPAQUE, &rcText, (LPCWSTR) nullptr, 0, nullptr );

	// 微調整 インデントと上余白
	rcText.left += cxFrame;
	rcText.top += cyBorder;

	// 指定された矩形に左寄せ上下中央揃えで出力する
	::DrawText(
		pDis->hDC,
		szLabel,
		-1,
		&rcText,
		DT_LEFT | DT_VCENTER | DT_SINGLELINE
	);

	// デバイスコンテキストのオプションを元に戻す
	::SetTextColor( pDis->hDC, textColorOld );
	::SetBkColor( pDis->hDC, bkColorOld );
	::SetBkMode( pDis->hDC, bkModeOld );

	/* アイテムにフォーカスがある */
	if( pDis->itemState & ODS_FOCUS ){
		::DrawFocusRect( pDis->hDC, &rcFrame );
	}

	return;
}
