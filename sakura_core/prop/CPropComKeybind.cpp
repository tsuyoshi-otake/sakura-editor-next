/*!	@file
	@brief 共通設定ダイアログボックス、「キーバインド」ページ

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000-2001, genta, MIK, jepro
	Copyright (C) 2002, MIK, YAZAKI, aroka
	Copyright (C) 2003, KEITA
	Copyright (C) 2006, ryoji
	Copyright (C) 2007, ryoji
	Copyright (C) 2009, nasukoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holders to use this code for other purpose.
*/

#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include <iterator>
#include <numeric>
#include <string_view>
#include "prop/CPropCommon.h"
#include "env/CShareData.h"
#include "typeprop/CImpExpManager.h"	// 20210/4/23 Uchi
#include "util/shell.h"
#include "apiwrap/StdApi.h"
#include "apiwrap/StdControl.h"
#include "sakura_rc.h"
#include "sakura.hh"
#include "config/system_constants.h"

namespace {
// 2001.11.08 MIK 割り当て済みキーの表示順とチェックボックスの対応。
struct Modifier {
	const int control{};
	const int flag{};
	const std::wstring_view label{};
};
constexpr Modifier modifiers[] = {
	{ IDC_CHECK_SHIFT, _SHIFT, L"Shift+" },
	{ IDC_CHECK_CTRL,  _CTRL,  L"Ctrl+" },
	{ IDC_CHECK_ALT,   _ALT,   L"Alt+" },
};

int CheckedModifiers(cxx::WindowMessage::Handle dialog)
{
	return std::accumulate(std::begin(modifiers), std::end(modifiers), 0,
		[dialog](int state, const Modifier& modifier) {
			return ::IsDlgButtonChecked(dialog, modifier.control) ? state | modifier.flag : state;
		});
}
} // namespace

//@@@ 2001.02.04 Start by MIK: Popup Help
static const DWORD p_helpids[] = {	//10700
	IDC_BUTTON_IMPORT,				HIDC_BUTTON_IMPORT_KEYBIND,		//インポート
	IDC_BUTTON_EXPORT,				HIDC_BUTTON_EXPORT_KEYBIND,		//エクスポート
	IDC_BUTTON_ASSIGN,				HIDC_BUTTON_ASSIGN,				//キー割り当て
	IDC_BUTTON_RELEASE,				HIDC_BUTTON_RELEASE,			//キー解除
	IDC_CHECK_SHIFT,				HIDC_CHECK_SHIFT,				//Shiftキー
	IDC_CHECK_CTRL,					HIDC_CHECK_CTRL,				//Ctrlキー
	IDC_CHECK_ALT,					HIDC_CHECK_ALT,					//Altキー
	IDC_COMBO_FUNCKIND,				HIDC_COMBO_FUNCKIND_KEYBIND,	//機能の種別
	IDC_EDIT_KEYSFUNC,				HIDC_EDIT_KEYSFUNC,				//キーに割り当てられている機能
	IDC_LIST_FUNC,					HIDC_LIST_FUNC_KEYBIND,			//機能一覧
	IDC_LIST_KEY,					HIDC_LIST_KEY,					//キー一覧
	IDC_LIST_ASSIGNEDKEYS,			HIDC_LIST_ASSIGNEDKEYS,			//機能に割り当てられているキー
	IDC_LABEL_MENUFUNCKIND,			(DWORD)-1,
	IDC_LABEL_MENUFUNC,				(DWORD)-1,
	IDC_LABEL_KEYKIND,				(DWORD)-1,
	IDC_LABEL_FUNCtoKEY,			(DWORD)-1,
	IDC_LABEL_KEYtoFUNC,			(DWORD)-1,
//	IDC_STATIC,						-1,
	0, 0
};
//@@@ 2001.02.04 End


