/*!	@file
	@brief 1行入力ダイアログボックス

	@author Norio Nakatani
	@date	1998/05/31 作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2002, MIK
	Copyright (C) 2003, KEITA
	Copyright (C) 2006, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/
#include "StdAfx.h"
#include "dlg/CDlgInput1.h"
#include <climits>
#include <cwchar>
#include <utility>
#include "sakura_rc.h"
#include "sakura.hh"
#include "util/window.h"
#include "apiwrap/StdControl.h"

// 入力 CDlgInput1.cpp	//@@@ 2002.01.07 add start MIK
static const DWORD p_helpids[] = {	//13000
	IDOK,					HIDOK_DLG1,
	IDCANCEL,				HIDCANCEL_DLG1,
	IDC_EDIT_INPUT1,		HIDC_DLG1_EDIT1,	//入力フィールド	IDC_EDIT1->IDC_EDIT_INPUT1	2008/7/3 Uchi
	IDC_STATIC_MSG,			HIDC_DLG1_EDIT1,	//メッセージ
//	IDC_STATIC,				-1,
	0, 0
};	//@@@ 2002.01.07 add end MIK

BOOL CDlgInput1::DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent, const WCHAR* title,
	const WCHAR* message, std::size_t maxChars, WCHAR* text)
{
	if (GetHwnd() || !text || maxChars >= static_cast<std::size_t>(INT_MAX)) return FALSE;
	const auto length = wcsnlen(text, maxChars + 1);
	if (length > maxChars) return FALSE;
	m_maxChars = static_cast<int>(maxChars);
	m_title = title ? title : L"";
	m_message = message ? message : L"";
	m_text.assign(text, length);
	if (CDialog::DoModal(instance, parent, IDD_INPUT1) != TRUE) return FALSE;
	wmemcpy(text, m_text.c_str(), m_text.size() + 1);
	return TRUE;
}

BOOL CDlgInput1::OnInitDialog()
{
	// Preserve the template's placement. This prompt can precede shared-data setup.
	UpdateDialogFont(GetHwnd());
	::SetWindowTextW(GetHwnd(), m_title.c_str());
	const auto edit = GetItemHwnd(IDC_EDIT_INPUT1);
	ApiWrap::EditCtl_LimitText(edit, m_maxChars);
	::SetWindowTextW(edit, m_text.c_str());
	::SetDlgItemTextW(GetHwnd(), IDC_STATIC_MSG, m_message.c_str());
	EnableDialogNotifications();
	return TRUE;
}

BOOL CDlgInput1::OnBnClicked(int id)
{
	if (id == IDCANCEL) {
		CloseDialog(FALSE);
		return TRUE;
	}
	if (id != IDOK) return FALSE;
	const auto edit = GetItemHwnd(IDC_EDIT_INPUT1);
	if (!edit) return FALSE;
	const auto length = ::GetWindowTextLengthW(edit);
	// WM_SETTEXT can bypass EM_LIMITTEXT. Never publish a truncated value.
	if (length > m_maxChars) return TRUE;
	std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
	if (::GetWindowTextW(edit, text.data(), length + 1) != length) return TRUE;
	text.resize(length);
	m_text = std::move(text);
	CloseDialog(TRUE);
	return TRUE;
}

LPVOID CDlgInput1::GetHelpIdTable()
{
	return const_cast<DWORD*>(p_helpids);
}
