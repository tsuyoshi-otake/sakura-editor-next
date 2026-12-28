/*!	@file
	@brief コントロールコード入力ダイアログボックス

	@author MIK
	@date 2002.6.2
*/
/*
	Copyright (C) 2002-2003, MIK
	Copyright (C) 2006, ryoji
+	Copyright (C) 2011, nasukoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "dlg/CDlgCtrlCode.h"
#include "func/Funccode.h"
#include "util/shell.h"
#include "CSelectLang.h"
#include "sakura_rc.h"
#include "sakura.hh"

const DWORD p_helpids[] = {	//13300
	IDC_LIST_CTRLCODE,		HIDC_LIST_CTRLCODE,
	IDOK,					HIDC_CTRLCODE_IDOK,
	IDCANCEL,				HIDC_CTRLCODE_IDCANCEL,
	IDC_BUTTON_HELP,		HIDC_BUTTON_CTRLCODE_HELP,
//	IDC_STATIC,				-1,
	0, 0
};

struct ControlCode {
	const wchar_t code{};
	const unsigned int vKey{};
	const WCHAR name[4]{};
};

static constexpr ControlCode codes[] = {
	{ 0x0000, 0x00c0, L"NUL" }, //NULL 空文字
	{ 0x0001, 'A', L"SOH" }, //START OF HEADING ヘッダー開始
	{ 0x0002, 'B', L"STX" }, //START OF TEXT テキスト開始
	{ 0x0003, 'C', L"ETX" }, //END OF TEXT テキスト終了
	{ 0x0004, 'D', L"EOT" }, //END OF TRANSMISSION 転送終了
	{ 0x0005, 'E', L"ENQ" }, //ENQUIRY 照会
	{ 0x0006, 'F', L"ACK" }, //ACKNOWLEDGE 受信OK
	{ 0x0007, 'G', L"BEL" }, //BELL 警告(ベル)
	{ 0x0008, 'H', L"BS" }, //BACKSPACE 後退
	{ 0x0009, 'I', L"HT" }, //horizontal tabulation (HT) タブ
	{ 0x000a, 'J', L"LF" },	//LINE FEED (LF); new line (NL); end of line(EOL) 改行
	{ 0x000b, 'K', L"VT" }, //vertical tabulation (VT) 垂直タブ
	{ 0x000c, 'L', L"FF" },	//FORM FEED (FF) 改ページ
	{ 0x000d, 'M', L"CR" }, //CARRIAGE RETURN 復帰
	{ 0x000e, 'N', L"SO" }, //SHIFT OUT シフトアウト
	{ 0x000f, 'O', L"SI" }, //SHIFT IN シフトイン
	{ 0x0010, 'P', L"DLE" }, //DATA LINK ESCAPE データリンクエスケープ
	{ 0x0011, 'Q', L"DC1" }, //DEVICE CONTROL ONE 装置制御1
	{ 0x0012, 'R', L"DC2" }, //DEVICE CONTROL TWO 装置制御2
	{ 0x0013, 'S', L"DC3" }, //DEVICE CONTROL THREE 装置制御3
	{ 0x0014, 'T', L"DC4" }, //DEVICE CONTROL FOUR 装置制御4
	{ 0x0015, 'U', L"NAK" }, //NEGATIVE ACKNOWLEDGE 受信失敗
	{ 0x0016, 'V', L"SYN" }, //SYNCHRONOUS IDLE 同期
	{ 0x0017, 'W', L"ETB" }, //END OF TRANSMISSION BLOCK 転送ブロック終了
	{ 0x0018, 'X', L"CAN" }, //CANCEL キャンセル
	{ 0x0019, 'Y', L"EM" }, //END OF MEDIUM メディア終了
	{ 0x001a, 'Z', L"SUB" }, //SUBSTITUTE 置換
	{ 0x001b, 0x00db, L"ESC" }, //ESCAPE エスケープ
	{ 0x001c, 0x00dc, L"FS" }, //file separator (FS) フォーム区切
	{ 0x001d, 0x00dd, L"GS" }, //group separator (GS) グループ区切
	{ 0x001e, 0x00de, L"RS" }, //record separator (RS) レコード区切
	{ 0x001f, 0x00e2, L"US" }, //unit separator (US) ユニット区切
	{ 0x007f, 0x00bf, L"DEL" }, //DELETE 削除

};

CDlgCtrlCode::CDlgCtrlCode()
{
	m_nCode = L'\0';
}

/* モーダルダイアログの表示 */
int CDlgCtrlCode::DoModal(HINSTANCE hInstance, cxx::WindowMessage::Handle hwndParent)
{
	return (int)CDialog::DoModal( hInstance, hwndParent, IDD_CTRLCODE );
}