// 2000.10.13 Studio C の WM_CTLCOLORSTATIC 試作は未登録。
// キー割り当ての通知はプロパティページのディスパッチャで処理する。
/* Keybind メッセージ処理 */
INT_PTR CPropKeybind::DispatchEvent(const Event& event)
{
	const auto& [hwndDlg, uMsg, wParam, lParam] = event;
	WORD		wNotifyCode;
	WORD		wID;
	cxx::WindowMessage::Handle		hwndCtl;
	const auto* pNMHDR = event.Notification();
	const auto hwndCombo = ::GetDlgItem(hwndDlg, IDC_COMBO_FUNCKIND);
	const auto hwndFuncList = ::GetDlgItem(hwndDlg, IDC_LIST_FUNC);
	const auto hwndKeyList = ::GetDlgItem(hwndDlg, IDC_LIST_KEY);
	const auto hwndCheckShift = ::GetDlgItem(hwndDlg, IDC_CHECK_SHIFT);
	const auto hwndCheckCtrl = ::GetDlgItem(hwndDlg, IDC_CHECK_CTRL);
	const auto hwndCheckAlt = ::GetDlgItem(hwndDlg, IDC_CHECK_ALT);
	const auto hwndAssignedkeyList = ::GetDlgItem(hwndDlg, IDC_LIST_ASSIGNEDKEYS);
//	static HWND hwndLIST_KEYSFUNC;
	const auto hwndEDIT_KEYSFUNC = ::GetDlgItem(hwndDlg, IDC_EDIT_KEYSFUNC);
//	int			nLength;

	int			nIndex;
	int			nIndex2;
	int			nIndex3;
	EFunctionCode	nFuncCode;

	switch( uMsg ){
	case WM_INITDIALOG:
		/* ダイアログデータの設定 Keybind */
		SetData( hwndDlg );

		/* コントロールのハンドルを取得 */
//		hwndLIST_KEYSFUNC = ::GetDlgItem( hwndDlg, IDC_LIST_KEYSFUNC );

		/* キー選択時の処理 */
//	From Here Oct. 14, 2000 JEPRO わかりにくいので選択しないように変更	//Oct. 17, 2000 JEPRO 復活！
//	/* キーリストの先頭の項目を選択（リストボックス）*/
		ApiWrap::List_SetCurSel( hwndKeyList, 0 );	//Oct. 14, 2000 JEPRO ここをコメントアウトすると先頭項目が選択されなくなる
		::SendMessageCmd( hwndDlg, WM_COMMAND, MAKELONG( IDC_LIST_KEY, LBN_SELCHANGE ), cxx::WindowMessage::ToLong(hwndKeyList) );	//Oct. 14, 2000 JEPRO ここはどっちでもいい？(わからん)
//	To Here Oct. 14, 2000
		::SendMessageCmd( hwndDlg, WM_COMMAND, MAKELONG( IDC_COMBO_FUNCKIND, CBN_SELCHANGE ), cxx::WindowMessage::ToLong(hwndCombo) );

		StartPageRefresh(hwndDlg, m_keybindRefresh);	// 2007.11.02 ryoji

		return TRUE;

	case WM_NOTIFY:
		switch( pNMHDR->code ){
		case PSN_HELP:
//			OnHelp( hwndDlg, IDD_PROP1P5 );		// Sept. 9, 2000 JEPRO 実際のID名に変更
			OnHelp( hwndDlg, IDD_PROP_KEYBIND );
			return TRUE;
		case PSN_KILLACTIVE:
//			MYTRACE( L"Keybind PSN_KILLACTIVE\n" );
			// 各操作が編集用の設定へ即時反映するため、離脱時の転記は不要。
			return TRUE;
//@@@ 2002.01.03 YAZAKI 最後に表示していたシートを正しく覚えていないバグ修正
		case PSN_SETACTIVE:
			ActivatePage(ID_PROPCOM_PAGENUM_KEYBOARD);

			// 表示を更新する（マクロ設定画面でのマクロ名変更を反映）	// 2007.11.02 ryoji
			nIndex = ApiWrap::List_GetCurSel( hwndKeyList );
			nIndex2 = ApiWrap::Combo_GetCurSel( hwndCombo );
			nIndex3 = ApiWrap::List_GetCurSel( hwndFuncList );
			if( nIndex != LB_ERR ){
				::SendMessageAny( hwndDlg, WM_COMMAND, MAKEWPARAM( IDC_LIST_KEY, LBN_SELCHANGE ), cxx::WindowMessage::ToLong(hwndKeyList) );
			}
			if( nIndex2 != CB_ERR ){
				::SendMessageAny( hwndDlg, WM_COMMAND, MAKEWPARAM( IDC_COMBO_FUNCKIND, CBN_SELCHANGE ), cxx::WindowMessage::ToLong(hwndCombo) );
				if( nIndex3 != LB_ERR ){
					ApiWrap::List_SetCurSel( hwndFuncList, nIndex3 );
				}
			}
			return TRUE;
		default:
			break;
		}
		break;

	case WM_COMMAND:
		wNotifyCode = HIWORD(wParam);	/* 通知コード */
		wID = LOWORD(wParam);	/* 項目ID､ コントロールID､ またはアクセラレータID */
		hwndCtl = cxx::WindowMessage::Sender(lParam);	/* コントロールのハンドル */

		switch( wNotifyCode ){
		/* ボタン／チェックボックスがクリックされた */
		case BN_CLICKED:
			switch( wID ){
			case IDC_BUTTON_IMPORT:	/* インポート */
				/* Keybind:キー割り当て設定をインポートする */
				Import( hwndDlg );
				return TRUE;
			case IDC_BUTTON_EXPORT:	/* エクスポート */
				/* Keybind:キー割り当て設定をエクスポートする */
				Export( hwndDlg );
				return TRUE;
			case IDC_BUTTON_ASSIGN:	/* 割当 */
				nIndex = ApiWrap::List_GetCurSel( hwndKeyList );
				nIndex2 = ApiWrap::Combo_GetCurSel( hwndCombo );
				nIndex3 = ApiWrap::List_GetCurSel( hwndFuncList );
				if( nIndex == LB_ERR || nIndex2 == CB_ERR || nIndex3 == LB_ERR ){
					return TRUE;
				}
				nFuncCode = Lookup().Pos2FuncCode( nIndex2, nIndex3 );	// Oct. 2, 2001 genta
				m_Common.m_sKeyBind.m_pKeyNameArr[nIndex].Assign(CheckedModifiers(hwndDlg), nFuncCode);
				::SendMessageCmd( hwndDlg, WM_COMMAND, MAKELONG( IDC_LIST_KEY, LBN_SELCHANGE ), cxx::WindowMessage::ToLong(hwndKeyList) );
				::SendMessageCmd( hwndDlg, WM_COMMAND, MAKELONG( IDC_LIST_FUNC, LBN_SELCHANGE ), cxx::WindowMessage::ToLong(hwndFuncList) );
				return TRUE;
			case IDC_BUTTON_RELEASE:	/* 解除 */
				nIndex = ApiWrap::List_GetCurSel( hwndKeyList );
				if( nIndex == LB_ERR ){
					return TRUE;
				}
				nFuncCode = F_DEFAULT;
				m_Common.m_sKeyBind.m_pKeyNameArr[nIndex].Assign(CheckedModifiers(hwndDlg), nFuncCode);
				::SendMessageCmd( hwndDlg, WM_COMMAND, MAKELONG( IDC_LIST_KEY, LBN_SELCHANGE ), cxx::WindowMessage::ToLong(hwndKeyList) );
				::SendMessageCmd( hwndDlg, WM_COMMAND, MAKELONG( IDC_LIST_FUNC, LBN_SELCHANGE ), cxx::WindowMessage::ToLong(hwndFuncList) );
				return TRUE;
			default:
				break;
			}
			break;	/* BN_CLICKED */
		default:
			break;
		}
		if( hwndCheckShift == hwndCtl
		 || hwndCheckCtrl == hwndCtl
		 || hwndCheckAlt == hwndCtl
		){
			switch( wNotifyCode ){
			case BN_CLICKED:
				ChangeKeyList( hwndDlg );

				return TRUE;
			default:
				break;
			}
		}else
		if( hwndKeyList == hwndCtl ){
			switch( wNotifyCode ){
			case LBN_SELCHANGE: {
				nIndex = ApiWrap::List_GetCurSel(hwndKeyList);
				if (nIndex < 0 || nIndex >= m_Common.m_sKeyBind.m_nKeyNameArrNum) return TRUE;
				nFuncCode = m_Common.m_sKeyBind.m_pKeyNameArr[nIndex].Function(CheckedModifiers(hwndDlg));
				WCHAR pszLabel[256]{};
				// Oct. 2, 2001 genta
				// 2007.11.02 ryoji F_DISABLEなら未割当
				if( nFuncCode == F_DISABLE ){
					auto_strcpy_s(pszLabel, LS(STR_PROPCOMKEYBIND_UNASSIGN));
					pszLabel[std::size(pszLabel) - 1] = L'\0';
				}else{
					Lookup().Funccode2Name( nFuncCode, pszLabel, 255 );
				}
				ApiWrap::Wnd_SetText( hwndEDIT_KEYSFUNC, pszLabel );
				return TRUE;
			}
			default:
				break;
			}
		}else
		if( hwndFuncList == hwndCtl ){
			switch( wNotifyCode ){
			case LBN_SELCHANGE: {
				nIndex2 = ApiWrap::Combo_GetCurSel( hwndCombo );
				nIndex3 = ApiWrap::List_GetCurSel( hwndFuncList );
				nFuncCode = Lookup().Pos2FuncCode( nIndex2, nIndex3 );	// Oct. 2, 2001 genta
				/* 機能に対応するキー名の取得(複数) */
				const auto assignedKeys = CKeyBind::GetKeyStrList(
					m_Common.m_sKeyBind.m_nKeyNameArrNum, m_Common.m_sKeyBind.m_pKeyNameArr,
					nFuncCode,
					FALSE	// 2007.02.22 ryoji デフォルト機能は取得しない
				);	
				/* 割り当てキーリストをクリアして値の設定 */
				ApiWrap::List_ResetContent( hwndAssignedkeyList );
				for (const auto& label : assignedKeys) {
					ApiWrap::List_AddString(hwndAssignedkeyList, label.GetStringPtr());
				}
				return TRUE;
			}
			default:
				break;
			}
		}else
		if( hwndCombo == hwndCtl){
			switch( wNotifyCode ){
			case CBN_SELCHANGE:
				nIndex2 = ApiWrap::Combo_GetCurSel( hwndCombo );
				/* 機能一覧に文字列をセット（リストボックス）*/
				Lookup().SetListItem( hwndFuncList, nIndex2 );	//	Oct. 2, 2001 genta
				return TRUE;
			default:
				break;
			}

//@@@ 2001.11.08 add start MIK
		}else
		if( hwndAssignedkeyList == hwndCtl){
			switch( wNotifyCode ){
			case LBN_SELCHANGE:
			//case LBN_DBLCLK:
				{
					const int selected = ApiWrap::List_GetCurSel(hwndAssignedkeyList);
					std::wstring label;
					if (selected == LB_ERR || !ApiWrap::List_GetText(hwndAssignedkeyList, selected, label)) return TRUE;
					std::wstring_view name(label);
					int flags = 0;
					for (const auto& modifier : modifiers) {
						if (!name.starts_with(modifier.label)) continue;
						name.remove_prefix(modifier.label.size());
						flags |= modifier.flag;
					}
					for (int j = 0; j < m_Common.m_sKeyBind.m_nKeyNameArrNum; ++j) {
						if (name != m_Common.m_sKeyBind.m_pKeyNameArr[j].Name()) continue;
						ApiWrap::List_SetCurSel(hwndKeyList, j);
						for (const auto& modifier : modifiers) {
							::CheckDlgButton(hwndDlg, modifier.control, (flags & modifier.flag) ? BST_CHECKED : BST_UNCHECKED);
						}
						::SendMessageCmd(hwndDlg, WM_COMMAND, MAKELONG(IDC_LIST_KEY, LBN_SELCHANGE), cxx::WindowMessage::ToLong(hwndKeyList));
						// キー一覧の文字列も変更
						ChangeKeyList(hwndDlg);
						break;
					}
					return TRUE;
				}
			default:
				break;
			}
//@@@ 2001.11.08 add end MIK
		}
		break;

	case WM_TIMER:
		// ボタンの有効／無効を切り替える	// 2007.11.02 ryoji
		nIndex = ApiWrap::List_GetCurSel( hwndKeyList );
		nIndex2 = ApiWrap::Combo_GetCurSel( hwndCombo );
		nIndex3 = ApiWrap::List_GetCurSel( hwndFuncList );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_ASSIGN ), !( LB_ERR == nIndex || nIndex2 == CB_ERR || nIndex3 == LB_ERR ) );
		::EnableWindow( ::GetDlgItem( hwndDlg, IDC_BUTTON_RELEASE ), !( LB_ERR == nIndex ) );
		break;

	case WM_DESTROY:
		m_keybindRefresh.Stop();	// 2007.11.02 ryoji
		break;

