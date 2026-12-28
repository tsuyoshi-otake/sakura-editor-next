/*!	@file
	@brief 1行入力ダイアログボックス

	@author Norio Nakatani
	@date	1998/05/31 作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/
#ifndef SAKURA_CDLGINPUT1_43CB765B_D257_4DBC_85E9_D2587B7E9D8E_H_
#define SAKURA_CDLGINPUT1_43CB765B_D257_4DBC_85E9_D2587B7E9D8E_H_
#pragma once

#include <string>
#include "dlg/CDialog.h"

//! １行入力ダイアログボックス
class CDlgInput1 final : private CDialog
{
public:
	CDlgInput1() : CDialog(false, false) {}

	//! text has room for maxChars plus its terminator. Only IDOK publishes a value.
	BOOL DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent, const WCHAR* title,
		const WCHAR* message, std::size_t maxChars, WCHAR* text);

private:
	BOOL OnInitDialog() override;
	BOOL OnBnClicked(int id) override;
	LPVOID GetHelpIdTable() override;

	std::wstring m_title;
	std::wstring m_message;
	std::wstring m_text;
	int m_maxChars = 0;
};
#endif /* SAKURA_CDLGINPUT1_43CB765B_D257_4DBC_85E9_D2587B7E9D8E_H_ */