/* ダイアログデータの設定 */
void CDlgCtrlCode::SetData( void )
{
	const auto list = GetItemHwnd(IDC_LIST_CTRLCODE);
	if (!list) return;
	ListView_DeleteAllItems(list);
	ListView_SetExtendedListViewStyleEx(list, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);

	for (int index = 0; index < static_cast<int>(std::size(codes)); ++index) {
		const auto& value = codes[index];
		WCHAR text[10]{};
		auto_sprintf(text, L"0x%02X", value.code);
		LVITEMW item{};
		item.mask = LVIF_TEXT | LVIF_PARAM;
		item.pszText = text;
		item.iItem = index;
		item.lParam = index;
		const int row = ListView_InsertItem(list, &item);
		if (row < 0) continue;
		auto_sprintf(text, L"^%c", value.code == 0x7f ? L'?' : L'@' + value.code);
		ListView_SetItemText(list, row, 1, text);
		ListView_SetItemText(list, row, 2, const_cast<WCHAR*>(value.name));
		ListView_SetItemText(list, row, 3, const_cast<WCHAR*>(LS(STR_ERR_DLGCTL5 + index)));
	}
	ListView_SetItemState(list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
}

int CDlgCtrlCode::GetData()
{
	const auto list = GetItemHwnd(IDC_LIST_CTRLCODE);
	if (!list) return FALSE;
	LVITEMW selected{};
	selected.mask = LVIF_PARAM;
	selected.iItem = ListView_GetNextItem(list, -1, LVNI_SELECTED);
	if (selected.iItem < 0 || !ListView_GetItem(list, &selected)
		|| static_cast<size_t>(selected.lParam) >= std::size(codes)) return FALSE;
	m_nCode = codes[selected.lParam].code;
	return TRUE;
}

BOOL CDlgCtrlCode::OnInitDialog()
{
	const auto hwndList = GetItemHwnd(IDC_LIST_CTRLCODE);
	RECT rc{};
	::GetWindowRect(hwndList, &rc);
	LVCOLUMNW col{};

	col.mask     = LVCF_FMT | LVCF_WIDTH | LVCF_TEXT | LVCF_SUBITEM;
	col.fmt      = LVCFMT_LEFT;
	col.cx       = (rc.right - rc.left) * 15 / 100;
	col.pszText  = const_cast<WCHAR*>( LS( STR_DLGCTRLCODE_CODE ) );	// "コード"
	col.iSubItem = 0;
	ListView_InsertColumn( hwndList, 0, &col );

	col.mask     = LVCF_FMT | LVCF_WIDTH | LVCF_TEXT | LVCF_SUBITEM;
	col.fmt      = LVCFMT_LEFT;
	col.cx       = (rc.right - rc.left) * 15 / 100;
	col.pszText  = const_cast<WCHAR*>( LS( STR_DLGCTRLCODE_SYMBOL ) );	// "表記"
	col.iSubItem = 1;
	ListView_InsertColumn( hwndList, 1, &col );

	col.mask     = LVCF_FMT | LVCF_WIDTH | LVCF_TEXT | LVCF_SUBITEM;
	col.fmt      = LVCFMT_LEFT;
	col.cx       = (rc.right - rc.left) * 15 / 100;
	col.pszText  = const_cast<WCHAR*>( LS( STR_DLGCTRLCODE_NAME ) );	// "名前"
	col.iSubItem = 2;
	ListView_InsertColumn( hwndList, 2, &col );

	col.mask     = LVCF_FMT | LVCF_WIDTH | LVCF_TEXT | LVCF_SUBITEM;
	col.fmt      = LVCFMT_LEFT;
	col.cx       = (rc.right - rc.left) * 46 / 100;
	col.pszText  = const_cast<WCHAR*>( LS( STR_DLGCTRLCODE_DESC ) );	// "説明"
	col.iSubItem = 3;
	ListView_InsertColumn( hwndList, 3, &col );

	/* 基底クラスメンバ */
	return CDialog::OnInitDialog();
}

BOOL CDlgCtrlCode::OnBnClicked( int wID )
{
	switch( wID )
	{
	case IDC_BUTTON_HELP:
		/* ヘルプ */
		MyWinHelp( GetHwnd(), HELP_CONTEXT, ::FuncID_To_HelpContextID(F_CTRL_CODE_DIALOG) );	// 2006.10.10 ryoji MyWinHelpに変更に変更
		return TRUE;

	case IDOK:			/* 左右に表示 */
		/* ダイアログデータの取得 */
		::EndDialog( GetHwnd(), GetData() );
		return TRUE;

	case IDCANCEL:
		::EndDialog( GetHwnd(), FALSE );
		return TRUE;
	default:
		break;
	}

	/* 基底クラスメンバ */
	return CDialog::OnBnClicked( wID );
}

BOOL CDlgCtrlCode::OnNotify( NMHDR* pNMHDR )
{
	const auto list = GetItemHwnd(IDC_LIST_CTRLCODE);
	if (!list || pNMHDR->hwndFrom != list) return CDialog::OnNotify(pNMHDR);
	if (pNMHDR->code == NM_DBLCLK) return OnBnClicked(IDOK);
	if (pNMHDR->code == LVN_KEYDOWN) {
		const auto key = reinterpret_cast<const NMLVKEYDOWN*>(pNMHDR)->wVKey;
		// PC-98 の "_" も US (0x1f) の表示行を選択する。
		const unsigned int shortcut = key == 0x00df ? 0x00e2 : key;
		for (int index = 0; index < static_cast<int>(std::size(codes)); ++index) {
			if (codes[index].vKey != shortcut) continue;
			LVFINDINFOW find{};
			find.flags = LVFI_PARAM;
			find.lParam = index;
			const int row = ListView_FindItem(list, -1, &find);
			if (row < 0) break;
			ListView_SetItemState(list, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
			ListView_EnsureVisible(list, row, FALSE);
			return OnBnClicked(IDOK);
		}
	}
	return CDialog::OnNotify(pNMHDR);
}

LPVOID CDlgCtrlCode::GetHelpIdTable( void )
{
	return (LPVOID)p_helpids;
}