//@@@ 2001.02.04 Start by MIK: Popup Help
	case WM_HELP:
	case WM_CONTEXTMENU:
		return event.ShowHelp(p_helpids);
//@@@ 2001.11.07 End
	default:
		break;
	}
	return FALSE;
}

/* ダイアログデータの設定 Keybind */
void CPropKeybind::SetData( cxx::WindowMessage::Handle hwndDlg )
{
	cxx::WindowMessage::Handle		hwndCombo;
	cxx::WindowMessage::Handle		hwndKeyList;
	int			i;

	/* 機能種別一覧に文字列をセット（コンボボックス）*/
	hwndCombo = ::GetDlgItem( hwndDlg, IDC_COMBO_FUNCKIND );
	Lookup().SetCategory2Combo( hwndCombo );	//	Oct. 2, 2001 genta

	/* 種別の先頭の項目を選択（コンボボックス）*/
	ApiWrap::Combo_SetCurSel( hwndCombo, 0 );	//Oct. 14, 2000 JEPRO JEPRO 「--未定義--」を表示させないように大元 Funcode.cpp で変更してある

	/* キー一覧に文字列をセット（リストボックス）*/
	hwndKeyList = ::GetDlgItem( hwndDlg, IDC_LIST_KEY );
	for( i = 0; i < m_Common.m_sKeyBind.m_nKeyNameArrNum; ++i ){
		ApiWrap::List_AddString( hwndKeyList, m_Common.m_sKeyBind.m_pKeyNameArr[i].Name() );
	}

	return;
}

	
/*! Keybind: キーリストをチェックボックスの状態に合わせて更新する */
void CPropKeybind::ChangeKeyList( cxx::WindowMessage::Handle hwndDlg){
	cxx::WindowMessage::Handle	hwndKeyList;
	int 	nIndex;
	int 	nIndexTop;
	
	hwndKeyList = ::GetDlgItem( hwndDlg, IDC_LIST_KEY );
	nIndex = ApiWrap::List_GetCurSel( hwndKeyList );
	nIndexTop = ApiWrap::List_GetTopIndex( hwndKeyList );
	std::wstring prefix;
	for (const auto& modifier : modifiers) {
		if (::IsDlgButtonChecked(hwndDlg, modifier.control)) prefix.append(modifier.label);
	}
	::SendMessage( hwndKeyList, WM_SETREDRAW, FALSE, 0 );
	/* キー一覧に文字列をセット（リストボックス）*/
	ApiWrap::List_ResetContent( hwndKeyList );
	for( int i = 0; i < m_Common.m_sKeyBind.m_nKeyNameArrNum; ++i ){
		WCHAR	pszLabel[256];
		auto_sprintf( pszLabel, L"%ls%s", prefix.c_str(), m_Common.m_sKeyBind.m_pKeyNameArr[i].Name() );
		ApiWrap::List_AddString( hwndKeyList, pszLabel );
	}
	ApiWrap::List_SetCurSel( hwndKeyList, nIndex );
	ApiWrap::List_SetTopIndex( hwndKeyList, nIndexTop );
	::SendMessageCmd( hwndDlg, WM_COMMAND, MAKELONG( IDC_LIST_KEY, LBN_SELCHANGE ), cxx::WindowMessage::ToLong(hwndKeyList) );
	::SendMessage( hwndKeyList, WM_SETREDRAW, TRUE, 0 );
}

