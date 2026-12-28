/*!	@file
	@brief 文字コードセット設定ダイアログボックス

	@author Uchi
	@date 2010/6/14  新規作成
*/
/*
	Copyright (C) 2010, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/
#include "StdAfx.h"
#include "dlg/CDlgSetCharSet.h"
#include "func/Funccode.h"
#include "util/shell.h"
#include "env/DLLSHAREDATA.h"
#include "charset/CCodePage.h"
#include "apiwrap/StdControl.h"
#include "sakura_rc.h"
#include "sakura.hh"

//文字コードセット設定 CDlgSetCharSet
const DWORD p_helpids[] = {
	IDOK,							HIDOK_GREP,							//検索
	IDCANCEL,						HIDCANCEL_GREP,						//キャンセル
	IDC_BUTTON_HELP,				HIDC_GREP_BUTTON_HELP,				//ヘルプ
	IDC_COMBO_CHARSET,				HIDC_OPENDLG_COMBO_CODE,			//文字コードセット
	IDC_CHECK_BOM,					HIDC_OPENDLG_CHECK_BOM,				//条件
	IDC_CHECK_CP,					HIDC_OPENDLG_CHECK_CP,				//CP
	0, 0
};

bool CDlgSetCharSet::DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent, ECodeType& code, bool& bom)
{
	if (GetHwnd()) return false;
	m_code = code;
	m_bom = bom;
	if (CDialog::DoModal(instance, parent, IDD_SETCHARSET) != TRUE) return false;
	code = m_code;
	bom = m_bom;
	return true;
}

BOOL CDlgSetCharSet::OnInitDialog()
{
	ApiWrap::Combo_SetExtendedUI(GetItemHwnd(IDC_COMBO_CHARSET), TRUE);
	return CDialog::OnInitDialog();
}

BOOL CDlgSetCharSet::OnBnClicked( int wID )
{
	switch( wID ){
	case IDC_CHECK_CP:
		::CheckDlgButton( GetHwnd(), IDC_CHECK_CP, TRUE );
		::EnableWindow( GetItemHwnd( IDC_CHECK_CP ), FALSE );
		CCodePage::AddComboCodePages(GetItemHwnd(IDC_COMBO_CHARSET), CODE_NONE);
		return TRUE;
	case IDC_BUTTON_HELP:
		/* 「文字コードセット設定」のヘルプ */
		MyWinHelp( GetHwnd(), HELP_CONTEXT, ::FuncID_To_HelpContextID(F_CHG_CHARSET) );
		return TRUE;
	case IDOK:
		/* ダイアログデータの取得 */
		if( GetData() ){
			CloseDialog( TRUE );
		}
		return TRUE;
	case IDCANCEL:
		CloseDialog( FALSE );
		return TRUE;
	default:
		break;
	}

	/* 基底クラスメンバ */
	return CDialog::OnBnClicked( wID );
}

BOOL CDlgSetCharSet::OnCbnSelChange(ControlSource control)
{
	if (control.id != IDC_COMBO_CHARSET) return FALSE;
	CCodePage::UpdateBomCheck(GetItemHwnd(IDC_CHECK_BOM),
		CCodePage::SelectedEncoding(control.sender), m_code, m_bom);
	return TRUE;
}

LPVOID CDlgSetCharSet::GetHelpIdTable(void)
{
	return (LPVOID)p_helpids;
}

/* ダイアログデータの設定 */
void CDlgSetCharSet::SetData()
{
	const auto combo = GetItemHwnd(IDC_COMBO_CHARSET);
	if (!CCodePage::InitializeEncodingCombo(combo, m_code, false)) {
		::CheckDlgButton(GetHwnd(), IDC_CHECK_CP, TRUE);
		::EnableWindow(GetItemHwnd(IDC_CHECK_CP), FALSE);
		CCodePage::AddComboCodePages(combo, m_code);
	}
	CCodePage::UpdateBomCheck(GetItemHwnd(IDC_CHECK_BOM),
		CCodePage::SelectedEncoding(combo), m_code, m_bom);
}

int CDlgSetCharSet::GetData()
{
	const auto selected = CCodePage::SelectedEncoding(GetItemHwnd(IDC_COMBO_CHARSET));
	if (selected == CODE_NONE || selected == CODE_AUTODETECT) return FALSE;
	m_code = selected;
	m_bom = ApiWrap::BtnCtl_GetCheck(GetItemHwnd(IDC_CHECK_BOM)) == BST_CHECKED;
	return TRUE;
}