/* Keybind:キー割り当て設定をインポートする */
void CPropKeybind::Import( cxx::WindowMessage::Handle hwndDlg )
{
	CImpExpKeybind	cImpExpKeybind( m_Common );

	// インポート
	if (!cImpExpKeybind.ImportUI( G_AppInstance(), hwndDlg )) {
		// インポートをしていない
		return;
	}

	// ダイアログデータの設定 Keybind
	// 2012.11.18 aroka キー一覧の更新は全アイテムを更新する。
	ChangeKeyList( hwndDlg );
	//@@@ 2001.11.07 modify start MIK: 機能に割り当てられているキーを更新する。// 2012.11.18 aroka コメント修正
	cxx::WindowMessage::Handle			hwndCtrl;
	hwndCtrl = ::GetDlgItem( hwndDlg, IDC_LIST_FUNC );
	::SendMessageCmd( hwndDlg, WM_COMMAND, MAKELONG( IDC_LIST_FUNC, LBN_SELCHANGE ), cxx::WindowMessage::ToLong(hwndCtrl) );
	//@@@ 2001.11.07 modify end MIK
}

/* Keybind:キー割り当て設定をエクスポートする */
void CPropKeybind::Export( cxx::WindowMessage::Handle hwndDlg )
{
	CImpExpKeybind	cImpExpKeybind( m_Common );

	// エクスポート
	if (!cImpExpKeybind.ExportUI( G_AppInstance(), hwndDlg )) {
		// エクスポートをしていない
		return;
	}
}
